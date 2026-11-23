/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"

#if CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_private/esp_eth_security_handler.h"
#include "esp_check.h"
#include "esp_eth_security_session.h"
#include "esp_eth_sublayer.h"
#include "esp_private/esp_eth_security_internal.h"
#if CONFIG_ETH_802_1X_ENABLE
#include "esp_private/esp_eth_eap_client.h"
#endif
#if CONFIG_ETH_MACSEC_MKA_ENABLE
#include "esp_private/esp_eth_mka.h"
#endif

static const char *TAG = "eth_sec_session";

#if CONFIG_ETH_MACSEC_MKA_ENABLE
static void session_zeroize(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0;
    }
}
#endif

struct esp_eth_security_session_s {
    esp_eth_sublayer_handle_t sublayer; /*!< Application-owned; must outlive the session */
    esp_eth_handle_t eth_handle;        /*!< Derived from @c sublayer; key for EAP/MKA state */
    uint64_t session_id;
    esp_eth_security_mode_t mode;
    esp_eth_security_ctx_t *security_ctx;
    SemaphoreHandle_t lock;
    bool eap_initialized;
    bool mka_initialized;
    bool handler_initialized;
    bool hooks_installed;  /*!< Security hooks/gates installed on @c sublayer */
    bool attached;         /*!< EAPOL endpoint resolved through @c sublayer */
    bool quiesce_started;
    bool quiesced;
    bool registry_claimed;
    struct esp_eth_security_session_s *registry_next;
};

static portMUX_TYPE s_session_registry_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_eth_security_session_t *s_session_registry;
static uint64_t s_next_session_id = 1;

static esp_err_t session_claim_physical_handle(esp_eth_security_session_t *session)
{
    esp_err_t ret = ESP_OK;
    portENTER_CRITICAL(&s_session_registry_mux);
    for (esp_eth_security_session_t *it = s_session_registry; it; it = it->registry_next) {
        if (it->eth_handle == session->eth_handle) {
            ret = ESP_ERR_INVALID_STATE;
            break;
        }
    }
    if (ret == ESP_OK) {
        if (s_next_session_id == 0) {
            ret = ESP_ERR_NO_MEM;
        } else {
            session->session_id = s_next_session_id++;
            session->registry_next = s_session_registry;
            s_session_registry = session;
            session->registry_claimed = true;
        }
    }
    portEXIT_CRITICAL(&s_session_registry_mux);
    return ret;
}

static void session_release_physical_handle(esp_eth_security_session_t *session)
{
    if (!session || !session->registry_claimed) {
        return;
    }
    portENTER_CRITICAL(&s_session_registry_mux);
    esp_eth_security_session_t **link = &s_session_registry;
    while (*link && *link != session) {
        link = &(*link)->registry_next;
    }
    if (*link == session) {
        *link = session->registry_next;
    }
    session->registry_next = NULL;
    session->registry_claimed = false;
    portEXIT_CRITICAL(&s_session_registry_mux);
}

static bool session_mode_has_eap(esp_eth_security_mode_t mode)
{
    return mode == ESP_ETH_SECURITY_MODE_EAP_ONLY || mode == ESP_ETH_SECURITY_MODE_EAP_MKA;
}

static bool session_mode_has_mka(esp_eth_security_mode_t mode)
{
    return mode == ESP_ETH_SECURITY_MODE_MKA_PSK || mode == ESP_ETH_SECURITY_MODE_EAP_MKA;
}

static bool session_credential_present(const void *value, int len)
{
    if (!value || len == 0 || len < -1) {
        return false;
    }
    return len > 0 || ((const char *)value)[0] != '\0';
}

static bool session_optional_credential_valid(const void *value, int len)
{
    if (!value) {
        return len == 0;
    }
    return session_credential_present(value, len);
}

static bool session_text_credential_valid(const void *value, int len)
{
    if (!session_optional_credential_valid(value, len)) {
        return false;
    }
    if (!value || len <= 0) {
        return true;
    }
    return memchr(value, '\0', (size_t)len) == NULL;
}

