/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include <limits.h>
#include <stdatomic.h>

#if CONFIG_ETH_802_1X_ENABLE

#include "utils/includes.h"
#include "utils/common.h"
#include "utils/eloop.h"
#include "utils/wpa_debug.h"
#include "common/eapol_common.h"
#include "common/ieee802_11_defs.h"
#include "eap_peer/eap.h"
#include "eap_peer/eap_config.h"
#include "eap_peer/eap_methods.h"
#include "esp_private/esp_supplicant_eap.h"
#include "esp_private/esp_supplicant_eloop.h"
#include "eap_peer/eap_i.h"
#include "crypto/tls.h"

#include "esp_eth_driver.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_private/esp_eth_eap_client.h"
#include "esp_eth_eap_client_i.h"
#include "esp_eth_security_i.h"
#include "esp_eth_security.h"
#include "esp_private/esp_eth_security_internal.h"

#if CONFIG_ETH_MACSEC_MKA_ENABLE
#include "esp_private/esp_eth_mka.h"
#include "esp_eth_mka_i.h"
#endif

/* Global EAP context list */
static eth_eap_ctx_t *s_eth_eap_ctx = NULL;
static void clear_cred(uint8_t **cred, int *len);
static void eth_eap_sm_deinit(eth_eap_ctx_t *ctx);
static void eth_eap_start_cb(void *eloop_ctx, void *timeout_ctx);
static void eth_eap_reauth_resume_cb(void *eloop_ctx, void *timeout_ctx);
static void eth_eap_fail_closed(eth_eap_ctx_t *ctx, const char *reason);

#define ETH_EAP_REAUTH_LOGOFF_QUIESCE_USEC 100000U
static _Atomic(void *) s_eth_eap_lock = NULL;
static atomic_flag s_eth_eap_lock_init = ATOMIC_FLAG_INIT;

#if CONFIG_ETH_MACSEC_TEST_ENABLE
static atomic_bool s_test_pause_start_commit;
static atomic_bool s_test_start_commit_entered;
static atomic_bool s_test_pause_success_commit;
static atomic_bool s_test_success_commit_entered;
static atomic_bool s_test_password_copy_zeroized;
static atomic_uint s_test_password_copy_zeroized_len;
static atomic_bool s_test_fail_next_method_init;
#endif

static const uint8_t PAE_GROUP_ADDR[6] = {0x01, 0x80, 0xC2, 0x00, 0x00, 0x03};

static esp_err_t eth_eap_ensure_lock(void)
{
    if (atomic_load(&s_eth_eap_lock)) {
        return ESP_OK;
    }

    while (atomic_flag_test_and_set_explicit(&s_eth_eap_lock_init, memory_order_acquire)) {
        os_sleep(0, 1000);
    }
    if (!atomic_load(&s_eth_eap_lock)) {
        void *lock = os_mutex_create();
        if (!lock) {
            atomic_flag_clear_explicit(&s_eth_eap_lock_init, memory_order_release);
            return ESP_ERR_NO_MEM;
        }
        atomic_store(&s_eth_eap_lock, lock);
    }
    atomic_flag_clear_explicit(&s_eth_eap_lock_init, memory_order_release);
    return ESP_OK;
}

static void eth_eap_lock(void)
{
    void *lock = atomic_load(&s_eth_eap_lock);
    if (lock) {
        os_mutex_lock(lock);
    }
}

static void eth_eap_unlock(void)
{
    void *lock = atomic_load(&s_eth_eap_lock);
    if (lock) {
        os_mutex_unlock(lock);
    }
}

static eth_eap_ctx_t *eth_eap_find_locked(esp_eth_handle_t eth_handle)
{
    for (eth_eap_ctx_t *ctx = s_eth_eap_ctx; ctx; ctx = ctx->next) {
        if (ctx->eth_handle == eth_handle) {
            return ctx;
        }
    }
    return NULL;
}

static eth_eap_ctx_t *eth_eap_acquire_ctx(esp_eth_handle_t eth_handle)
{
    if (!atomic_load(&s_eth_eap_lock)) {
        return NULL;
    }

    eth_eap_lock();
    eth_eap_ctx_t *ctx = eth_eap_find_locked(eth_handle);
    if (ctx && !atomic_load(&ctx->shutting_down)) {
        atomic_fetch_add(&ctx->api_refs, 1);
    } else {
        ctx = NULL;
    }
    eth_eap_unlock();
    return ctx;
}

static void eth_eap_release_ctx(eth_eap_ctx_t *ctx)
{
    if (ctx) {
        atomic_fetch_sub(&ctx->api_refs, 1);
    }
}

static bool eth_eap_addr_is_zero(const uint8_t addr[ETH_ALEN])
{
    static const uint8_t zero_addr[ETH_ALEN] = {0};
    return os_memcmp(addr, zero_addr, ETH_ALEN) == 0;
}

