/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file eth_802_1x_main.c
 * @brief Simple public Ethernet security-session API example
 *
 * This example demonstrates EAP-only, MKA-PSK, and EAP-derived MKA sessions.
 * Normal network traffic is considered usable only after the complete
 * configured security chain reports READY.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_netif.h"
#include "esp_eth.h"
#include "ethernet_init.h"
#include "sdkconfig.h"

#if defined(CONFIG_ETH_802_1X_ENABLE) || defined(CONFIG_ETH_MACSEC_MKA_ENABLE)
#define EXAMPLE_SECURITY_SESSION_ENABLED 1
#include "esp_eth_security_session.h"
#else
#define EXAMPLE_SECURITY_SESSION_ENABLED 0
#endif

#if defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_EAP_ONLY) || \
    defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_EAP_MKA)
#define EXAMPLE_EAP_MODE 1
#else
#define EXAMPLE_EAP_MODE 0
#endif

#if defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_MKA_PSK) || \
    defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_EAP_MKA)
#define EXAMPLE_MKA_MODE 1
#else
#define EXAMPLE_MKA_MODE 0
#endif

#if EXAMPLE_EAP_MODE && defined(ETH_EAP_EXAMPLE_EMBED_CA)
extern const uint8_t ca_pem_start[] asm("_binary_ca_pem_start");
#endif

#if EXAMPLE_EAP_MODE && \
    (defined(CONFIG_ETH_EAP_METHOD_TLS) || defined(CONFIG_ETH_EAP_USE_CLIENT_CERT)) && \
    defined(ETH_EAP_EXAMPLE_EMBED_CLIENT)
extern const uint8_t client_pem_start[] asm("_binary_client_pem_start");
extern const uint8_t client_key_start[] asm("_binary_client_key_start");
#endif

static const char *TAG = "eth_security_example";

#define ETH_GOT_IP_BIT          BIT0
#define ETH_SECURITY_READY_BIT  BIT1
#define ETH_STOPPED_BIT         BIT2

static EventGroupHandle_t s_eth_event_group;
static esp_eth_handle_t *s_eth_handles; /* owned by ethernet_init */
static esp_eth_handle_t s_eth_handle;

#if EXAMPLE_SECURITY_SESSION_ENABLED
static esp_eth_security_session_t *s_security_session;
static esp_eth_sublayer_handle_t s_sublayer;
static esp_eth_sublayer_vlan_handle_t s_sublayer_if;
#if EXAMPLE_EAP_MODE
static bool s_manual_auth_start;
#endif
#else
static esp_eth_netif_glue_handle_t s_eth_netif_glue;
#endif

#if defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_MKA_PSK)
static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static esp_err_t parse_hex_value(const char *hex, uint8_t *out, size_t out_size, size_t *out_len)
{
    ESP_RETURN_ON_FALSE(hex && out && out_len, ESP_ERR_INVALID_ARG, TAG, "invalid hex input");
    size_t hex_len = strlen(hex);
    ESP_RETURN_ON_FALSE(hex_len > 0 && (hex_len % 2) == 0 && hex_len / 2 <= out_size,
                        ESP_ERR_INVALID_ARG, TAG, "invalid hex length");

    for (size_t i = 0; i < hex_len / 2; ++i) {
        int hi = hex_nibble(hex[2 * i]);
        int lo = hex_nibble(hex[2 * i + 1]);
        ESP_RETURN_ON_FALSE(hi >= 0 && lo >= 0, ESP_ERR_INVALID_ARG, TAG, "invalid hex digit");
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    *out_len = hex_len / 2;
    return ESP_OK;
}
#endif

#if EXAMPLE_SECURITY_SESSION_ENABLED
static void refresh_security_status(void)
{
    if (!s_security_session) {
        return;
    }

    esp_eth_security_session_status_t status;
    esp_err_t ret = esp_eth_security_session_get_status(s_security_session, &status);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Unable to read security status: %s", esp_err_to_name(ret));
        return;
    }

    if (status.ready) {
        xEventGroupSetBits(s_eth_event_group, ETH_SECURITY_READY_BIT);
    } else {
        xEventGroupClearBits(s_eth_event_group, ETH_SECURITY_READY_BIT);
    }

    ESP_LOGI(TAG, "Security status: mode=%d link=%s ready=%s port=%d reason=%s",
             (int)status.mode,
             status.link_up ? "up" : "down",
             status.ready ? "yes" : "no",
             (int)status.port_auth_state,
             esp_err_to_name(status.last_reason));

}
#endif