static void session_lock(esp_eth_security_session_t *session)
{
    xSemaphoreTake(session->lock, portMAX_DELAY);
}

static void session_unlock(esp_eth_security_session_t *session)
{
    xSemaphoreGive(session->lock);
}

static void session_free_struct(esp_eth_security_session_t *session)
{
    if (!session) {
        return;
    }
    session_release_physical_handle(session);
    if (session->lock) {
        vSemaphoreDelete(session->lock);
        session->lock = NULL;
    }
    free(session);
}

static esp_err_t session_fail_closed(esp_eth_security_session_t *session)
{
    esp_err_t first_err = esp_eth_security_set_port_auth(session->security_ctx,
                                                         ESP_ETH_PORT_AUTH_UNAUTHORIZED);
    if (session_mode_has_mka(session->mode)) {
        esp_err_t ret = esp_eth_security_set_controlled_port(session->security_ctx, false);
        if (first_err == ESP_OK && ret != ESP_OK) {
            first_err = ret;
        }
        ret = esp_eth_security_set_secy_operational(session->security_ctx, false);
        if (first_err == ESP_OK && ret != ESP_OK) {
            first_err = ret;
        }
    }
    return first_err;
}

#if CONFIG_ETH_802_1X_ENABLE
static esp_err_t session_configure_eap(esp_eth_security_session_t *session,
                                       const esp_eth_security_session_config_t *config)
{
    esp_eth_eap_config_t eap_cfg = ESP_ETH_EAP_DEFAULT_CONFIG();
    eap_cfg.eth_handle = session->eth_handle;
    eap_cfg.security_ctx = session->security_ctx;
    eap_cfg.auto_start_on_connect = config->eap_auto_start;
    eap_cfg.auth_timeout_ms = config->auth_timeout_ms ? config->auth_timeout_ms : 30000;
    eap_cfg.max_retries = config->max_retries;
    eap_cfg.reauth_period_sec = config->reauth_period_sec;
    uint32_t public_methods = config->eap.allowed_methods ?
                              config->eap.allowed_methods :
                              ESP_ETH_SECURITY_EAP_METHOD_ALL;
    const bool tunnel_credentials =
        (config->eap.username || config->eap.identity) && config->eap.password;
    uint32_t private_methods = 0;
    if ((public_methods & ESP_ETH_SECURITY_EAP_METHOD_TLS) &&
            config->eap.client_cert && config->eap.private_key) {
        private_methods |= ESP_ETH_EAP_METHOD_TLS;
    }
    if ((public_methods & ESP_ETH_SECURITY_EAP_METHOD_PEAP) && tunnel_credentials) {
        private_methods |= ESP_ETH_EAP_METHOD_PEAP;
    }
    if ((public_methods & ESP_ETH_SECURITY_EAP_METHOD_TTLS) && tunnel_credentials) {
        private_methods |= ESP_ETH_EAP_METHOD_TTLS;
    }
    ESP_RETURN_ON_FALSE(private_methods != 0, ESP_ERR_INVALID_ARG, TAG,
                        "no usable EAP method for configured credentials");
    eap_cfg.allowed_methods = private_methods;

    ESP_RETURN_ON_ERROR(esp_eth_eap_init(&eap_cfg), TAG, "EAP init failed");
    session->eap_initialized = true;

    const esp_eth_security_eap_credentials_t *c = &config->eap;
    if (c->identity) {
        ESP_RETURN_ON_ERROR(esp_eth_eap_set_identity(session->eth_handle, c->identity, c->identity_len),
                            TAG, "EAP identity failed");
    }
    if (c->username) {
        ESP_RETURN_ON_ERROR(esp_eth_eap_set_username(session->eth_handle, c->username, c->username_len),
                            TAG, "EAP username failed");
    }
    if (c->password) {
        ESP_RETURN_ON_ERROR(esp_eth_eap_set_password(session->eth_handle, c->password, c->password_len),
                            TAG, "EAP password failed");
    }
    if (c->ca_cert) {
        ESP_RETURN_ON_ERROR(esp_eth_eap_set_ca_cert(session->eth_handle, c->ca_cert, c->ca_cert_len),
                            TAG, "EAP CA certificate failed");
    }
    if (c->server_domain) {
        ESP_RETURN_ON_ERROR(esp_eth_eap_set_server_domain(session->eth_handle,
                                                          c->server_domain,
                                                          c->server_domain_len),
                            TAG, "EAP server domain failed");
    }
    if (c->client_cert || c->private_key) {
        ESP_RETURN_ON_ERROR(esp_eth_eap_set_client_cert(session->eth_handle,
                                                        c->client_cert, c->client_cert_len,
                                                        c->private_key, c->private_key_len,
                                                        c->private_key_password,
                                                        c->private_key_password_len),
                            TAG, "EAP client certificate failed");
    }

    esp_eth_eap_ttls_phase2_t phase2 = ESP_ETH_EAP_TTLS_PHASE2_MSCHAPV2;
    switch (c->ttls_phase2) {
    case ESP_ETH_SECURITY_TTLS_MSCHAP: phase2 = ESP_ETH_EAP_TTLS_PHASE2_MSCHAP; break;
    case ESP_ETH_SECURITY_TTLS_PAP: phase2 = ESP_ETH_EAP_TTLS_PHASE2_PAP; break;
    case ESP_ETH_SECURITY_TTLS_CHAP: phase2 = ESP_ETH_EAP_TTLS_PHASE2_CHAP; break;
    case ESP_ETH_SECURITY_TTLS_MSCHAPV2:
    default: phase2 = ESP_ETH_EAP_TTLS_PHASE2_MSCHAPV2; break;
    }
    return esp_eth_eap_set_ttls_phase2(session->eth_handle, phase2);
}
#endif