esp_err_t eth_eap_set_port_state(eth_eap_ctx_t *ctx, esp_eth_port_auth_state_t state)
{
    if (!ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    return esp_eth_security_set_port_auth(ctx->security_ctx, state);
}

esp_err_t eth_eap_send_eapol(eth_eap_ctx_t *ctx, uint8_t eapol_type,
                             const uint8_t *data, size_t data_len)
{
    if (!ctx || data_len > UINT16_MAX ||
            data_len > SIZE_MAX - ETH_HLEN - sizeof(struct ieee802_1x_hdr)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (data_len != 0 && !data) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t frame_len = ETH_HLEN + sizeof(struct ieee802_1x_hdr) + data_len;
    uint8_t *frame = os_malloc(frame_len);
    if (!frame) {
        return ESP_ERR_NO_MEM;
    }

    const uint8_t *dest = eth_eap_addr_is_zero(ctx->auth_addr) ?
                          PAE_GROUP_ADDR : ctx->auth_addr;
    os_memcpy(frame, dest, ETH_ALEN);
    os_memcpy(frame + ETH_ALEN, ctx->own_addr, ETH_ALEN);

    frame[12] = (ESP_ETH_SECURITY_EAPOL_ETHERTYPE >> 8) & 0xFF;
    frame[13] = ESP_ETH_SECURITY_EAPOL_ETHERTYPE & 0xFF;

    struct ieee802_1x_hdr *eapol = (struct ieee802_1x_hdr *)(frame + ETH_HLEN);
    eapol->version = 1;
    eapol->type = eapol_type;
    eapol->length = htons(data_len);

    if (data && data_len > 0) {
        os_memcpy(frame + 14 + sizeof(struct ieee802_1x_hdr), data, data_len);
    }

    esp_err_t ret = esp_eth_security_send_eapol(ctx->security_ctx, frame, frame_len);
    os_free(frame);

    return ret;
}

static void eth_eap_auth_timeout_cb(void *eloop_ctx, void *timeout_ctx)
{
    eth_eap_ctx_t *ctx = (eth_eap_ctx_t *)eloop_ctx;

    if (!ctx->auth_in_progress || !atomic_load(&ctx->desired_running)) {
        return;
    }

    if (ctx->retry_count < ctx->max_retries) {
        ctx->retry_count++;
        wpa_printf(MSG_WARNING, "EAP: Auth timeout, retry %lu/%lu",
                   (unsigned long)ctx->retry_count, (unsigned long)ctx->max_retries);
        ESP_LOGW("eth_eap", "EAP: Auth timeout, retry %lu/%lu",
                 (unsigned long)ctx->retry_count, (unsigned long)ctx->max_retries);
        /* A retry is a fresh authenticator-discovery attempt. Do not keep
         * unicasting EAPOL-Start to a stale or forged peer learned earlier. */
        os_memset(ctx->auth_addr, 0, ETH_ALEN);
        eth_eap_sm_deinit(ctx);
        eth_eap_send_eapol(ctx, IEEE802_1X_TYPE_EAPOL_START, NULL, 0);
        if (eloop_register_timeout(ctx->auth_timeout_ms / 1000,
                                   (ctx->auth_timeout_ms % 1000) * 1000,
                                   eth_eap_auth_timeout_cb, ctx, NULL) < 0) {
            eth_eap_fail_closed(ctx, "cannot arm authentication retry deadline");
        }
    } else {
        wpa_printf(MSG_ERROR, "EAP: Authentication failed after %lu retries", (unsigned long)ctx->max_retries);
        ctx->auth_in_progress = false;
        esp_eth_security_set_port_auth(ctx->security_ctx, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
        bool success = false;
        esp_eth_security_notify_auth_done(ctx->security_ctx, success);
    }
}

static void eth_eap_reauth_timeout_cb(void *eloop_ctx, void *timeout_ctx)
{
    eth_eap_ctx_t *ctx = (eth_eap_ctx_t *)eloop_ctx;
    if (!atomic_load(&ctx->desired_running)) {
        return;
    }

    wpa_printf(MSG_INFO, "EAP: Re-authentication triggered");
    /* Preserve the existing run intent. A concurrent STOP must win over
     * already-dequeued reauth work rather than being overwritten here. */
    if (eloop_register_timeout(0, 0, eth_eap_start_cb, ctx, NULL) < 0) {
        eth_eap_fail_closed(ctx, "cannot schedule due reauthentication");
    }
}

/* The dispatcher owns all EAP state. Failure to program its deadlines must
 * withdraw the previous EAP authorization and the EAP-derived MKA generation,
 * never silently leave a secure port open without the required timeout. */
static void eth_eap_fail_closed(eth_eap_ctx_t *ctx, const char *reason)
{
    wpa_printf(MSG_ERROR, "EAP: fail-closed: %s", reason);
    eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_reauth_timeout_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_start_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_reauth_resume_cb, ctx, NULL);
    ctx->reauth_quiescing = false;
    atomic_store(&ctx->desired_running, false);
    ctx->auth_in_progress = false;
    ctx->method_success_pending = false;
    ctx->method_success_identifier = 0;
#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (esp_eth_mka_is_initialized(ctx->eth_handle)) {
        (void)esp_eth_mka_notify_eap_reauth_start(ctx->eth_handle);
    }
#endif
    (void)esp_eth_security_fail_session(ctx->security_ctx, ESP_ERR_NO_MEM);
}

static uint32_t eth_eap_method_mask(uint8_t eap_type)
{
    switch (eap_type) {
    case EAP_TYPE_TLS: return ESP_ETH_EAP_METHOD_TLS;
    case EAP_TYPE_PEAP: return ESP_ETH_EAP_METHOD_PEAP;
    case EAP_TYPE_TTLS: return ESP_ETH_EAP_METHOD_TTLS;
    default: return 0;
    }
}

static bool eth_eap_method_allowed(const eth_eap_ctx_t *ctx, uint8_t eap_type)
{
    uint32_t bit = eth_eap_method_mask(eap_type);
    return bit != 0 && (ctx->allowed_methods & bit) != 0;
}

static bool eth_eap_method_usable(const eth_eap_ctx_t *ctx,
                                  const struct eap_sm *sm,
                                  uint8_t eap_type)
{
    if (!eth_eap_method_allowed(ctx, eap_type) ||
            !eap_peer_get_eap_method(EAP_VENDOR_IETF, eap_type)) {
        return false;
    }

    switch (eap_type) {
    case EAP_TYPE_TLS:
        /* Mutual EAP-TLS is unusable without both halves of the client
         * credential. Advertising it in a Nak, or accepting a direct Request,
         * would enter an exchange that cannot complete. */
        return sm->config.client_cert && sm->config.private_key;
    case EAP_TYPE_PEAP:
    case EAP_TYPE_TTLS:
        /* Every inner method exposed by this adapter is password based. */
        return sm->config.identity && sm->config.identity_len > 0 &&
               sm->config.password && sm->config.password_len > 0;
    default:
        return false;
    }
}

static size_t eth_eap_collect_nak_methods(const eth_eap_ctx_t *ctx,
                                          const struct eap_sm *sm,
                                          uint8_t methods[3])
{
    static const uint8_t supported[] = {EAP_TYPE_TLS, EAP_TYPE_PEAP, EAP_TYPE_TTLS};
    size_t count = 0;

    for (size_t i = 0; i < ARRAY_SIZE(supported); i++) {
        uint8_t method = supported[i];
        if (!eth_eap_method_usable(ctx, sm, method)) {
            continue;
        }
        methods[count++] = method;
    }
    return count;
}

static struct wpabuf *eth_eap_build_nak(const eth_eap_ctx_t *ctx,
                                        struct eap_sm *sm,
                                        uint8_t requested_type, uint8_t id)
{
    uint8_t methods[3];
    size_t count = eth_eap_collect_nak_methods(ctx, sm, methods);
    size_t entries = count ? count : 1;
    struct wpabuf *resp;

    if (requested_type == EAP_TYPE_EXPANDED) {
        resp = eap_msg_alloc(EAP_VENDOR_IETF, EAP_TYPE_EXPANDED,
                             7 + 8 * entries, EAP_CODE_RESPONSE, id);
        if (!resp) {
            return NULL;
        }
        wpabuf_put_be24(resp, EAP_VENDOR_IETF);
        wpabuf_put_be32(resp, EAP_TYPE_NAK);
        for (size_t i = 0; i < entries; i++) {
            wpabuf_put_u8(resp, EAP_TYPE_EXPANDED);
            wpabuf_put_be24(resp, EAP_VENDOR_IETF);
            wpabuf_put_be32(resp, count ? methods[i] : EAP_TYPE_NONE);
        }
    } else {
        resp = eap_msg_alloc(EAP_VENDOR_IETF, EAP_TYPE_NAK,
                             entries, EAP_CODE_RESPONSE, id);
        if (!resp) {
            return NULL;
        }
        for (size_t i = 0; i < entries; i++) {
            wpabuf_put_u8(resp, count ? methods[i] : EAP_TYPE_NONE);
        }
    }

    return resp;
}

static const char *eth_eap_phase2_for_method(const eth_eap_ctx_t *ctx,
                                             uint8_t outer_type)
{
    if (outer_type == EAP_TYPE_PEAP) {
        /* Ethernet PEAP currently supports the compiled-in MSCHAPv2 peer.
         * The public selector is TTLS-specific and must not leak into PEAP. */
        return "auth=MSCHAPV2";
    }
    if (outer_type != EAP_TYPE_TTLS) {
        return NULL;
    }

    switch (ctx->creds.ttls_phase2) {
    case ESP_ETH_EAP_TTLS_PHASE2_PAP: return "auth=PAP";
    case ESP_ETH_EAP_TTLS_PHASE2_CHAP: return "auth=CHAP";
    case ESP_ETH_EAP_TTLS_PHASE2_MSCHAP: return "auth=MSCHAP";
    case ESP_ETH_EAP_TTLS_PHASE2_MSCHAPV2:
    default: return "auth=MSCHAPV2";
    }
}

static int eth_eap_config_init(eth_eap_ctx_t *ctx, struct eap_sm *sm)
{
    eth_eap_credentials_t *creds = &ctx->creds;

    if (!creds->ca_cert || creds->ca_cert_len <= 0 ||
            !creds->server_domain || creds->server_domain_len <= 0) {
        wpa_printf(MSG_ERROR,
                   "EAP: trusted CA and expected server domain are mandatory");
        return -1;
    }

    os_memset(&sm->config, 0, sizeof(struct eap_peer_config));
    sm->config.fragment_size = 1400;

    sm->config.domain_match = os_strdup((const char *)creds->server_domain);
    if (!sm->config.domain_match) {
        return -1;
    }

    size_t method_count = 0;
    method_count += !!(ctx->allowed_methods & ESP_ETH_EAP_METHOD_TLS);
    method_count += !!(ctx->allowed_methods & ESP_ETH_EAP_METHOD_PEAP);
    method_count += !!(ctx->allowed_methods & ESP_ETH_EAP_METHOD_TTLS);
    sm->config.eap_methods = os_zalloc((method_count + 1) *
                                       sizeof(*sm->config.eap_methods));
    if (!sm->config.eap_methods) {
        return -1;
    }

    size_t method_index = 0;
    if (ctx->allowed_methods & ESP_ETH_EAP_METHOD_TLS) {
        sm->config.eap_methods[method_index++] = (struct eap_method_type) {
            .vendor = EAP_VENDOR_IETF, .method = EAP_TYPE_TLS
        };
    }
    if (ctx->allowed_methods & ESP_ETH_EAP_METHOD_PEAP) {
        sm->config.eap_methods[method_index++] = (struct eap_method_type) {
            .vendor = EAP_VENDOR_IETF, .method = EAP_TYPE_PEAP
        };
    }
    if (ctx->allowed_methods & ESP_ETH_EAP_METHOD_TTLS) {
        sm->config.eap_methods[method_index++] = (struct eap_method_type) {
            .vendor = EAP_VENDOR_IETF, .method = EAP_TYPE_TTLS
        };
    }
    sm->config.eap_methods[method_index] = (struct eap_method_type) {
        .vendor = EAP_VENDOR_IETF, .method = EAP_TYPE_NONE
    };

    /* username is the real/inner identity. identity is the outer identity
     * for tunneled methods, and falls back to the real identity for EAP-TLS. */
    const uint8_t *real_identity = creds->username ? creds->username : creds->identity;
    int real_identity_len = creds->username ? creds->username_len : creds->identity_len;
    if (real_identity && real_identity_len > 0) {
        sm->config.identity = os_memdup(real_identity, real_identity_len);
        if (!sm->config.identity) {
            return -1;
        }
        sm->config.identity_len = real_identity_len;
    }

    if (creds->username && creds->username_len > 0 &&
            creds->identity && creds->identity_len > 0) {
        sm->config.anonymous_identity = os_memdup(creds->identity, creds->identity_len);
        if (!sm->config.anonymous_identity) {
            return -1;
        }
        sm->config.anonymous_identity_len = creds->identity_len;
    }

    if (creds->password && creds->password_len > 0) {
        sm->config.password = os_memdup(creds->password, creds->password_len);
        if (!sm->config.password) {
            return -1;
        }
        sm->config.password_len = creds->password_len;
    }

    return 0;
}

static int eth_eap_blob_init(eth_eap_ctx_t *ctx, struct eap_sm *sm)
{
    eth_eap_credentials_t *creds = &ctx->creds;

    if (creds->client_cert && creds->client_cert_len > 0) {
        sm->blob[0].name = os_strdup("CLC");
        if (!sm->blob[0].name) {
            return -1;
        }
        sm->blob[0].data = creds->client_cert;
        /* The private API documents certificate/key blobs as PEM. Mbed TLS
         * requires the terminating NUL to be included in the PEM input
         * length; copy_cred() always reserves and writes that byte. */
        sm->blob[0].len = (size_t)creds->client_cert_len + 1U;
        sm->config.client_cert = (u8 *)sm->blob[0].name;
    }

    if (creds->private_key && creds->private_key_len > 0) {
        sm->blob[1].name = os_strdup("PVK");
        if (!sm->blob[1].name) {
            return -1;
        }
        sm->blob[1].data = creds->private_key;
        sm->blob[1].len = (size_t)creds->private_key_len + 1U;
        sm->config.private_key = (u8 *)sm->blob[1].name;
        sm->config.private_key_passwd = creds->private_key_password;
    }

    if (creds->ca_cert && creds->ca_cert_len > 0) {
        sm->blob[2].name = os_strdup("CAC");
        if (!sm->blob[2].name) {
            return -1;
        }
        sm->blob[2].data = creds->ca_cert;
        sm->blob[2].len = (size_t)creds->ca_cert_len + 1U;
        sm->config.ca_cert = (u8 *)sm->blob[2].name;
    }

    return 0;
}

static void eth_eap_sm_deinit(eth_eap_ctx_t *ctx)
{
    struct eap_sm *sm = ctx->eap_sm;
    ctx->method_success_pending = false;
    ctx->method_success_identifier = 0;
    ctx->method_selected = false;
    ctx->selected_method = 0;
    if (!sm) {
        wpabuf_free(ctx->last_resp);
        ctx->last_resp = NULL;
        return;
    }

    /* Method-private state can retain references into eap_peer_config.
     * Tear it down before releasing the backing configuration storage. */
    if (sm->m && sm->eap_method_priv) {
        sm->m->deinit(sm, sm->eap_method_priv);
        sm->eap_method_priv = NULL;
    }
    sm->m = NULL;

    os_free(sm->config.identity);
    sm->config.identity = NULL;
    os_free(sm->config.anonymous_identity);
    sm->config.anonymous_identity = NULL;
    if (sm->config.password) {
        size_t password_len = sm->config.password_len;
        forced_memzero(sm->config.password, password_len);
#if CONFIG_ETH_MACSEC_TEST_ENABLE
        bool zeroized = true;
        for (size_t i = 0; i < password_len; i++) {
            if (sm->config.password[i] != 0) {
                zeroized = false;
                break;
            }
        }
        atomic_store(&s_test_password_copy_zeroized, zeroized);
        atomic_store(&s_test_password_copy_zeroized_len, password_len);
#endif
        os_free(sm->config.password);
        sm->config.password = NULL;
        sm->config.password_len = 0;
    }
    os_free(sm->config.domain_match);
    sm->config.domain_match = NULL;
    os_free(sm->config.eap_methods);
    sm->config.eap_methods = NULL;

    for (int i = 0; i < 4; i++) {
        os_free((void *)sm->blob[i].name);
        sm->blob[i].name = NULL;
    }

    if (sm->ssl_ctx) {
        tls_deinit(sm->ssl_ctx);
    }

    if (sm->eapKeyData) {
        bin_clear_free(sm->eapKeyData, sm->eapKeyDataLen);
        sm->eapKeyData = NULL;
        sm->eapKeyDataLen = 0;
    }

    wpabuf_free(sm->lastRespData);
    wpabuf_free(ctx->last_req);
    ctx->last_req = NULL;
    wpabuf_free(ctx->last_resp);
    ctx->last_resp = NULL;
    os_free(sm);
    ctx->eap_sm = NULL;
    ctx->ssl_ctx = NULL;
}

static int eth_eap_sm_init(eth_eap_ctx_t *ctx)
{
    struct eap_sm *sm;

    if (ctx->eap_sm) {
        wpa_printf(MSG_WARNING, "EAP: EAP SM already initialized, reinitializing");
        eth_eap_sm_deinit(ctx);
    }

    sm = os_zalloc(sizeof(*sm));
    if (!sm) {
        return -1;
    }

    ctx->eap_sm = sm;
    os_memcpy(sm->ownaddr, ctx->own_addr, 6);
    /* EAP Identifier 255 is valid; duplicate detection is request-cache based. */
    sm->current_identifier = 0;
    sm->workaround = 1;

    if (eth_eap_config_init(ctx, sm) != 0) {
        wpa_printf(MSG_ERROR, "EAP: Failed to init EAP config");
        goto err;
    }

    if (eth_eap_blob_init(ctx, sm) != 0) {
        wpa_printf(MSG_ERROR, "EAP: Failed to init EAP blobs");
        goto err;
    }

    sm->ssl_ctx = tls_init(NULL);
    if (!sm->ssl_ctx) {
        wpa_printf(MSG_ERROR, "EAP: Failed to init TLS");
        goto err;
    }
    ctx->ssl_ctx = sm->ssl_ctx;

    return 0;

err:
    eth_eap_sm_deinit(ctx);
    return -1;
}

static esp_err_t eth_eap_send_response(eth_eap_ctx_t *ctx, struct wpabuf *resp)
{
    if (!resp) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = eth_eap_send_eapol(ctx, IEEE802_1X_TYPE_EAP_PACKET,
                                       wpabuf_head(resp), wpabuf_len(resp));

    wpabuf_free(ctx->last_resp);
    ctx->last_resp = wpabuf_dup(resp);

    return ret;
}

static esp_err_t eth_eap_send_notification_response(eth_eap_ctx_t *ctx, uint8_t id)
{
    struct wpabuf *resp = eap_msg_alloc(EAP_VENDOR_IETF, EAP_TYPE_NOTIFICATION,
                                        0, EAP_CODE_RESPONSE, id);
    if (!resp) {
        return ESP_ERR_NO_MEM;
    }

    /* Notification is out-of-band to the authentication method. Do not put
     * it in the method Request/Response retransmission cache or mutate the
     * method completion state. */
    esp_err_t ret = eth_eap_send_eapol(ctx, IEEE802_1X_TYPE_EAP_PACKET,
                                       wpabuf_head(resp), wpabuf_len(resp));
    wpabuf_free(resp);
    return ret;
}

static bool eth_eap_validate_packet(const uint8_t *eap_data, size_t available_len,
                                    uint16_t *validated_len)
{
    if (!eap_data || available_len < sizeof(struct eap_hdr)) {
        return false;
    }

    const struct eap_hdr *hdr = (const struct eap_hdr *)eap_data;
    uint16_t len = be_to_host16(hdr->length);
    if (len < sizeof(struct eap_hdr) || len > available_len) {
        wpa_printf(MSG_WARNING, "EAP: Invalid EAP length %u (available=%zu)", len, available_len);
        return false;
    }

    /* RFC 3748 section 4.1: Request and Response packets carry a mandatory
     * Type byte after the common four-byte EAP header. Validate this before
     * learning an authenticator or changing an established session. */
    if ((hdr->code == EAP_CODE_REQUEST || hdr->code == EAP_CODE_RESPONSE) &&
            len < sizeof(struct eap_hdr) + 1) {
        wpa_printf(MSG_WARNING, "EAP: Invalid Request/Response EAP length %u", len);
        return false;
    }

    /* RFC 3748 section 4.2 requires Success/Failure to contain only the
     * four-byte EAP header. Silently reject malformed terminal packets
     * instead of allowing padding to be interpreted as a valid result. */
    if ((hdr->code == EAP_CODE_SUCCESS || hdr->code == EAP_CODE_FAILURE) &&
            len != sizeof(struct eap_hdr)) {
        wpa_printf(MSG_WARNING, "EAP: Invalid terminal EAP length %u", len);
        return false;
    }

    if (validated_len) {
        *validated_len = len;
    }
    return true;
}

static void eth_eap_process_request(eth_eap_ctx_t *ctx, const uint8_t *eap_data, size_t eap_len)
{
    struct eap_sm *sm = ctx->eap_sm;
    struct eap_hdr *hdr;
    struct wpabuf *resp = NULL;
    uint16_t len = 0;

    if (!eth_eap_validate_packet(eap_data, eap_len, &len)) {
        return;
    }

    hdr = (struct eap_hdr *)eap_data;
    uint8_t code = hdr->code;
    uint8_t id = hdr->identifier;
    eap_len = len;

    wpa_printf(MSG_INFO, "EAP: code=%d id=%d len=%d", code, id, len);

    if (code == EAP_CODE_REQUEST) {
        uint8_t eap_type = eap_data[sizeof(struct eap_hdr)];

        if (eap_type == EAP_TYPE_NOTIFICATION) {
            /* RFC 3748 §5.2: Notification is acknowledged immediately and
             * does not change peer authentication state. A Notification
             * outside an active conversation is not a reauthentication
             * trigger and is silently discarded. */
            if (ctx->auth_in_progress) {
                (void)eth_eap_send_notification_response(ctx, id);
            }
            return;
        }

        if (ctx->method_selected && eap_type != ctx->selected_method) {
            /* RFC 3748 §2.1 forbids changing authentication methods after
             * the first non-Nak method Response. Identity requery is covered
             * by the same rule; only Notification is excepted above. */
            wpa_printf(MSG_WARNING,
                       "EAP: silently discarding method switch %u -> %u",
                       ctx->selected_method, eap_type);
            return;
        }
    }

    if (!sm) {
        if (eth_eap_sm_init(ctx) != 0) {
            wpa_printf(MSG_ERROR, "EAP: Failed to init EAP SM");
            return;
        }
        sm = ctx->eap_sm;
    }

    if (code == EAP_CODE_REQUEST) {
        /* Retransmission means the exact same Request, not merely the same
         * 8-bit Identifier. This also makes Identifier 255 valid for the first
         * Request and prevents replaying a response cached for different data. */
        bool exact_duplicate = ctx->last_req && ctx->last_resp &&
                               wpabuf_len(ctx->last_req) == eap_len &&
                               os_memcmp(wpabuf_head(ctx->last_req), eap_data, eap_len) == 0;
        if (exact_duplicate) {
            eth_eap_send_eapol(ctx, IEEE802_1X_TYPE_EAP_PACKET,
                               wpabuf_head(ctx->last_resp), wpabuf_len(ctx->last_resp));
            eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
            if (eloop_register_timeout(ctx->auth_timeout_ms / 1000,
                                       (ctx->auth_timeout_ms % 1000) * 1000,
                                       eth_eap_auth_timeout_cb, ctx, NULL) < 0) {
                eth_eap_fail_closed(ctx, "cannot refresh duplicate-request deadline");
            }
            return;
        }

        wpabuf_free(ctx->last_req);
        ctx->last_req = wpabuf_alloc_copy(eap_data, eap_len);
        wpabuf_free(ctx->last_resp);
        ctx->last_resp = NULL;
        sm->current_identifier = id;
        /* Any new Request supersedes the previous method result. Only the
         * method processing this exact Request may authorize a later Success. */
        ctx->method_success_pending = false;
        ctx->method_success_identifier = 0;

        /* Only an accepted, syntactically complete Request refreshes the
         * authentication deadline. Rejected terminal/unknown packets cannot
         * keep an attempt alive indefinitely. */
        eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
        if (eloop_register_timeout(ctx->auth_timeout_ms / 1000,
                                   (ctx->auth_timeout_ms % 1000) * 1000,
                                   eth_eap_auth_timeout_cb, ctx, NULL) < 0) {
            eth_eap_fail_closed(ctx, "cannot refresh request deadline");
            return;
        }
    }

    switch (code) {
    case EAP_CODE_REQUEST: {
        uint8_t eap_type = eap_data[sizeof(struct eap_hdr)];
        wpa_printf(MSG_INFO, "EAP: EAP Request: type=%d", eap_type);

        if (eap_type == EAP_TYPE_IDENTITY) {
            resp = eap_sm_build_identity_resp(sm, id, 0);
            if (resp) {
                eth_eap_send_response(ctx, resp);
                wpabuf_free(resp);
            }
        } else {
            if (!eth_eap_method_allowed(ctx, eap_type)) {
                wpa_printf(MSG_WARNING,
                           "EAP: method %u rejected by configured policy",
                           eap_type);
                ESP_LOGW("eth_eap",
                         "EAP method %u rejected by configured policy",
                         eap_type);
                resp = eth_eap_build_nak(ctx, sm, eap_type, id);
                if (resp) {
                    eth_eap_send_response(ctx, resp);
                    wpabuf_free(resp);
                }
                return;
            }
            if (!eth_eap_method_usable(ctx, sm, eap_type)) {
                wpa_printf(MSG_WARNING,
                           "EAP: method %u is unavailable or lacks required credentials",
                           eap_type);
                ESP_LOGW("eth_eap",
                         "EAP method %u cannot be used with current Ethernet credentials",
                         eap_type);
                resp = eth_eap_build_nak(ctx, sm, eap_type, id);
                if (resp) {
                    eth_eap_send_response(ctx, resp);
                    wpabuf_free(resp);
                }
                return;
            }

            struct wpabuf req_buf;
            wpabuf_set(&req_buf, eap_data, eap_len);

            const struct eap_method *m = eap_peer_get_eap_method(EAP_VENDOR_IETF, eap_type);
            if (!m) {
                wpa_printf(MSG_WARNING,
                           "EAP: requested method %u is unavailable in this build",
                           eap_type);
                resp = eth_eap_build_nak(ctx, sm, eap_type, id);
                if (resp) {
                    eth_eap_send_response(ctx, resp);
                    wpabuf_free(resp);
                }
                return;
            }

            if (sm->m != m) {
                if (eap_type == EAP_TYPE_PEAP || eap_type == EAP_TYPE_TTLS) {
                    sm->config.phase2 = eth_eap_phase2_for_method(ctx, eap_type);
                }
                if (sm->m && sm->eap_method_priv) {
                    sm->m->deinit(sm, sm->eap_method_priv);
                }
                sm->m = m;
#if CONFIG_ETH_MACSEC_TEST_ENABLE
                if (atomic_exchange(&s_test_fail_next_method_init, false)) {
                    sm->eap_method_priv = NULL;
                } else
#endif
                {
                    sm->eap_method_priv = m->init(sm);
                }
                if (!sm->eap_method_priv) {
                    /* Do not retain m with a NULL private method context:
                     * a later same-type Request would call m->process(NULL). */
                    sm->m = NULL;
                    eth_eap_fail_closed(ctx, "EAP method initialization failed");
                    return;
                }
            }

            struct eap_method_ret ret_val = {0};
            resp = m->process(sm, sm->eap_method_priv, &ret_val, &req_buf);

            if (resp) {
                /* Producing the first non-Nak authentication-method Response
                 * commits this conversation to that outer EAP Type. Keep the
                 * commitment even if the immediate L2 send fails: a retry can
                 * retransmit the cached Response, but a forged Type switch
                 * must not turn a transient TX failure into negotiation. */
                if (!ctx->method_selected) {
                    ctx->method_selected = true;
                    ctx->selected_method = eap_type;
                }
                eth_eap_send_response(ctx, resp);
                wpabuf_free(resp);
            }

            /* Mirror the peer state-machine acceptance rule closely enough
             * for this Ethernet adapter: an outer EAP Success is actionable
             * only after the selected method reports conditional/unconditional
             * success at a point where the method may finish. TLS 1.3 uses
             * METHOD_MAY_CONT while waiting for an optional NewSessionTicket. */
            if (!ret_val.ignore &&
                    (ret_val.methodState == METHOD_DONE ||
                     ret_val.methodState == METHOD_MAY_CONT) &&
                    (ret_val.decision == DECISION_COND_SUCC ||
                     ret_val.decision == DECISION_UNCOND_SUCC)) {
                ctx->method_success_pending = true;
                ctx->method_success_identifier = id;
            }

            if (ret_val.methodState == METHOD_DONE && ret_val.decision == DECISION_FAIL) {
                esp_eth_security_set_port_auth(ctx->security_ctx, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
                bool success = false;
                esp_eth_security_notify_auth_done(ctx->security_ctx, success);
                ctx->auth_in_progress = false;
            }
        }
        break;
    }
    case EAP_CODE_SUCCESS: {
        /* RFC 3748: Success is meaningful only after the authentication
         * method has completed successfully, and its Identifier must match
         * the Response it concludes. Without this gate, a forged first
         * EAP-Success could authorize an EAP-only controlled port. */
        if (!ctx->auth_in_progress || !ctx->method_success_pending ||
                id != ctx->method_success_identifier) {
            wpa_printf(MSG_WARNING,
                       "EAP: ignoring unexpected EAP-Success id=%u (pending=%d expected=%u active=%d)",
                       id, ctx->method_success_pending, ctx->method_success_identifier,
                       ctx->auth_in_progress);
            ESP_LOGW("eth_eap", "EAP: ignoring unexpected EAP-Success id=%u", id);
            return;
        }

        wpa_printf(MSG_INFO, "EAP: EAP-Success!");
        ctx->method_success_pending = false;
        ctx->method_success_identifier = 0;
        eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
        ctx->auth_in_progress = false;

        if (sm->m && sm->m->isKeyAvailable && sm->m->isKeyAvailable(sm, sm->eap_method_priv)) {
            size_t key_len;
            u8 *key = sm->m->getKey(sm, sm->eap_method_priv, &key_len);
            if (key) {
                if (sm->eapKeyData) {
                    bin_clear_free(sm->eapKeyData, sm->eapKeyDataLen);
                }
                sm->eapKeyData = key;
                sm->eapKeyDataLen = key_len;
            }
        }

        bool mka_required = false;
#if CONFIG_ETH_MACSEC_MKA_ENABLE
        mka_required = esp_eth_mka_is_initialized(ctx->eth_handle);
#endif

        /* EAP authentication and complete session readiness are distinct.
         * EAP-only does not require exported key material; EAP-derived MKA does. */
#if CONFIG_ETH_MACSEC_TEST_ENABLE
        if (atomic_load(&s_test_pause_success_commit)) {
            atomic_store(&s_test_success_commit_entered, true);
            while (atomic_load(&s_test_pause_success_commit)) {
                os_sleep(0, 1000);
            }
        }
#endif
        esp_err_t auth_ret = esp_eth_security_notify_auth_done(ctx->security_ctx, true);
        if (auth_ret != ESP_OK) {
            wpa_printf(MSG_WARNING,
                       "EAP: ignoring Success after link/attempt generation changed");
            break;
        }

#if CONFIG_ETH_MACSEC_MKA_ENABLE
        if (mka_required) {
            if (!sm->eapKeyData || sm->eapKeyDataLen < 16) {
                wpa_printf(MSG_ERROR, "EAP: success without usable key material for MKA");
                esp_eth_security_fail_session(ctx->security_ctx, ESP_ERR_INVALID_STATE);
                break;
            }

            u8 *session_id = NULL;
            size_t session_id_len = 0;
            if (sm->m && sm->m->getSessionId) {
                session_id = sm->m->getSessionId(sm, sm->eap_method_priv, &session_id_len);
            }

            esp_err_t mka_ret = ESP_ERR_INVALID_STATE;
            if (session_id && session_id_len > 0) {
                mka_ret = esp_eth_mka_notify_eap_success(ctx->eth_handle,
                                                         sm->eapKeyData, sm->eapKeyDataLen,
                                                         ctx->auth_addr,
                                                         session_id, session_id_len);
            } else {
                wpa_printf(MSG_ERROR, "EAP: success without usable Session-Id for EAP-derived MKA");
            }
            if (session_id) {
                bin_clear_free(session_id, session_id_len);
            }

            if (mka_ret != ESP_OK) {
                wpa_printf(MSG_ERROR, "EAP: EAP-derived MKA transition failed: %s",
                           esp_err_to_name(mka_ret));
                esp_eth_security_fail_session(ctx->security_ctx, mka_ret);
                break;
            }
        }
#else
        (void)mka_required;
#endif

        uint32_t reauth_period_sec = atomic_load(&ctx->reauth_period_sec);
        if (reauth_period_sec > 0) {
            if (eloop_register_timeout(reauth_period_sec, 0,
                                       eth_eap_reauth_timeout_cb, ctx, NULL) < 0) {
                eth_eap_fail_closed(ctx, "cannot arm periodic reauthentication");
            }
        }
        break;
    }

    case EAP_CODE_FAILURE: {
        /* Failure is fail-closed, but still reject terminal packets that do
         * not correspond to the currently outstanding Request. */
        if (!ctx->auth_in_progress || id != sm->current_identifier) {
            wpa_printf(MSG_WARNING,
                       "EAP: ignoring unexpected EAP-Failure id=%u (expected=%u active=%d)",
                       id, sm->current_identifier, ctx->auth_in_progress);
            return;
        }

        wpa_printf(MSG_WARNING, "EAP: EAP-Failure");
        ctx->method_success_pending = false;
        ctx->method_success_identifier = 0;
        eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
        ctx->auth_in_progress = false;
        esp_eth_security_set_port_auth(ctx->security_ctx, ESP_ETH_PORT_AUTH_UNAUTHORIZED);
        bool success = false;
        esp_eth_security_notify_auth_done(ctx->security_ctx, success);
        break;
    }
    }
}

esp_err_t eth_eap_rx_handler(esp_eth_handle_t eth_handle, const uint8_t *buffer, uint32_t length)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }

    if (length < 14 + sizeof(struct ieee802_1x_hdr)) {
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_SIZE;
    }

    struct ieee802_1x_hdr *eapol = (struct ieee802_1x_hdr *)(buffer + 14);
    uint16_t eapol_len = ntohs(eapol->length);

    if (eapol->type == IEEE802_1X_TYPE_EAP_PACKET) {
        if (eapol_len < sizeof(struct eap_hdr) ||
                length < 14 + sizeof(struct ieee802_1x_hdr) + eapol_len) {
            eth_eap_release_ctx(ctx);
            return ESP_ERR_INVALID_SIZE;
        }

        if (!atomic_load(&ctx->desired_running) || ctx->reauth_quiescing) {
            eth_eap_release_ctx(ctx);
            return ESP_ERR_INVALID_STATE;
        }

        const uint8_t *dst = buffer;
        const uint8_t *src = buffer + ETH_ALEN;
        const uint8_t *eap_data = buffer + 14 + sizeof(struct ieee802_1x_hdr);
        const struct eap_hdr *eap = (const struct eap_hdr *)eap_data;
        uint16_t validated_eap_len = 0;

        /* A Request is security-significant before method processing: it can
         * select the authenticator and can withdraw an established session for
         * unsolicited reauthentication. Validate the complete inner EAP
         * packet before either state transition. */
        if (!eth_eap_validate_packet(eap_data, eapol_len, &validated_eap_len)) {
            eth_eap_release_ctx(ctx);
            return ESP_ERR_INVALID_SIZE;
        }

        if (os_memcmp(dst, ctx->own_addr, ETH_ALEN) != 0 &&
                os_memcmp(dst, PAE_GROUP_ADDR, ETH_ALEN) != 0) {
            wpa_printf(MSG_WARNING, "EAP: ignoring frame for unexpected destination " MACSTR,
                       MAC2STR(dst));
            eth_eap_release_ctx(ctx);
            return ESP_ERR_INVALID_STATE;
        }

        if (eth_eap_addr_is_zero(ctx->auth_addr)) {
            /* The authenticator is discovered by a Request, never by an
             * unauthenticated terminal packet. Otherwise a forged first
             * Success/Failure can pin auth_addr to an attacker and prevent the
             * real authenticator from completing the exchange. */
            if (eap->code != EAP_CODE_REQUEST) {
                if (eap->code == EAP_CODE_SUCCESS) {
                    wpa_printf(MSG_WARNING,
                               "EAP: ignoring unexpected EAP-Success before authenticator discovery");
                    ESP_LOGW("eth_eap", "EAP: ignoring unexpected EAP-Success before authenticator discovery");
                } else {
                    wpa_printf(MSG_WARNING,
                               "EAP: ignoring EAP code=%u before authenticator discovery",
                               eap->code);
                }
                eth_eap_release_ctx(ctx);
                return ESP_ERR_INVALID_STATE;
            }
            os_memcpy(ctx->auth_addr, src, ETH_ALEN);
        } else if (os_memcmp(ctx->auth_addr, src, ETH_ALEN) != 0) {
            wpa_printf(MSG_WARNING, "EAP: ignoring frame from unexpected authenticator " MACSTR,
                       MAC2STR(src));
            eth_eap_release_ctx(ctx);
            return ESP_ERR_INVALID_STATE;
        }

        /* An authenticator may initiate reauthentication with a fresh Request
         * without waiting for a supplicant EAPOL-Start. Treat that Request as
         * a new fail-closed attempt instead of mutating the old authorized SM. */
        if (eap->code == EAP_CODE_REQUEST && !ctx->auth_in_progress &&
                eap_data[sizeof(struct eap_hdr)] != EAP_TYPE_NOTIFICATION) {
#if CONFIG_ETH_MACSEC_MKA_ENABLE
            if (esp_eth_mka_is_initialized(ctx->eth_handle)) {
                (void)esp_eth_mka_notify_eap_reauth_start(ctx->eth_handle);
            }
#endif
            esp_eth_security_set_port_auth(ctx->security_ctx, ESP_ETH_PORT_AUTH_AUTHENTICATING);
            eloop_cancel_timeout(eth_eap_reauth_timeout_cb, ctx, NULL);
            eth_eap_sm_deinit(ctx);
            ctx->auth_in_progress = true;
            ctx->retry_count = 0;
        }

        eth_eap_process_request(ctx, eap_data, validated_eap_len);
    }

    eth_eap_release_ctx(ctx);
    return ESP_OK;
}