static void eth_event_handler(void *arg, esp_event_base_t event_base,
                              int32_t event_id, void *event_data)
{
    esp_eth_handle_t eth_handle = event_data ? *(esp_eth_handle_t *)event_data : NULL;
    if (!eth_handle || eth_handle != s_eth_handle) {
        return;
    }

    switch (event_id) {
    case ETHERNET_EVENT_CONNECTED: {
        uint8_t mac_addr[6] = {0};
        esp_err_t ret = eth_handle ? esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, mac_addr) :
                        ESP_ERR_INVALID_ARG;
        ESP_LOGI(TAG, "Ethernet Link Up");
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "Ethernet HW Addr %02x:%02x:%02x:%02x:%02x:%02x",
                     mac_addr[0], mac_addr[1], mac_addr[2],
                     mac_addr[3], mac_addr[4], mac_addr[5]);
        } else {
            ESP_LOGW(TAG, "Unable to read Ethernet MAC address: %s", esp_err_to_name(ret));
        }
#if EXAMPLE_EAP_MODE
        if (s_manual_auth_start && s_security_session) {
            ret = esp_eth_security_session_auth_start(s_security_session);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Manual EAP start failed: %s", esp_err_to_name(ret));
            }
        }
#endif
        break;
    }

    case ETHERNET_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "Ethernet Link Down");
        xEventGroupClearBits(s_eth_event_group, ETH_GOT_IP_BIT | ETH_SECURITY_READY_BIT);
        break;

    case ETHERNET_EVENT_START:
        ESP_LOGI(TAG, "Ethernet Started");
        break;

    case ETHERNET_EVENT_STOP:
        ESP_LOGI(TAG, "Ethernet Stopped");
        xEventGroupSetBits(s_eth_event_group, ETH_STOPPED_BIT);
        break;

    default:
        break;
    }

    (void)arg;
    (void)event_base;
}

#if EXAMPLE_SECURITY_SESSION_ENABLED
static void security_event_handler(void *arg, esp_event_base_t event_base,
                                   int32_t event_id, void *event_data)
{
    const esp_eth_security_event_data_t *event = (const esp_eth_security_event_data_t *)event_data;
    esp_eth_handle_t session_eth = s_security_session ? s_eth_handle : NULL;
    uint64_t session_id = s_security_session ?
                          esp_eth_security_session_get_id(s_security_session) : 0;
    if (!event || !session_eth || event->eth_handle != session_eth ||
            event->session_id != session_id) {
        return;
    }

    switch (event_id) {
    case ESP_ETH_SECURITY_EVENT_AUTH_START:
        ESP_LOGI(TAG, "EAP authentication started");
        break;
    case ESP_ETH_SECURITY_EVENT_AUTH_SUCCESS:
        ESP_LOGI(TAG, "EAP authentication succeeded; waiting for complete security readiness");
        break;
    case ESP_ETH_SECURITY_EVENT_AUTH_FAILURE:
        ESP_LOGW(TAG, "EAP authentication attempt failed (reason=%s)",
                 esp_err_to_name(event->reason));
        break;
    case ESP_ETH_SECURITY_EVENT_SESSION_FAILURE:
        ESP_LOGE(TAG, "Configured Ethernet security chain failed (reason=%s)",
                 esp_err_to_name(event->reason));
        break;
    case ESP_ETH_SECURITY_EVENT_READY:
        ESP_LOGI(TAG, "Ethernet security chain is READY");
        break;
    case ESP_ETH_SECURITY_EVENT_UNREADY:
        ESP_LOGW(TAG, "Ethernet security chain is no longer ready (reason=%s)",
                 esp_err_to_name(event->reason));
        break;
    default:
        break;
    }

    /* Events are notifications and may coalesce. The status snapshot is the
     * authoritative current state and drives the application's readiness bit. */
    refresh_security_status();
    (void)arg;
    (void)event_base;
}
#endif