static void session_cleanup_partial(esp_eth_security_session_t *session)
{
    if (!session) {
        return;
    }

    bool dispatch_held = false;
    if (session->handler_initialized) {
        (void)esp_eth_security_handler_quiesce(session->security_ctx);
        esp_eth_security_protocol_dispatch_acquire();
        dispatch_held = true;
    }
#if CONFIG_ETH_802_1X_ENABLE
    if (session->eap_initialized) {
        (void)esp_eth_eap_deinit(session->eth_handle);
        session->eap_initialized = false;
    }
#endif
#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (session->mka_initialized) {
        (void)esp_eth_mka_deinit(session->eth_handle);
        session->mka_initialized = false;
    }
#endif
    if (dispatch_held) {
        esp_eth_security_protocol_dispatch_release();
    }
    if (session->handler_initialized) {
        (void)esp_eth_security_handler_deinit(session->security_ctx);
        session->handler_initialized = false;
    }
    if (session->hooks_installed) {
        (void)esp_eth_security_uninstall_from_sublayer(session->security_ctx, session->sublayer);
        session->hooks_installed = false;
        session->attached = false;
    }
    if (session->security_ctx) {
        (void)esp_eth_security_deinit(session->security_ctx);
        session->security_ctx = NULL;
    }
}

esp_err_t esp_eth_security_session_new(const esp_eth_security_session_config_t *config,
                                       esp_eth_security_session_t **out_session)
{
    ESP_RETURN_ON_FALSE(out_session, ESP_ERR_INVALID_ARG, TAG, "out_session is NULL");
    *out_session = NULL;
    ESP_RETURN_ON_FALSE(config && config->sublayer,
                        ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    esp_eth_handle_t eth_handle = esp_eth_sublayer_get_eth_handle(config->sublayer);
    ESP_RETURN_ON_FALSE(eth_handle, ESP_ERR_INVALID_ARG, TAG, "sublayer has no Ethernet driver");
    ESP_RETURN_ON_FALSE(config->mode >= ESP_ETH_SECURITY_MODE_EAP_ONLY &&
                        config->mode <= ESP_ETH_SECURITY_MODE_EAP_MKA,
                        ESP_ERR_INVALID_ARG, TAG, "invalid security mode");
    ESP_RETURN_ON_FALSE(config->macsec_protection >= ESP_ETH_SECURITY_MACSEC_INTEGRITY &&
                        config->macsec_protection <= ESP_ETH_SECURITY_MACSEC_ENCRYPT,
                        ESP_ERR_INVALID_ARG, TAG, "invalid MACsec protection");

    if (session_mode_has_eap(config->mode)) {
        const esp_eth_security_eap_credentials_t *eap = &config->eap;
        ESP_RETURN_ON_FALSE(eap->ttls_phase2 >= ESP_ETH_SECURITY_TTLS_MSCHAPV2 &&
                            eap->ttls_phase2 <= ESP_ETH_SECURITY_TTLS_CHAP,
                            ESP_ERR_INVALID_ARG, TAG, "invalid EAP-TTLS phase2 method");
        ESP_RETURN_ON_FALSE(session_optional_credential_valid(eap->identity, eap->identity_len) &&
                            session_optional_credential_valid(eap->username, eap->username_len) &&
                            session_optional_credential_valid(eap->password, eap->password_len) &&
                            session_optional_credential_valid(eap->client_cert, eap->client_cert_len) &&
                            session_optional_credential_valid(eap->private_key, eap->private_key_len) &&
                            session_text_credential_valid(eap->private_key_password,
                                                          eap->private_key_password_len),
                            ESP_ERR_INVALID_ARG, TAG,
                            "inconsistent optional EAP credential pointer/length");
        ESP_RETURN_ON_FALSE(session_credential_present(eap->ca_cert, eap->ca_cert_len),
                            ESP_ERR_INVALID_ARG, TAG,
                            "Ethernet EAP requires a trusted CA certificate");
        ESP_RETURN_ON_FALSE(session_credential_present(eap->server_domain,
                                                       eap->server_domain_len) &&
                            session_text_credential_valid(eap->server_domain,
                                                          eap->server_domain_len),
                            ESP_ERR_INVALID_ARG, TAG,
                            "Ethernet EAP requires a valid expected server domain");
        ESP_RETURN_ON_FALSE((eap->allowed_methods &
                             ~ESP_ETH_SECURITY_EAP_METHOD_ALL) == 0,
                            ESP_ERR_INVALID_ARG, TAG, "invalid EAP method mask");
        ESP_RETURN_ON_FALSE((eap->client_cert == NULL) == (eap->private_key == NULL),
                            ESP_ERR_INVALID_ARG, TAG,
                            "EAP-TLS client certificate and private key must be configured together");
        ESP_RETURN_ON_FALSE(!eap->private_key_password || eap->private_key,
                            ESP_ERR_INVALID_ARG, TAG,
                            "private-key password requires a private key");

        const uint32_t requested_methods = eap->allowed_methods ?
                                           eap->allowed_methods :
                                           ESP_ETH_SECURITY_EAP_METHOD_ALL;
        const bool tls_usable = eap->client_cert && eap->private_key;
        const bool tunnel_identity = session_credential_present(eap->username, eap->username_len) ||
                                     session_credential_present(eap->identity, eap->identity_len);
        const bool tunnel_usable = tunnel_identity &&
                                   session_credential_present(eap->password, eap->password_len);
        ESP_RETURN_ON_FALSE(((requested_methods & ESP_ETH_SECURITY_EAP_METHOD_TLS) && tls_usable) ||
                            ((requested_methods & (ESP_ETH_SECURITY_EAP_METHOD_PEAP |
                                                   ESP_ETH_SECURITY_EAP_METHOD_TTLS)) && tunnel_usable),
                            ESP_ERR_INVALID_ARG, TAG,
                            "no configured EAP method has the credentials required to authenticate");
    }

#if !CONFIG_ETH_802_1X_ENABLE
    ESP_RETURN_ON_FALSE(!session_mode_has_eap(config->mode), ESP_ERR_NOT_SUPPORTED,
                        TAG, "EAP mode not built");
#endif
#if !CONFIG_ETH_MACSEC_MKA_ENABLE
    ESP_RETURN_ON_FALSE(!session_mode_has_mka(config->mode), ESP_ERR_NOT_SUPPORTED,
                        TAG, "MKA mode not built");
#endif

    if (session_mode_has_mka(config->mode)) {
        ESP_RETURN_ON_FALSE(config->replay_window <= 63,
                            ESP_ERR_INVALID_ARG, TAG, "invalid MACsec replay window");
    }

    if (config->mode == ESP_ETH_SECURITY_MODE_MKA_PSK) {
        ESP_RETURN_ON_FALSE((config->mka_psk.cak_len == 16 || config->mka_psk.cak_len == 32) &&
                            config->mka_psk.ckn_len > 0 &&
                            config->mka_psk.ckn_len <= ESP_ETH_SECURITY_MKA_MAX_KEY_LEN,
                            ESP_ERR_INVALID_ARG, TAG, "invalid MKA-PSK CAK/CKN length");
    } else {
        ESP_RETURN_ON_FALSE(config->mka_psk.cak_len == 0 && config->mka_psk.ckn_len == 0,
                            ESP_ERR_INVALID_ARG, TAG, "PSK is only valid in MKA-PSK mode");
    }

    esp_err_t ret = ESP_OK;
    esp_eth_security_session_t *session = calloc(1, sizeof(*session));
    ESP_RETURN_ON_FALSE(session, ESP_ERR_NO_MEM, TAG, "no memory for security session");
    session->sublayer = config->sublayer;
    session->eth_handle = eth_handle;
    session->lock = xSemaphoreCreateMutex();
    if (!session->lock) {
        session_free_struct(session);
        return ESP_ERR_NO_MEM;
    }
    session->mode = config->mode;
    esp_err_t claim_ret = session_claim_physical_handle(session);
    if (claim_ret != ESP_OK) {
        session_free_struct(session);
        return claim_ret;
    }

    const bool enable_eap = session_mode_has_eap(config->mode);
    const bool enable_mka = session_mode_has_mka(config->mode);
    esp_eth_security_config_t low = {
        .session_id = session->session_id,
        .enable_eap = enable_eap,
        .enable_mka = enable_mka,
        .macsec_integrity_only = config->macsec_protection == ESP_ETH_SECURITY_MACSEC_INTEGRITY,
        .eap_auto_start = config->eap_auto_start,
    };

    ret = esp_eth_security_init(session->eth_handle, &low, &session->security_ctx);
    if (ret != ESP_OK) {
        session_free_struct(session);
        return ret;
    }

#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (enable_mka) {
        esp_eth_mka_config_t mka = ESP_ETH_MKA_DEFAULT_CONFIG();
        mka.eth_handle = session->eth_handle;
        mka.security_ctx = session->security_ctx;
        mka.policy = config->macsec_protection == ESP_ETH_SECURITY_MACSEC_INTEGRITY ?
                     ESP_ETH_MACSEC_POLICY_SHOULD_SECURE :
                     ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT;
        mka.actor_priority = config->actor_priority;
        mka.replay_protect = config->replay_protect;
        mka.replay_window = config->replay_window;
        esp_eth_mka_psk_t private_psk = {0};
        const esp_eth_mka_psk_t *mka_psk = NULL;
        if (config->mode == ESP_ETH_SECURITY_MODE_MKA_PSK) {
            memcpy(private_psk.cak, config->mka_psk.cak, config->mka_psk.cak_len);
            private_psk.cak_len = config->mka_psk.cak_len;
            memcpy(private_psk.ckn, config->mka_psk.ckn, config->mka_psk.ckn_len);
            private_psk.ckn_len = config->mka_psk.ckn_len;
            mka_psk = &private_psk;
        }
        ret = esp_eth_mka_init(&mka, mka_psk);
        if (mka_psk) {
            session_zeroize(&private_psk, sizeof(private_psk));
        }
        if (ret != ESP_OK) {
            session_cleanup_partial(session);
            session_free_struct(session);
            return ret;
        }
        session->mka_initialized = true;
    }
#endif

#if CONFIG_ETH_802_1X_ENABLE
    if (enable_eap) {
        ret = session_configure_eap(session, config);
        if (ret != ESP_OK) {
            session_cleanup_partial(session);
            session_free_struct(session);
            return ret;
        }
    }
#endif

    ret = esp_eth_security_handler_init(session->security_ctx, enable_eap,
                                        config->eap_auto_start, enable_mka);
    if (ret != ESP_OK) {
        session_cleanup_partial(session);
        session_free_struct(session);
        return ret;
    }
    session->handler_initialized = true;

    /* Install last: from here on the sublayer gates all child netif traffic
     * and carries the uncontrolled EAPOL endpoint. */
    ret = esp_eth_security_install_on_sublayer(session->security_ctx, session->sublayer);
    if (ret != ESP_OK) {
        session_cleanup_partial(session);
        session_free_struct(session);
        return ret;
    }
    session->hooks_installed = true;
    session->attached = true;
    *out_session = session;
    return ESP_OK;
}