static void eth_eap_reauth_resume_cb(void *eloop_ctx, void *timeout_ctx)
{
    eth_eap_ctx_t *ctx = (eth_eap_ctx_t *)eloop_ctx;
    ctx->reauth_quiescing = false;
    eth_eap_start_cb(ctx, timeout_ctx);
}

static void eth_eap_start_cb(void *eloop_ctx, void *timeout_ctx)
{
    eth_eap_ctx_t *ctx = (eth_eap_ctx_t *)eloop_ctx;

    if (!atomic_load(&ctx->desired_running) ||
            !esp_eth_security_is_link_up(ctx->security_ctx)) {
        return;
    }

#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (esp_eth_mka_is_initialized(ctx->eth_handle)) {
        /* Close the old EAP-derived participant before a new EAP exchange.
         * Let Logoff reach the authenticator before Start so queued PEAP
         * fragments cannot bleed into the replacement TLS session. */
        bool reauth = ctx->eap_sm != NULL && !ctx->auth_in_progress;
        (void)esp_eth_mka_notify_eap_reauth_start(ctx->eth_handle);
        if (reauth) {
            esp_err_t logoff_ret = eth_eap_send_eapol(ctx, IEEE802_1X_TYPE_EAPOL_LOGOFF, NULL, 0);
            if (logoff_ret != ESP_OK) {
                wpa_printf(MSG_WARNING, "EAP: reauth Logoff send failed: %d", logoff_ret);
            }
            eth_eap_sm_deinit(ctx);
            esp_eth_security_set_port_auth(ctx->security_ctx,
                                           ESP_ETH_PORT_AUTH_AUTHENTICATING);
            ctx->retry_count = 0;
            os_memset(ctx->auth_addr, 0, ETH_ALEN);
            eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
            ctx->reauth_quiescing = true;
            if (eloop_register_timeout(0, ETH_EAP_REAUTH_LOGOFF_QUIESCE_USEC,
                                       eth_eap_reauth_resume_cb, ctx, NULL) < 0) {
                eth_eap_fail_closed(ctx, "cannot schedule post-Logoff reauthentication");
            }
            return;
        }
    }