static void ip_event_handler(void *arg, esp_event_base_t event_base,
                             int32_t event_id, void *event_data)
{
    const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
    if (!event) {
        return;
    }

    const esp_netif_ip_info_t *ip_info = &event->ip_info;
    ESP_LOGI(TAG, "Ethernet Got IP Address");
    ESP_LOGI(TAG, "IP:      " IPSTR, IP2STR(&ip_info->ip));
    ESP_LOGI(TAG, "Netmask: " IPSTR, IP2STR(&ip_info->netmask));
    ESP_LOGI(TAG, "Gateway: " IPSTR, IP2STR(&ip_info->gw));
    xEventGroupSetBits(s_eth_event_group, ETH_GOT_IP_BIT);

    (void)arg;
    (void)event_base;
    (void)event_id;
}

static void log_cleanup_error(const char *operation, esp_err_t err)
{
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "%s during cleanup failed: %s", operation, esp_err_to_name(err));
    }
}

#if EXAMPLE_SECURITY_SESSION_ENABLED
static esp_err_t configure_security_session(void)
{
    esp_err_t ret;
    esp_eth_security_session_config_t sec_cfg = ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    sec_cfg.eth_handle = s_eth_handle;

#if defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_EAP_ONLY)
    sec_cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
#elif defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_MKA_PSK)
    sec_cfg.mode = ESP_ETH_SECURITY_MODE_MKA_PSK;
#elif defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_EAP_MKA)
    sec_cfg.mode = ESP_ETH_SECURITY_MODE_EAP_MKA;
#else
#error "Select one Ethernet security example mode"
#endif

#if EXAMPLE_EAP_MODE
#if !defined(ETH_EAP_EXAMPLE_EMBED_CA)
    ESP_LOGE(TAG, "EAP mode requires main/certs/ca.pem for server authentication");
    return ESP_ERR_INVALID_ARG;
#else
    sec_cfg.eap.ca_cert = ca_pem_start;
    sec_cfg.eap.ca_cert_len = -1; // embedded as TEXT, so NUL-terminated
#endif

    if (CONFIG_ETH_EAP_SERVER_DOMAIN[0] == '\0') {
        ESP_LOGE(TAG, "Configure the expected EAP server FQDN in menuconfig");
        return ESP_ERR_INVALID_ARG;
    }
    if (CONFIG_ETH_EAP_IDENTITY[0] == '\0') {
        ESP_LOGE(TAG, "Configure an EAP identity in menuconfig");
        return ESP_ERR_INVALID_ARG;
    }

#if defined(CONFIG_ETH_EAP_AUTO_START)
    sec_cfg.eap_auto_start = true;
    s_manual_auth_start = false;
#else
    sec_cfg.eap_auto_start = false;
    s_manual_auth_start = true;
#endif
    sec_cfg.auth_timeout_ms = CONFIG_ETH_EAP_AUTH_TIMEOUT_MS;
    sec_cfg.max_retries = CONFIG_ETH_EAP_MAX_RETRIES;
    sec_cfg.reauth_period_sec = CONFIG_ETH_EAP_REAUTH_PERIOD_SEC;

#if defined(CONFIG_ETH_EAP_METHOD_PEAP) || defined(CONFIG_ETH_EAP_METHOD_TTLS)
    if (CONFIG_ETH_EAP_USERNAME[0] == '\0' || CONFIG_ETH_EAP_PASSWORD[0] == '\0') {
        ESP_LOGE(TAG, "PEAP/TTLS requires an inner username and password");
        return ESP_ERR_INVALID_ARG;
    }
#endif

    sec_cfg.eap.identity = (const uint8_t *)CONFIG_ETH_EAP_IDENTITY;
    sec_cfg.eap.identity_len = -1;
#if defined(CONFIG_ETH_EAP_METHOD_PEAP) || defined(CONFIG_ETH_EAP_METHOD_TTLS)
    sec_cfg.eap.username = (const uint8_t *)CONFIG_ETH_EAP_USERNAME;
    sec_cfg.eap.username_len = -1;
    sec_cfg.eap.password = (const uint8_t *)CONFIG_ETH_EAP_PASSWORD;
    sec_cfg.eap.password_len = -1;
#endif
    sec_cfg.eap.server_domain = CONFIG_ETH_EAP_SERVER_DOMAIN;
    sec_cfg.eap.server_domain_len = -1;

#if defined(CONFIG_ETH_EAP_METHOD_PEAP)
    sec_cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;
#elif defined(CONFIG_ETH_EAP_METHOD_TLS)
    sec_cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_TLS;
#elif defined(CONFIG_ETH_EAP_METHOD_TTLS)
    sec_cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_TTLS;
#else
#error "Select one outer EAP method"
#endif

#if defined(CONFIG_ETH_EAP_METHOD_TLS) || defined(CONFIG_ETH_EAP_USE_CLIENT_CERT)
#if !defined(ETH_EAP_EXAMPLE_EMBED_CLIENT)
#if defined(CONFIG_ETH_EAP_METHOD_TLS)
    ESP_LOGE(TAG, "EAP-TLS requires main/certs/client.pem and main/certs/client.key");
#else
    ESP_LOGE(TAG, "Client certificate authentication requires main/certs/client.pem and main/certs/client.key");
#endif
    return ESP_ERR_INVALID_ARG;
#else
    sec_cfg.eap.client_cert = client_pem_start;
    sec_cfg.eap.client_cert_len = -1;
    sec_cfg.eap.private_key = client_key_start;
    sec_cfg.eap.private_key_len = -1;
    if (CONFIG_ETH_EAP_PRIVATE_KEY_PASSWORD[0] != '\0') {
        sec_cfg.eap.private_key_password =
            (const uint8_t *)CONFIG_ETH_EAP_PRIVATE_KEY_PASSWORD;
        sec_cfg.eap.private_key_password_len = -1;
    }
#endif
#endif

#if defined(CONFIG_ETH_EAP_TTLS_PHASE2_MSCHAP)
    sec_cfg.eap.ttls_phase2 = ESP_ETH_SECURITY_TTLS_MSCHAP;
#elif defined(CONFIG_ETH_EAP_TTLS_PHASE2_PAP)
    sec_cfg.eap.ttls_phase2 = ESP_ETH_SECURITY_TTLS_PAP;
#elif defined(CONFIG_ETH_EAP_TTLS_PHASE2_CHAP)
    sec_cfg.eap.ttls_phase2 = ESP_ETH_SECURITY_TTLS_CHAP;
#else
    sec_cfg.eap.ttls_phase2 = ESP_ETH_SECURITY_TTLS_MSCHAPV2;
#endif
#endif /* EXAMPLE_EAP_MODE */

#if EXAMPLE_MKA_MODE
#if defined(CONFIG_ETH_MKA_INTEGRITY_ONLY)
    sec_cfg.macsec_protection = ESP_ETH_SECURITY_MACSEC_INTEGRITY;
#else
    sec_cfg.macsec_protection = ESP_ETH_SECURITY_MACSEC_ENCRYPT;
#endif
#if defined(CONFIG_ETH_MKA_REPLAY_PROTECT)
    sec_cfg.replay_protect = true;
    sec_cfg.replay_window = CONFIG_ETH_MKA_REPLAY_WINDOW;
#else
    sec_cfg.replay_protect = false;
    sec_cfg.replay_window = 0;
#endif
    sec_cfg.actor_priority = CONFIG_ETH_MKA_ACTOR_PRIORITY;
#endif

#if defined(CONFIG_ETH_SECURITY_EXAMPLE_MODE_MKA_PSK)
    ret = parse_hex_value(CONFIG_ETH_MKA_PSK_CAK, sec_cfg.mka_psk.cak,
                                    sizeof(sec_cfg.mka_psk.cak), &sec_cfg.mka_psk.cak_len);
    if (ret != ESP_OK || (sec_cfg.mka_psk.cak_len != 16 && sec_cfg.mka_psk.cak_len != 32)) {
        ESP_LOGE(TAG, "CAK must be 16 or 32 bytes encoded as hexadecimal");
        return ESP_ERR_INVALID_ARG;
    }
    ret = parse_hex_value(CONFIG_ETH_MKA_PSK_CKN, sec_cfg.mka_psk.ckn,
                          sizeof(sec_cfg.mka_psk.ckn), &sec_cfg.mka_psk.ckn_len);
    if (ret != ESP_OK || sec_cfg.mka_psk.ckn_len == 0) {
        ESP_LOGE(TAG, "CKN must be 1..32 bytes encoded as hexadecimal");
        return ESP_ERR_INVALID_ARG;
    }
#endif

    ret = esp_eth_security_session_new(&sec_cfg, &s_security_session);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Security session creation failed: %s", esp_err_to_name(ret));
        return ret;
    }
    return ESP_OK;
}
#endif

