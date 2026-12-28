/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdatomic.h>
#include "esp_err.h"
#include "esp_eth_driver.h"
#include "esp_private/esp_eth_eap_client.h"
#include "esp_eth_security.h"
#include "esp_private/esp_eth_security_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_802_1X_ENABLE

/**
 * @brief Ethernet EAP credentials (separate storage from WiFi)
 */
typedef struct {
    uint8_t *identity;
    int identity_len;
    uint8_t *username;
    int username_len;
    uint8_t *password;
    int password_len;
    uint8_t *ca_cert;
    int ca_cert_len;
    uint8_t *server_domain;
    int server_domain_len;
    uint8_t *client_cert;
    int client_cert_len;
    uint8_t *private_key;
    int private_key_len;
    uint8_t *private_key_password;
    int private_key_password_len;
    esp_eth_eap_ttls_phase2_t ttls_phase2;
} eth_eap_credentials_t;

/**
 * @brief Ethernet EAP context (one per Ethernet interface)
 */
typedef struct eth_eap_ctx {
    /* Ethernet handle association */
    esp_eth_handle_t eth_handle;
    /* Security layer context */
    esp_eth_security_ctx_t *security_ctx;

    /* EAP state machine (from wpa_supplicant) */
    struct eap_sm *eap_sm;
    void *ssl_ctx;

    /* Per-interface credentials */
    eth_eap_credentials_t creds;

    /* Own MAC address */
    uint8_t own_addr[6];

    /* Authenticator address (learned from first response) */
    uint8_t auth_addr[6];

    /* Timers */

    /* Configuration */
    bool auto_start_on_connect;
    uint32_t auth_timeout_ms;
    uint32_t max_retries;
    _Atomic uint32_t reauth_period_sec;
    uint32_t allowed_methods;
    uint32_t retry_count;

    /* State */
    bool initialized;
    bool auth_in_progress;
    bool reauth_quiescing;            /* drop stale EAP while Logoff settles */
    atomic_bool desired_running;      /* synchronous start/stop intent */
    bool methods_acquired;
    void *cred_lock;
    bool credentials_frozen;
    atomic_bool shutting_down;
    atomic_uint api_refs;
    /* A Success packet is only valid after the active EAP method has
     * indicated that the exchange may complete, and must carry the same
     * Identifier as the Response that concluded that method round. */
    bool method_success_pending;
    uint8_t method_success_identifier;
    /* RFC 3748 permits only one authentication method (Type >= 4) in an EAP
     * conversation after the peer has sent its first non-Nak method Response.
     * Keep the selected outer Type separate from sm->m: sm->m may be prepared
     * before a Response is actually produced. */
    bool method_selected;
    uint8_t selected_method;
    /* Cache a response only together with the exact Request that generated it.
     * EAP Identifiers span the full 8-bit range, so no in-band sentinel is used. */
    struct wpabuf *last_req;
    struct wpabuf *last_resp;

    /* Linked list for multi-port (future extension) */
    struct eth_eap_ctx *next;
} eth_eap_ctx_t;

/**
 * @brief EAPOL RX handler called from driver
 */
esp_err_t eth_eap_rx_handler(esp_eth_handle_t eth_handle, const uint8_t *buffer, uint32_t length);

/**
 * @brief Send EAPOL frame
 */
esp_err_t eth_eap_send_eapol(eth_eap_ctx_t *ctx, uint8_t eapol_type,
                             const uint8_t *data, size_t data_len);

/**
 * @brief Set port authorization state in driver
 */
esp_err_t eth_eap_set_port_state(eth_eap_ctx_t *ctx, esp_eth_port_auth_state_t state);

#endif /* CONFIG_ETH_802_1X_ENABLE */

#ifdef __cplusplus
}
#endif