#endif
    eth_eap_sm_deinit(ctx);
    esp_eth_security_set_port_auth(ctx->security_ctx, ESP_ETH_PORT_AUTH_AUTHENTICATING);

    ctx->auth_in_progress = true;
    ctx->retry_count = 0;
    os_memset(ctx->auth_addr, 0, ETH_ALEN);

    eth_eap_send_eapol(ctx, IEEE802_1X_TYPE_EAPOL_START, NULL, 0);

    eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
    if (eloop_register_timeout(ctx->auth_timeout_ms / 1000,
                               (ctx->auth_timeout_ms % 1000) * 1000,
                               eth_eap_auth_timeout_cb, ctx, NULL) < 0) {
        eth_eap_fail_closed(ctx, "cannot arm initial authentication deadline");
    }
}

static void eth_eap_stop_cb(void *eloop_ctx, void *timeout_ctx)
{
    eth_eap_ctx_t *ctx = (eth_eap_ctx_t *)eloop_ctx;

    eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_reauth_timeout_cb, ctx, NULL);
    /* A queued zero-delay start (for example from a due reauth timer) must
     * not resurrect EAP after STOP/link-down has reached this boundary. */
    eloop_cancel_timeout(eth_eap_start_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_reauth_resume_cb, ctx, NULL);
    ctx->reauth_quiescing = false;

    ctx->auth_in_progress = false;
    ctx->method_success_pending = false;
    ctx->method_success_identifier = 0;
    (void)eth_eap_send_eapol(ctx, IEEE802_1X_TYPE_EAPOL_LOGOFF, NULL, 0);