static esp_err_t eth_init(void)
{
    esp_err_t ret = ESP_OK;
    esp_netif_t *eth_netif = NULL;
    bool eth_handler_registered = false;
#if EXAMPLE_SECURITY_SESSION_ENABLED
    bool security_handler_registered = false;
#endif
    bool ip_handler_registered = false;
    bool eth_start_attempted = false;
    bool driver_installed = false;

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    eth_netif = esp_netif_new(&netif_cfg);
    ESP_GOTO_ON_FALSE(eth_netif, ESP_ERR_NO_MEM, cleanup, TAG, "Failed to create Ethernet netif");

    /* The board's Ethernet (internal EMAC, SPI module or OpenETH in QEMU) is
     * configured in menuconfig, under "Ethernet Configuration". */
    uint8_t eth_cnt = 0;
    ret = ethernet_init_all(&s_eth_handles, &eth_cnt);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet driver init failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    driver_installed = true;
    if (eth_cnt == 0) {
        ESP_LOGE(TAG, "No Ethernet interface configured");
        ret = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }
    if (eth_cnt > 1) {
        ESP_LOGW(TAG, "%u Ethernet interfaces configured, using the first one", eth_cnt);
    }
    s_eth_handle = s_eth_handles[0];

#if EXAMPLE_SECURITY_SESSION_ENABLED
    ret = configure_security_session();
    if (ret != ESP_OK) {
        goto cleanup;
    }
    /* The sublayer is the entry point into the shared Ethernet interface. The
     * session adds its hooks to the configuration, so the sublayer is secured
     * from the moment it is created. */
    esp_eth_sublayer_config_t sub_cfg = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    sub_cfg.eth_handle = s_eth_handle;
    ret = esp_eth_security_session_configure_sublayer(s_security_session, &sub_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Secured sublayer configuration failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    ret = esp_eth_sublayer_new(&sub_cfg, &s_sublayer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet sublayer creation failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    ret = esp_eth_sublayer_vlan_add(s_sublayer, ESP_ETH_SUBLAYER_UNTAGGED_VID, &s_sublayer_if);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Untagged sublayer interface creation failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    ret = esp_netif_attach(eth_netif, s_sublayer_if);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet netif attachment failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
#else
    s_eth_netif_glue = esp_eth_new_netif_glue(s_eth_handle);
    if (!s_eth_netif_glue) {
        ESP_LOGE(TAG, "Failed to create Ethernet netif glue");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    ret = esp_netif_attach(eth_netif, s_eth_netif_glue);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet netif attachment failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
#endif

    ret = esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ETH event handler registration failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    eth_handler_registered = true;

#if EXAMPLE_SECURITY_SESSION_ENABLED
    ret = esp_event_handler_register(ETH_SECURITY_EVENT, ESP_EVENT_ANY_ID,
                                     &security_event_handler, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Security event handler registration failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    security_handler_registered = true;
#endif

    ret = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &ip_event_handler, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "IP event handler registration failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    ip_handler_registered = true;

    /* esp_eth_start() can leave the driver in START if a later startup step
     * fails. Record the attempt before the call so cleanup always tries to
     * return the freshly installed driver to STOP. */
    eth_start_attempted = true;
    ret = esp_eth_start(s_eth_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet start failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }
    return ESP_OK;

cleanup:
#if EXAMPLE_SECURITY_SESSION_ENABLED
    if (s_security_session) {
        log_cleanup_error("security quiesce",
                          esp_eth_security_session_quiesce(s_security_session));
    }
#endif

    if (eth_start_attempted && s_eth_handle) {
        xEventGroupClearBits(s_eth_event_group, ETH_STOPPED_BIT);
        esp_err_t stop_ret = esp_eth_stop(s_eth_handle);
        log_cleanup_error("Ethernet stop", stop_ret);
        if (stop_ret == ESP_OK && eth_handler_registered) {
            EventBits_t bits = xEventGroupWaitBits(s_eth_event_group, ETH_STOPPED_BIT,
                                                   pdTRUE, pdTRUE, pdMS_TO_TICKS(1000));
            if (!(bits & ETH_STOPPED_BIT)) {
                ESP_LOGW(TAG, "Timed out waiting for Ethernet STOP during cleanup");
            }
        }
    }

    if (ip_handler_registered) {
        log_cleanup_error("IP handler unregister",
                          esp_event_handler_unregister(IP_EVENT, IP_EVENT_ETH_GOT_IP,
                                                       &ip_event_handler));
    }
#if EXAMPLE_SECURITY_SESSION_ENABLED
    if (security_handler_registered) {
        log_cleanup_error("security handler unregister",
                          esp_event_handler_unregister(ETH_SECURITY_EVENT, ESP_EVENT_ANY_ID,
                                                       &security_event_handler));
    }
#endif
    if (eth_handler_registered) {
        log_cleanup_error("ETH handler unregister",
                          esp_event_handler_unregister(ETH_EVENT, ESP_EVENT_ANY_ID,
                                                       &eth_event_handler));
    }

#if EXAMPLE_SECURITY_SESSION_ENABLED
    /* The sublayer uses the session's hooks, so release the netif and the
     * sublayer before the session. */
    if (eth_netif) {
        esp_netif_destroy(eth_netif);
        eth_netif = NULL;
    }
    if (s_sublayer) {
        esp_err_t sub_ret = esp_eth_sublayer_del(s_sublayer);
        log_cleanup_error("Ethernet sublayer delete", sub_ret);
        if (sub_ret == ESP_OK) {
            s_sublayer = NULL;
            s_sublayer_if = NULL;
        }
    }
    if (s_security_session && !s_sublayer) {
        esp_err_t del_ret = esp_eth_security_session_del(s_security_session);
        log_cleanup_error("security session delete", del_ret);
        if (del_ret == ESP_OK) {
            s_security_session = NULL;
        }
    }
#else
    if (s_eth_netif_glue) {
        esp_err_t glue_ret = esp_eth_del_netif_glue(s_eth_netif_glue);
        log_cleanup_error("Ethernet netif glue delete", glue_ret);
        if (glue_ret == ESP_OK) {
            s_eth_netif_glue = NULL;
        }
    }
    if (eth_netif) {
        esp_netif_destroy(eth_netif);
        eth_netif = NULL;
    }
#endif

    if (driver_installed) {
#if EXAMPLE_SECURITY_SESSION_ENABLED
        if (s_security_session || s_sublayer) {
            ESP_LOGW(TAG, "Security cleanup is incomplete; retaining Ethernet driver ownership");
        } else
#endif
        {
            esp_err_t deinit_ret = ethernet_deinit_all(s_eth_handles);
            log_cleanup_error("Ethernet driver deinit", deinit_ret);
            if (deinit_ret == ESP_OK) {
                s_eth_handles = NULL;
                s_eth_handle = NULL;
            }
        }
    }
    return ret;
}

void app_main(void)
{
    ESP_LOGI(TAG, "====================================");
    ESP_LOGI(TAG, "Ethernet Security Session Example");
    ESP_LOGI(TAG, "====================================");

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_eth_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(s_eth_event_group ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_ERROR_CHECK(eth_init());

#if EXAMPLE_SECURITY_SESSION_ENABLED
    ESP_LOGI(TAG, "Waiting for security READY and an IP address...");
    for (;;) {
        EventBits_t bits = xEventGroupWaitBits(s_eth_event_group,
                                               ETH_SECURITY_READY_BIT | ETH_GOT_IP_BIT,
                                               pdFALSE, pdTRUE, portMAX_DELAY);
        esp_eth_security_session_status_t status;
        ESP_ERROR_CHECK(esp_eth_security_session_get_status(s_security_session, &status));
        if (status.ready && (bits & ETH_GOT_IP_BIT)) {
            ESP_LOGI(TAG, "Network is ready for application traffic (controlled-port state=%d)",
                     (int)status.port_auth_state);
            break;
        }
        if (!status.ready) {
            xEventGroupClearBits(s_eth_event_group, ETH_SECURITY_READY_BIT);
        }
    }
#else
    ESP_LOGI(TAG, "Integrated Ethernet security session is disabled in this build");
    ESP_LOGI(TAG, "Waiting for an IP address...");
    (void)xEventGroupWaitBits(s_eth_event_group, ETH_GOT_IP_BIT,
                              pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "Network is ready for application traffic");
#endif

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