esp_err_t esp_eth_security_session_auth_start(esp_eth_security_session_t *session)
{
    ESP_RETURN_ON_FALSE(session, ESP_ERR_INVALID_ARG, TAG, "session is NULL");
#if CONFIG_ETH_802_1X_ENABLE
    session_lock(session);
    if (session->quiesce_started || !session->eap_initialized || !session->attached) {
        session_unlock(session);
        return ESP_ERR_INVALID_STATE;
    }
    if (!session_mode_has_eap(session->mode)) {
        session_unlock(session);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = esp_eth_eap_start(session->eth_handle);
    session_unlock(session);
    return ret;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_eth_security_session_auth_stop(esp_eth_security_session_t *session)
{
    ESP_RETURN_ON_FALSE(session, ESP_ERR_INVALID_ARG, TAG, "session is NULL");
#if CONFIG_ETH_802_1X_ENABLE
    session_lock(session);
    if (session->quiesce_started || !session->eap_initialized) {
        session_unlock(session);
        return ESP_ERR_INVALID_STATE;
    }
    if (!session_mode_has_eap(session->mode)) {
        session_unlock(session);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = esp_eth_eap_stop(session->eth_handle);
    session_unlock(session);
    return ret;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_eth_security_session_get_status(const esp_eth_security_session_t *session,
                                              esp_eth_security_session_status_t *status)
{
    ESP_RETURN_ON_FALSE(session && status, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    esp_eth_security_session_t *mutable_session = (esp_eth_security_session_t *)session;
    session_lock(mutable_session);
    if (!session->security_ctx) {
        session_unlock(mutable_session);
        return ESP_ERR_INVALID_STATE;
    }

    status->session_id = session->session_id;
    status->mode = session->mode;
    esp_err_t ret = esp_eth_security_get_status(session->security_ctx,
                                                &status->port_auth_state,
                                                &status->ready,
                                                &status->link_up,
                                                &status->last_reason);
    session_unlock(mutable_session);
    return ret;
}

esp_err_t esp_eth_security_session_quiesce(esp_eth_security_session_t *session)
{
    ESP_RETURN_ON_FALSE(session, ESP_ERR_INVALID_ARG, TAG, "session is NULL");
    session_lock(session);
    if (session->quiesced) {
        session_unlock(session);
        return ESP_OK;
    }

    /*
     * Quiesce is a terminal transition. Mark it before any operation that can
     * fail so a retryable partial teardown cannot be followed by auth/sublayer
     * creation APIs that would try to revive a session whose EAPOL ingress is already
     * disabled.
     */
    session->quiesce_started = true;

    esp_err_t first_err = ESP_OK;

    /* Fail-close immediately, before physical STOP, while the sublayer and
     * uncontrolled EAPOL path still exist. */
    esp_err_t ret = session_fail_closed(session);
    if (ret != ESP_OK && first_err == ESP_OK) {
        first_err = ret;
    }

    /* Stop EAPOL ingress first. Then take the same dispatch gate used by both
     * Wi-Fi pptask and the Ethernet fallback executor: once acquired, no EAP
     * or KaY timer can be running or start while their contexts are cancelled
     * and destroyed. */
    if (session->handler_initialized) {
        ret = esp_eth_security_handler_quiesce(session->security_ctx);
        if (ret != ESP_OK) {
            /*
             * The default event loop can reject deferred self-unregistration
             * when its queue is full. The handler context must remain alive in
             * that case; return a retryable error before destroying protocol
             * state that still has registered event handlers.
             */
            session_unlock(session);
            return ret;
        }
        esp_eth_security_protocol_dispatch_acquire();

        /* A callback that was already running when quiesce began may have
         * changed CP/SecY state before the dispatch gate became ours. Reassert
         * the terminal fail-closed state after the gate is held. */
        ret = session_fail_closed(session);
        if (ret != ESP_OK && first_err == ESP_OK) {
            first_err = ret;
        }
    }

#if CONFIG_ETH_802_1X_ENABLE
    if (session->eap_initialized) {
        ret = esp_eth_eap_deinit(session->eth_handle);
        if (ret != ESP_OK && first_err == ESP_OK) {
            first_err = ret;
        }
        session->eap_initialized = false;
    }
#endif
#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (session->mka_initialized) {
        ret = esp_eth_mka_deinit(session->eth_handle);
        if (ret != ESP_OK && first_err == ESP_OK) {
            first_err = ret;
        }
        session->mka_initialized = false;
    }
#endif

    if (session->handler_initialized) {
        esp_eth_security_protocol_dispatch_release();
        ret = esp_eth_security_handler_deinit(session->security_ctx);
        if (ret != ESP_OK) {
            session_unlock(session);
            return ret;
        }
        session->handler_initialized = false;
    }

    if (session->attached) {
        esp_eth_security_detach_sublayer(session->security_ctx);
        session->attached = false;
    }
    session->quiesced = true;
    session_unlock(session);
    return first_err;
}

esp_err_t esp_eth_security_session_del(esp_eth_security_session_t *session)
{
    ESP_RETURN_ON_FALSE(session, ESP_ERR_INVALID_ARG, TAG, "session is NULL");
    session_lock(session);
    if (!session->quiesced || session->attached ||
            !esp_eth_security_is_physical_stopped(session->security_ctx)) {
        session_unlock(session);
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = ESP_OK;
    if (session->hooks_installed) {
        ret = esp_eth_security_uninstall_from_sublayer(session->security_ctx, session->sublayer);
        if (ret != ESP_OK) {
            session_unlock(session);
            return ret;
        }
        session->hooks_installed = false;
    }
    if (session->security_ctx) {
        ret = esp_eth_security_deinit(session->security_ctx);
        if (ret != ESP_OK) {
            session_unlock(session);
            return ret;
        }
        session->security_ctx = NULL;
    }
    session_unlock(session);
    session_free_struct(session);
    return ESP_OK;
}

esp_eth_sublayer_handle_t esp_eth_security_session_get_sublayer(const esp_eth_security_session_t *session)
{
    return session ? session->sublayer : NULL;
}

uint64_t esp_eth_security_session_get_id(const esp_eth_security_session_t *session)
{
    return session ? session->session_id : 0;
}

#if CONFIG_ETH_MACSEC_TEST_ENABLE
esp_eth_security_ctx_t *esp_eth_security_session_test_get_security_ctx(
    esp_eth_security_session_t *session)
{
    return session ? session->security_ctx : NULL;
}
#endif

#if CONFIG_ETH_MACSEC_ENABLE
esp_err_t esp_eth_security_session_get_macsec_stats(const esp_eth_security_session_t *session,
                                                    esp_eth_macsec_stats_t *stats)
{
    ESP_RETURN_ON_FALSE(session && stats, ESP_ERR_INVALID_ARG, TAG,
                        "invalid MACsec diagnostic arguments");
    esp_eth_security_session_t *mutable_session = (esp_eth_security_session_t *)session;
    session_lock(mutable_session);
    if (!session->security_ctx) {
        session_unlock(mutable_session);
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = esp_eth_security_get_macsec_stats(session->security_ctx, stats);
    session_unlock(mutable_session);
    return ret;
}

#endif

#endif