#if CONFIG_ETH_MACSEC_MKA_ENABLE
    if (esp_eth_mka_is_initialized(ctx->eth_handle)) {
        /* This is a no-op for independent MKA-PSK sessions. EAP-derived
         * MKA must retire its KaY/SA generation at the explicit EAP STOP
         * boundary so obsolete MKPDUs cannot survive authorization stop. */
        esp_err_t mka_ret = esp_eth_mka_notify_eap_reauth_start(ctx->eth_handle);
        if (mka_ret != ESP_OK) {
            wpa_printf(MSG_ERROR, "EAP: failed to retire EAP-derived MKA on STOP: %s",
                       esp_err_to_name(mka_ret));
        }
    }
#endif

    os_mutex_lock(ctx->cred_lock);
    eth_eap_sm_deinit(ctx);
    ctx->credentials_frozen = false;
    os_mutex_unlock(ctx->cred_lock);

    (void)esp_eth_security_set_port_auth(ctx->security_ctx,
                                         ESP_ETH_PORT_AUTH_UNAUTHORIZED);
}

esp_err_t esp_eth_eap_init(const esp_eth_eap_config_t *config)
{
    if (!config || !config->eth_handle || !config->security_ctx ||
            esp_eth_security_get_eth_handle(config->security_ctx) != config->eth_handle) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t lock_ret = eth_eap_ensure_lock();
    if (lock_ret != ESP_OK) {
        return lock_ret;
    }

    eth_eap_lock();
    if (eth_eap_find_locked(config->eth_handle)) {
        eth_eap_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    eth_eap_ctx_t *ctx = os_zalloc(sizeof(eth_eap_ctx_t));
    if (!ctx) {
        eth_eap_unlock();
        return ESP_ERR_NO_MEM;
    }
    if (esp_supplicant_eap_methods_acquire() != 0) {
        os_free(ctx);
        eth_eap_unlock();
        return ESP_FAIL;
    }
    ctx->methods_acquired = true;
    ctx->cred_lock = os_mutex_create();
    if (!ctx->cred_lock) {
        esp_supplicant_eap_methods_release();
        os_free(ctx);
        eth_eap_unlock();
        return ESP_ERR_NO_MEM;
    }

    ctx->eth_handle = config->eth_handle;
    ctx->security_ctx = config->security_ctx;
    ctx->auto_start_on_connect = config->auto_start_on_connect;
    ctx->auth_timeout_ms = config->auth_timeout_ms ? config->auth_timeout_ms : 30000;
    ctx->max_retries = config->max_retries;
    if (config->allowed_methods & ~ESP_ETH_EAP_METHOD_ALL) {
        os_mutex_delete(ctx->cred_lock);
        esp_supplicant_eap_methods_release();
        os_free(ctx);
        eth_eap_unlock();
        return ESP_ERR_INVALID_ARG;
    }
    ctx->allowed_methods = config->allowed_methods ?
                           config->allowed_methods : ESP_ETH_EAP_METHOD_ALL;
    atomic_init(&ctx->reauth_period_sec, config->reauth_period_sec);
    atomic_init(&ctx->desired_running, false);

    esp_err_t ret = esp_eth_ioctl(config->eth_handle, ETH_CMD_G_MAC_ADDR, ctx->own_addr);
    if (ret != ESP_OK) {
        wpa_printf(MSG_ERROR, "EAP: Failed to get MAC address: %d", ret);
        if (ctx->methods_acquired) {
            esp_supplicant_eap_methods_release();
        }
        os_mutex_delete(ctx->cred_lock);
        ctx->cred_lock = NULL;
        os_free(ctx);
        eth_eap_unlock();
        return ret;
    }
    /* Security handler is now initialized by netif glue, not EAP */

    esp_eth_security_set_port_auth(ctx->security_ctx, ESP_ETH_PORT_AUTH_UNAUTHORIZED);

    atomic_init(&ctx->shutting_down, false);
    atomic_init(&ctx->api_refs, 0);
    ctx->initialized = true;
    ctx->next = s_eth_eap_ctx;
    s_eth_eap_ctx = ctx;

    eth_eap_unlock();
    return ESP_OK;
}

esp_err_t esp_eth_eap_deinit(esp_eth_handle_t eth_handle)
{
    /* Timer/EAPOL callbacks mutate the EAP state machine in the shared eloop
     * dispatcher. Canceling a timeout does not join a callback that already
     * started, so direct teardown must serialize with that dispatcher too.
     * The unified session teardown already owns this gate; avoid recursive
     * acquisition in that case. */
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }

    if (!atomic_load(&s_eth_eap_lock)) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }

    eth_eap_lock();
    eth_eap_ctx_t *ctx = NULL;
    eth_eap_ctx_t **prev = &s_eth_eap_ctx;
    while (*prev) {
        if ((*prev)->eth_handle == eth_handle) {
            ctx = *prev;
            atomic_store(&ctx->shutting_down, true);
            atomic_store(&ctx->desired_running, false);
            *prev = ctx->next;
            break;
        }
        prev = &(*prev)->next;
    }

    if (!ctx) {
        eth_eap_unlock();
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }

    /* Once unlinked/shutting_down is published, no new API caller can
     * acquire this context. Join callers that acquired a reference before
     * teardown first: start/stop may still enqueue an eloop timeout while
     * holding that reference. The dispatch gate above prevents such a timeout
     * from executing; cancel only after all callers have finished enqueueing. */
    while (atomic_load(&ctx->api_refs) != 0) {
        eth_eap_unlock();
        os_sleep(0, 1000);
        eth_eap_lock();
    }

    eloop_cancel_timeout(eth_eap_auth_timeout_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_reauth_timeout_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_start_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_reauth_resume_cb, ctx, NULL);
    eloop_cancel_timeout(eth_eap_stop_cb, ctx, NULL);

    /* The owning security session remains active/bound until its sublayer is
     * removed, so EAP teardown must leave the controlled port explicitly
     * fail-closed rather than marking security disabled. */
    esp_eth_security_set_port_auth(ctx->security_ctx, ESP_ETH_PORT_AUTH_UNAUTHORIZED);

    /* The EAP/TLS configuration borrows several credential buffers. Destroy
     * the state machine first, then zeroize and release the backing storage. */
    eth_eap_sm_deinit(ctx);
    clear_cred(&ctx->creds.identity, &ctx->creds.identity_len);
    clear_cred(&ctx->creds.username, &ctx->creds.username_len);
    clear_cred(&ctx->creds.password, &ctx->creds.password_len);
    clear_cred(&ctx->creds.ca_cert, &ctx->creds.ca_cert_len);
    clear_cred(&ctx->creds.server_domain, &ctx->creds.server_domain_len);
    clear_cred(&ctx->creds.client_cert, &ctx->creds.client_cert_len);
    clear_cred(&ctx->creds.private_key, &ctx->creds.private_key_len);
    clear_cred(&ctx->creds.private_key_password, &ctx->creds.private_key_password_len);

    wpabuf_free(ctx->last_req);
    ctx->last_req = NULL;
    wpabuf_free(ctx->last_resp);
    ctx->last_resp = NULL;
    if (ctx->methods_acquired) {
        esp_supplicant_eap_methods_release();
        ctx->methods_acquired = false;
    }
    os_mutex_delete(ctx->cred_lock);
    ctx->cred_lock = NULL;
    os_free(ctx);

    eth_eap_unlock();
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ESP_OK;
}

esp_err_t esp_eth_eap_start(esp_eth_handle_t eth_handle)
{
    /* START and STOP jointly own desired_running, credential mutability and
     * queued start work. Take the same dispatcher-first boundary as STOP and
     * deinit so a terminal STOP cannot complete between publishing START
     * intent and freezing credentials. This also preserves dispatcher ->
     * api_refs lock ordering during concurrent deinit. */
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }

    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }
    if (!esp_eth_security_is_link_up(ctx->security_ctx)) {
        eth_eap_release_ctx(ctx);
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }

    bool was_running = atomic_exchange(&ctx->desired_running, true);
#if CONFIG_ETH_MACSEC_TEST_ENABLE
    if (atomic_load(&s_test_pause_start_commit)) {
        atomic_store(&s_test_start_commit_entered, true);
        while (atomic_load(&s_test_pause_start_commit)) {
            os_sleep(0, 1000);
        }
    }
#endif
    os_mutex_lock(ctx->cred_lock);
    bool was_frozen = ctx->credentials_frozen;
    ctx->credentials_frozen = true;
    os_mutex_unlock(ctx->cred_lock);

    esp_err_t ret = eloop_register_timeout(0, 0, eth_eap_start_cb, ctx, NULL) == 0 ? ESP_OK : ESP_FAIL;
    if (ret != ESP_OK) {
        if (!was_running) {
            atomic_store(&ctx->desired_running, false);
        }
        if (!was_frozen) {
            os_mutex_lock(ctx->cred_lock);
            if (ctx->eap_sm == NULL && !ctx->auth_in_progress) {
                ctx->credentials_frozen = false;
            }
            os_mutex_unlock(ctx->cred_lock);
        }
    }
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ret;
}

esp_err_t esp_eth_eap_stop(esp_eth_handle_t eth_handle)
{
    /* Serialize the complete STOP boundary with the eloop dispatcher before
     * acquiring an EAP lifetime reference. An already-running Success handler
     * therefore finishes before STOP closes the port, and no Success can run
     * after STOP returns. This preserves deinit's dispatcher -> api_refs order. */
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }

    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }

    atomic_store(&ctx->desired_running, false);
    (void)esp_eth_security_set_port_auth(ctx->security_ctx,
                                         ESP_ETH_PORT_AUTH_UNAUTHORIZED);
    eth_eap_stop_cb(ctx, NULL);

    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ESP_OK;
}

esp_err_t esp_eth_eap_get_status(esp_eth_handle_t eth_handle, esp_eth_port_auth_state_t *state)
{
    if (!eth_handle || !state) {
        return ESP_ERR_INVALID_ARG;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = esp_eth_security_get_port_auth(ctx->security_ctx, state);
    eth_eap_release_ctx(ctx);
    return ret;
}

esp_err_t esp_eth_eap_set_reauth_period(esp_eth_handle_t eth_handle, uint32_t seconds)
{
    /* Acquire the dispatcher BEFORE taking an EAP lifetime reference. This
     * matches deinit's lock order and avoids deadlock with terminal teardown. */
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }

    eloop_cancel_timeout(eth_eap_reauth_timeout_cb, ctx, NULL);
    atomic_store(&ctx->reauth_period_sec, seconds);
    esp_err_t ret = ESP_OK;
    esp_eth_port_auth_state_t state = ESP_ETH_PORT_AUTH_UNAUTHORIZED;
    if (seconds > 0 && atomic_load(&ctx->desired_running) && !ctx->auth_in_progress &&
            esp_eth_security_get_port_auth(ctx->security_ctx, &state) == ESP_OK &&
            state == ESP_ETH_PORT_AUTH_AUTHORIZED) {
        if (eloop_register_timeout(seconds, 0, eth_eap_reauth_timeout_cb, ctx, NULL) < 0) {
            eth_eap_fail_closed(ctx, "cannot reschedule reauthentication");
            ret = ESP_ERR_NO_MEM;
        }
    }

    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ret;
}

static void clear_cred(uint8_t **cred, int *len)
{
    if (*cred) {
        forced_memzero(*cred, *len);
        os_free(*cred);
        *cred = NULL;
    }
    *len = 0;
}

static esp_err_t normalize_cred_len(const uint8_t *src, int *len)
{
    if (!len) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!src) {
        *len = 0;
        return ESP_OK;
    }
    if (*len < -1) {
        return ESP_ERR_INVALID_ARG;
    }
    if (*len == -1) {
        size_t string_len = os_strlen((const char *)src);
        if (string_len > INT_MAX) {
            return ESP_ERR_INVALID_SIZE;
        }
        *len = (int)string_len;
    }
    return ESP_OK;
}

static bool text_cred_has_embedded_nul(const uint8_t *src, int len)
{
    if (!src || len <= 0) {
        return false;
    }
    for (int i = 0; i < len; i++) {
        if (src[i] == '\0') {
            return true;
        }
    }
    return false;
}

static esp_err_t copy_cred(const uint8_t *src, int src_len, uint8_t **out)
{
    *out = NULL;
    if (!src || src_len <= 0) {
        return ESP_OK;
    }

    uint8_t *copy = os_malloc((size_t)src_len + 1U);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    os_memcpy(copy, src, (size_t)src_len);
    copy[src_len] = 0;
    *out = copy;
    return ESP_OK;
}

static esp_err_t set_cred(uint8_t **dest, int *len, const uint8_t *src, int src_len)
{
    uint8_t *copy = NULL;
    esp_err_t ret = copy_cred(src, src_len, &copy);
    if (ret != ESP_OK) {
        return ret;
    }

    clear_cred(dest, len);
    *dest = copy;
    *len = copy ? src_len : 0;
    return ESP_OK;
}

static esp_err_t eth_eap_credentials_mutable(eth_eap_ctx_t *ctx)
{
    return !ctx->credentials_frozen ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t esp_eth_eap_set_identity(esp_eth_handle_t eth_handle, const uint8_t *identity, int len)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = normalize_cred_len(identity, &len);
    if (ret == ESP_OK) {
        ret = set_cred(&ctx->creds.identity, &ctx->creds.identity_len, identity, len);
    }
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ret;
}

esp_err_t esp_eth_eap_set_username(esp_eth_handle_t eth_handle, const uint8_t *username, int len)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = normalize_cred_len(username, &len);
    if (ret == ESP_OK) {
        ret = set_cred(&ctx->creds.username, &ctx->creds.username_len, username, len);
    }
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ret;
}

esp_err_t esp_eth_eap_set_password(esp_eth_handle_t eth_handle, const uint8_t *password, int len)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = normalize_cred_len(password, &len);
    if (ret == ESP_OK) {
        ret = set_cred(&ctx->creds.password, &ctx->creds.password_len, password, len);
    }
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ret;
}

esp_err_t esp_eth_eap_set_ca_cert(esp_eth_handle_t eth_handle, const uint8_t *ca_cert, int len)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = normalize_cred_len(ca_cert, &len);
    if (ret == ESP_OK && ca_cert &&
            (len <= 0 || text_cred_has_embedded_nul(ca_cert, len))) {
        ret = ESP_ERR_INVALID_ARG;
    }
    if (ret == ESP_OK) {
        ret = set_cred(&ctx->creds.ca_cert, &ctx->creds.ca_cert_len, ca_cert, len);
    }
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ret;
}

esp_err_t esp_eth_eap_set_server_domain(esp_eth_handle_t eth_handle,
                                        const char *domain, int len)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = normalize_cred_len((const uint8_t *)domain, &len);
    if (ret == ESP_OK && domain &&
            (len <= 0 ||
             text_cred_has_embedded_nul((const uint8_t *)domain, len))) {
        ret = ESP_ERR_INVALID_ARG;
    }
    if (ret == ESP_OK) {
        ret = set_cred(&ctx->creds.server_domain,
                       &ctx->creds.server_domain_len,
                       (const uint8_t *)domain, len);
    }
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ret;
}

esp_err_t esp_eth_eap_set_client_cert(esp_eth_handle_t eth_handle,
                                      const uint8_t *client_cert, int cert_len,
                                      const uint8_t *private_key, int key_len,
                                      const uint8_t *key_password, int password_len)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    if ((client_cert == NULL) != (private_key == NULL)) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = normalize_cred_len(client_cert, &cert_len);
    if (ret == ESP_OK) {
        ret = normalize_cred_len(private_key, &key_len);
    }
    if (ret == ESP_OK) {
        ret = normalize_cred_len(key_password, &password_len);
    }
    if (ret != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ret;
    }
    if ((key_password && !private_key) ||
            text_cred_has_embedded_nul(key_password, password_len)) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_ARG;
    }
    if (client_cert &&
            (cert_len <= 0 || key_len <= 0 ||
             text_cred_has_embedded_nul(client_cert, cert_len) ||
             text_cred_has_embedded_nul(private_key, key_len))) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t *new_cert = NULL, *new_key = NULL, *new_password = NULL;
    ret = copy_cred(client_cert, cert_len, &new_cert);
    if (ret != ESP_OK) {
        goto out;
    }
    ret = copy_cred(private_key, key_len, &new_key);
    if (ret != ESP_OK) {
        goto out;
    }
    ret = copy_cred(key_password, password_len, &new_password);
    if (ret != ESP_OK) {
        goto out;
    }

    clear_cred(&ctx->creds.client_cert, &ctx->creds.client_cert_len);
    clear_cred(&ctx->creds.private_key, &ctx->creds.private_key_len);
    clear_cred(&ctx->creds.private_key_password, &ctx->creds.private_key_password_len);
    ctx->creds.client_cert = new_cert;
    ctx->creds.client_cert_len = new_cert ? cert_len : 0;
    ctx->creds.private_key = new_key;
    ctx->creds.private_key_len = new_key ? key_len : 0;
    ctx->creds.private_key_password = new_password;
    ctx->creds.private_key_password_len = new_password ? password_len : 0;
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ESP_OK;

out:
    if (new_cert) {
        forced_memzero(new_cert, cert_len);
        os_free(new_cert);
    }
    if (new_key) {
        forced_memzero(new_key, key_len);
        os_free(new_key);
    }
    if (new_password) {
        forced_memzero(new_password, password_len);
        os_free(new_password);
    }
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ret;
}

esp_err_t esp_eth_eap_set_ttls_phase2(esp_eth_handle_t eth_handle, esp_eth_eap_ttls_phase2_t phase2)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    if (phase2 < ESP_ETH_EAP_TTLS_PHASE2_MSCHAPV2 ||
            phase2 > ESP_ETH_EAP_TTLS_PHASE2_CHAP) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_ARG;
    }
    ctx->creds.ttls_phase2 = phase2;
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ESP_OK;
}

esp_err_t esp_eth_eap_clear_credentials(esp_eth_handle_t eth_handle)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }
    os_mutex_lock(ctx->cred_lock);
    if (eth_eap_credentials_mutable(ctx) != ESP_OK) {
        os_mutex_unlock(ctx->cred_lock);
        eth_eap_release_ctx(ctx);
        return ESP_ERR_INVALID_STATE;
    }

    clear_cred(&ctx->creds.identity, &ctx->creds.identity_len);
    clear_cred(&ctx->creds.username, &ctx->creds.username_len);
    clear_cred(&ctx->creds.password, &ctx->creds.password_len);
    clear_cred(&ctx->creds.ca_cert, &ctx->creds.ca_cert_len);
    clear_cred(&ctx->creds.server_domain, &ctx->creds.server_domain_len);
    clear_cred(&ctx->creds.client_cert, &ctx->creds.client_cert_len);
    clear_cred(&ctx->creds.private_key, &ctx->creds.private_key_len);
    clear_cred(&ctx->creds.private_key_password, &ctx->creds.private_key_password_len);
    os_mutex_unlock(ctx->cred_lock);
    eth_eap_release_ctx(ctx);
    return ESP_OK;
}

#if CONFIG_ETH_MACSEC_TEST_ENABLE
void esp_eth_eap_test_fail_next_method_init(void)
{
    atomic_store(&s_test_fail_next_method_init, true);
}

bool esp_eth_eap_test_method_context_consistent(esp_eth_handle_t eth_handle)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return false;
    }
    bool consistent = !ctx->eap_sm || !ctx->eap_sm->m ||
                      ctx->eap_sm->eap_method_priv != NULL;
    eth_eap_release_ctx(ctx);
    return consistent;
}

bool esp_eth_eap_test_reauth_timer_registered(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return false;
    }
    bool registered = eloop_is_timeout_registered(eth_eap_reauth_timeout_cb,
                                                  ctx, NULL) > 0;
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return registered;
}

esp_err_t esp_eth_eap_test_rx_frame(esp_eth_handle_t eth_handle,
                                    const uint8_t *frame, size_t len)
{
    if (!frame || len > UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    esp_err_t ret = eth_eap_rx_handler(eth_handle, frame, (uint32_t)len);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ret;
}

esp_err_t esp_eth_eap_test_process_packet(esp_eth_handle_t eth_handle,
                                          const uint8_t *packet, size_t len)
{
    if (!packet || len < sizeof(struct eap_hdr)) {
        return ESP_ERR_INVALID_ARG;
    }
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&ctx->desired_running, true);
    ctx->auth_in_progress = true;
    eth_eap_process_request(ctx, packet, len);
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ESP_OK;
}

esp_err_t esp_eth_eap_test_start_now(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&ctx->desired_running, true);
    eth_eap_start_cb(ctx, NULL);
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ESP_OK;
}

esp_err_t esp_eth_eap_test_fire_auth_timeout(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&ctx->desired_running, true);
    ctx->auth_in_progress = true;
    ctx->retry_count = 0;
    eth_eap_auth_timeout_cb(ctx, NULL);
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ESP_OK;
}

esp_err_t esp_eth_eap_test_fire_reauth_timeout(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&ctx->desired_running, true);
    eth_eap_reauth_timeout_cb(ctx, NULL);
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ESP_OK;
}

void esp_eth_eap_test_pause_start_commit(bool pause)
{
    if (pause) {
        atomic_store(&s_test_start_commit_entered, false);
    }
    atomic_store(&s_test_pause_start_commit, pause);
}

bool esp_eth_eap_test_start_commit_entered(void)
{
    return atomic_load(&s_test_start_commit_entered);
}

void esp_eth_eap_test_pause_success_commit(bool pause)
{
    if (pause) {
        atomic_store(&s_test_success_commit_entered, false);
    }
    atomic_store(&s_test_pause_success_commit, pause);
}

bool esp_eth_eap_test_success_commit_entered(void)
{
    return atomic_load(&s_test_success_commit_entered);
}

bool esp_eth_eap_test_desired_running(esp_eth_handle_t eth_handle)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return false;
    }
    bool desired = atomic_load(&ctx->desired_running);
    eth_eap_release_ctx(ctx);
    return desired;
}

bool esp_eth_eap_test_start_timer_registered(esp_eth_handle_t eth_handle)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return false;
    }
    bool registered = eloop_is_timeout_registered(eth_eap_start_cb, ctx, NULL) != 0;
    eth_eap_release_ctx(ctx);
    return registered;
}

void esp_eth_eap_test_reset_password_zeroization(void)
{
    atomic_store(&s_test_password_copy_zeroized, false);
    atomic_store(&s_test_password_copy_zeroized_len, 0);
}

bool esp_eth_eap_test_password_copy_zeroized(size_t *len)
{
    if (len) {
        *len = atomic_load(&s_test_password_copy_zeroized_len);
    }
    return atomic_load(&s_test_password_copy_zeroized);
}

esp_err_t esp_eth_eap_test_build_nak(esp_eth_handle_t eth_handle,
                                     uint8_t requested_type, uint8_t id,
                                     uint8_t *out, size_t out_size,
                                     size_t *out_len)
{
    if (!out || !out_len) {
        return ESP_ERR_INVALID_ARG;
    }

    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = ESP_OK;
    if (!ctx->eap_sm && eth_eap_sm_init(ctx) != 0) {
        ret = ESP_FAIL;
        goto out;
    }

    struct wpabuf *nak = eth_eap_build_nak(ctx, ctx->eap_sm,
                                           requested_type, id);
    if (!nak) {
        ret = ESP_ERR_NO_MEM;
        goto out;
    }
    if (wpabuf_len(nak) > out_size) {
        ret = ESP_ERR_INVALID_SIZE;
    } else {
        *out_len = wpabuf_len(nak);
        os_memcpy(out, wpabuf_head(nak), *out_len);
    }
    wpabuf_free(nak);

out:
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ret;
}

esp_err_t esp_eth_eap_test_init_sm(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = false;
    if (!eloop_dispatch_is_current()) {
        eloop_dispatch_acquire();
        dispatch_acquired = true;
    }
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        if (dispatch_acquired) {
            eloop_dispatch_release();
        }
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = eth_eap_sm_init(ctx) == 0 ? ESP_OK : ESP_FAIL;
    eth_eap_release_ctx(ctx);
    if (dispatch_acquired) {
        eloop_dispatch_release();
    }
    return ret;
}

static void eth_eap_test_success_cb(void *eloop_ctx, void *timeout_ctx)
{
    eth_eap_ctx_t *ctx = eloop_ctx;
    uint8_t id = (uint8_t)(uintptr_t)timeout_ctx;
    struct eap_hdr success = {
        .code = EAP_CODE_SUCCESS,
        .identifier = id,
        .length = host_to_be16(sizeof(struct eap_hdr)),
    };
    eth_eap_process_request(ctx, (const uint8_t *)&success, sizeof(success));
}

esp_err_t esp_eth_eap_test_schedule_success(esp_eth_handle_t eth_handle,
                                            uint8_t id)
{
    eth_eap_ctx_t *ctx = eth_eap_acquire_ctx(eth_handle);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }

    if (!ctx->eap_sm && eth_eap_sm_init(ctx) != 0) {
        eth_eap_release_ctx(ctx);
        return ESP_FAIL;
    }
    atomic_store(&ctx->desired_running, true);
    if (esp_eth_security_set_port_auth(ctx->security_ctx,
                                       ESP_ETH_PORT_AUTH_AUTHENTICATING) != ESP_OK) {
        eth_eap_release_ctx(ctx);
        return ESP_FAIL;
    }
    ctx->auth_in_progress = true;
    ctx->method_success_pending = true;
    ctx->method_success_identifier = id;
    ctx->eap_sm->current_identifier = id;

    int ret = eloop_register_timeout(0, 0, eth_eap_test_success_cb,
                                     ctx, (void *)(uintptr_t)id);
    eth_eap_release_ctx(ctx);
    return ret == 0 ? ESP_OK : ESP_FAIL;
}
#endif /* CONFIG_ETH_MACSEC_TEST_ENABLE */

#endif /* CONFIG_ETH_802_1X_ENABLE */
