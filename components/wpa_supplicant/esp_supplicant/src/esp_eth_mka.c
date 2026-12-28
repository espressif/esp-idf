/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include <stdatomic.h>

#if CONFIG_ETH_MACSEC_MKA_ENABLE

#include "utils/includes.h"
#include "utils/common.h"
#include "utils/eloop.h"
#include "esp_private/esp_supplicant_eloop.h"
#include "utils/wpa_debug.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_eth_driver.h"
#include "esp_private/esp_eth_mka.h"
#include "esp_private/esp_eth_macsec_internal.h"
#include "esp_eth_security.h"
#include "esp_private/esp_eth_security_internal.h"

/* WiFi OSI functions for eloop compatibility */

/* Include PAE headers */
#include "common/eapol_common.h"
#include "pae/ieee802_1x_kay.h"
#include "pae/ieee802_1x_key.h"
#include "pae/ieee802_1x_kay_i.h"

/* Include L2 packet header for frame TX/RX */
#include "l2_packet_esp_i.h"

/* Security handler for PHY link events */
#include "esp_eth_security_i.h"
#define DEFAULT_KEY_LEN     16
#define DEFAULT_CKN_LEN     16

/* MKA context for a single Ethernet interface */
typedef struct esp_eth_mka_ctx {
    esp_eth_handle_t eth_handle;
    esp_eth_security_ctx_t *security_ctx;  /* Security layer context */
    esp_eth_mka_config_t config;
    esp_eth_macsec_ctx_t *macsec_ctx;  /* MACsec context */
    struct ieee802_1x_kay *kay;
    uint8_t own_addr[6];
    bool initialized;
    bool active;
    /* Stored PSK for auto-start on PHY link up */
    uint8_t psk_cak[32];
    size_t psk_cak_len;
    uint8_t psk_ckn[32];
    size_t psk_ckn_len;
    /* Pending SA parameters from SC callbacks (for consolidated API use) */
    uint8_t pending_rx_sci[8];
    uint8_t pending_tx_sci[8];
    uint8_t pending_rx_conf_offset;
    uint8_t pending_tx_conf_offset;
    bool macsec_encrypt;  /* Encryption enabled (false = Integrity Only) */
    bool protect_frames;
    esp_eth_macsec_validate_t validate_frames;
    bool rx_sc_created;
    bool tx_sc_created;
    /* A second remote SCI requires more RX slots than the software SecY
     * provides; lock this MKA generation closed until a full restart. */
    bool topology_failed;
    /* Persistent across MKA stop/restart when backend SA retirement fails. */
    bool backend_faulted;
    bool rx_sa_created[4];
    bool tx_sa_created[4];
    bool rx_sa_enabled[4];
    bool tx_sa_enabled[4];
#if CONFIG_ETH_MACSEC_TEST_ENABLE
    uint32_t test_generation;
#endif
    struct esp_eth_mka_ctx *next;
} esp_eth_mka_ctx_t;

static esp_eth_mka_ctx_t *s_mka_ctx_list;
static _Atomic(void *) s_mka_lock = NULL;
static atomic_flag s_mka_lock_init = ATOMIC_FLAG_INIT;

static esp_err_t mka_ensure_lock(void)
{
    if (atomic_load(&s_mka_lock)) {
        return ESP_OK;
    }

    while (atomic_flag_test_and_set_explicit(&s_mka_lock_init, memory_order_acquire)) {
        os_sleep(0, 1000);
    }
    if (!atomic_load(&s_mka_lock)) {
        void *lock = os_mutex_create();
        if (!lock) {
            atomic_flag_clear_explicit(&s_mka_lock_init, memory_order_release);
            return ESP_ERR_NO_MEM;
        }
        atomic_store(&s_mka_lock, lock);
    }
    atomic_flag_clear_explicit(&s_mka_lock_init, memory_order_release);
    return ESP_OK;
}

static void mka_lock(void)
{
    os_mutex_lock(atomic_load(&s_mka_lock));
}

static void mka_unlock(void)
{
    os_mutex_unlock(atomic_load(&s_mka_lock));
}

static bool mka_dispatch_enter(void)
{
    if (eloop_dispatch_is_current()) {
        return false;
    }
    eloop_dispatch_acquire();
    return true;
}

static void mka_dispatch_leave(bool acquired)
{
    if (acquired) {
        eloop_dispatch_release();
    }
}

static esp_eth_mka_ctx_t *mka_find_locked(esp_eth_handle_t eth_handle)
{
    for (esp_eth_mka_ctx_t *ctx = s_mka_ctx_list; ctx; ctx = ctx->next) {
        if (ctx->eth_handle == eth_handle) {
            return ctx;
        }
    }
    return NULL;
}

esp_eth_handle_t esp_mka_get_eth_handle_from_ctx(void *mka_ctx)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)mka_ctx;
    return (ctx && ctx->initialized) ? ctx->eth_handle : NULL;
}

esp_eth_security_ctx_t *esp_mka_get_security_ctx_from_ctx(void *mka_ctx)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)mka_ctx;
    return (ctx && ctx->initialized) ? ctx->security_ctx : NULL;
}

bool esp_eth_mka_is_initialized(esp_eth_handle_t eth_handle)
{
    if (!atomic_load(&s_mka_lock) || !eth_handle) {
        return false;
    }
    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    bool initialized = ctx && ctx->initialized;
    mka_unlock();
    return initialized;
}

bool esp_eth_mka_has_psk(esp_eth_handle_t eth_handle)
{
    if (!atomic_load(&s_mka_lock) || !eth_handle) {
        return false;
    }
    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    bool has_psk = ctx && ctx->initialized &&
                   ctx->psk_cak_len != 0 && ctx->psk_ckn_len != 0;
    mka_unlock();
    return has_psk;
}

static uint8_t mka_bool_mask(const bool values[4])
{
    uint8_t mask = 0;
    for (uint8_t i = 0; i < 4; i++) {
        if (values[i]) {
            mask |= (uint8_t)(1U << i);
        }
    }
    return mask;
}

static int mka_confidentiality_to_macsec(enum confidentiality_offset offset,
                                         esp_eth_macsec_conf_offset_t *macsec_offset)
{
    if (!macsec_offset) {
        return -1;
    }

    switch (offset) {
    case CONFIDENTIALITY_NONE:
        *macsec_offset = ESP_ETH_MACSEC_CONF_OFFSET_NONE;
        return 0;
    case CONFIDENTIALITY_OFFSET_0:
        *macsec_offset = ESP_ETH_MACSEC_CONF_OFFSET_0;
        return 0;
    case CONFIDENTIALITY_OFFSET_30:
        *macsec_offset = ESP_ETH_MACSEC_CONF_OFFSET_30;
        return 0;
    case CONFIDENTIALITY_OFFSET_50:
        *macsec_offset = ESP_ETH_MACSEC_CONF_OFFSET_50;
        return 0;
    default:
        return -1;
    }
}

esp_err_t esp_eth_mka_get_runtime_status(esp_eth_handle_t eth_handle,
                                         esp_eth_mka_runtime_status_t *status)
{
    if (!atomic_load(&s_mka_lock) || !eth_handle || !status) {
        return ESP_ERR_INVALID_ARG;
    }

    /* KaY participant/peer/SA lists are owned by the shared eloop dispatcher,
     * not by the registry mutex. Match session teardown's lock order
     * (dispatch gate -> MKA registry) so a console diagnostic cannot race
     * timer-driven list mutation or participant destruction. */
    bool dispatch_acquired = mka_dispatch_enter();
    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    os_memset(status, 0, sizeof(*status));
    status->initialized = ctx->initialized;
    status->active = ctx->active;
    status->protect_frames = ctx->protect_frames;
    status->encrypt = ctx->macsec_encrypt;
    status->rx_sc_created = ctx->rx_sc_created;
    status->tx_sc_created = ctx->tx_sc_created;
    status->rx_sa_created_mask = mka_bool_mask(ctx->rx_sa_created);
    status->tx_sa_created_mask = mka_bool_mask(ctx->tx_sa_created);
    status->rx_sa_enabled_mask = mka_bool_mask(ctx->rx_sa_enabled);
    status->tx_sa_enabled_mask = mka_bool_mask(ctx->tx_sa_enabled);

    if (ctx->kay) {
        status->kay_active = ctx->kay->active;
        status->authenticated = ctx->kay->authenticated;
        status->secured = ctx->kay->secured;
        status->failed = ctx->kay->failed;
        status->is_key_server = ctx->kay->is_key_server;
        status->actor_priority = ctx->kay->actor_priority;
        status->key_server_priority = ctx->kay->key_server_priority;
        status->received_keys = ctx->kay->rcvd_keys;

        struct ieee802_1x_mka_participant *participant;
        dl_list_for_each(participant, &ctx->kay->participant_list,
                         struct ieee802_1x_mka_participant, list) {
            if (!participant->principal) {
                continue;
            }
            status->principal = true;
            status->elected = participant->is_elected;
            status->live_peers = dl_list_len(&participant->live_peers);
            status->potential_peers = dl_list_len(&participant->potential_peers);
            break;
        }
    }

    mka_unlock();
    mka_dispatch_leave(dispatch_acquired);
    return ESP_OK;
}

static bool mka_any_sa_enabled(const bool enabled[4])
{
    return enabled[0] || enabled[1] || enabled[2] || enabled[3];
}

static bool mka_any_sa_created(const bool created[4])
{
    return created[0] || created[1] || created[2] || created[3];
}

static void esp_mka_update_security_policy(esp_eth_mka_ctx_t *ctx)
{
    if (!ctx || !ctx->security_ctx) {
        return;
    }
    (void)esp_eth_security_set_secy_policy(ctx->security_ctx, ctx->protect_frames,
                                           ctx->validate_frames, ctx->macsec_encrypt);
    bool operational = !ctx->topology_failed && !ctx->backend_faulted &&
                       !(ctx->kay && ctx->kay->backend_faulted) &&
                       ctx->protect_frames && ctx->tx_sc_created && ctx->rx_sc_created &&
                       mka_any_sa_enabled(ctx->tx_sa_enabled) &&
                       mka_any_sa_enabled(ctx->rx_sa_enabled);
    (void)esp_eth_security_set_secy_operational(ctx->security_ctx, operational);
}

static void esp_mka_backend_fault(esp_eth_mka_ctx_t *ctx, const char *reason)
{
    if (!ctx) {
        return;
    }
    wpa_printf(MSG_ERROR, "MKA: permanent SecY fault: %s", reason);
    ESP_LOGE("eth_mka", "SecY generation failure: %s", reason);
    ctx->backend_faulted = true;
    if (ctx->security_ctx) {
        (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
        (void)esp_eth_security_fail_session(ctx->security_ctx, ESP_FAIL);
    }
}

static int esp_macsec_init(void *priv, struct macsec_init_params *params)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    wpa_printf(MSG_DEBUG, "MKA: macsec_init");

    if (!ctx || !ctx->eth_handle || !params) {
        return -1;
    }
    /* ES and SCB are not implemented. Explicit SCI is supported and is
     * preconfigured for integrated MKA by the security session. */
    if (params->use_es || params->use_scb) {
        wpa_printf(MSG_ERROR, "MKA: unsupported MACsec init parameters (ES/SCB)");
        return -1;
    }
    if (!params->always_include_sci) {
        wpa_printf(MSG_ERROR, "MKA: integrated SecY requires explicit SCI");
        return -1;
    }
    return 0;
}

static int esp_macsec_deinit(void *priv)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    wpa_printf(MSG_DEBUG, "MKA: macsec_deinit");
    if (!ctx || !ctx->security_ctx) {
        return -1;
    }
    if (esp_eth_security_set_controlled_port(ctx->security_ctx, false) != ESP_OK ||
            esp_eth_security_set_secy_operational(ctx->security_ctx, false) != ESP_OK) {
        return -1;
    }
    return 0;
}

static int esp_macsec_get_capability(void *priv, enum macsec_cap *cap)
{
    wpa_printf(MSG_DEBUG, "MKA: macsec_get_capability");

    if (!cap) {
        return -1;
    }
    /* The software SecY implements integrity/confidentiality with offsets
     * 0/30/50. Integrated MKA still accepts only GCM-AES-128. */
    *cap = MACSEC_CAP_INTEG_AND_CONF_0_30_50;
    return 0;
}

static int esp_enable_protect_frames(void *priv, bool enabled)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx) {
        return -1;
    }
    wpa_printf(MSG_DEBUG, "MKA: enable_protect_frames: %d", enabled);
    ctx->protect_frames = enabled;
    esp_mka_update_security_policy(ctx);
    return 0;
}

static int esp_enable_encrypt(void *priv, bool enabled)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx) {
        return -1;
    }
    wpa_printf(MSG_INFO, "MKA: enable_encrypt: %d (Integrity Only = %d)", enabled, !enabled);

    /* Confidentiality is captured into each TX SA at create time. Changing it
     * underneath an already-created SA would advertise policy the datapath is
     * not actually using, so reject such a transition explicitly. */
    if (ctx->macsec_encrypt != enabled && mka_any_sa_created(ctx->tx_sa_created)) {
        wpa_printf(MSG_ERROR, "MKA: cannot change encryption policy with TX SAs present");
        return -1;
    }
    ctx->macsec_encrypt = enabled;
    esp_mka_update_security_policy(ctx);
    return 0;
}

static int esp_set_replay_protect(void *priv, bool enabled, u32 window)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx) {
        return -1;
    }

    esp_err_t err = esp_eth_macsec_set_replay_protect(ctx->macsec_ctx, enabled, window);
    if (err != ESP_OK) {
        wpa_printf(MSG_ERROR, "MKA: replay protection config failed: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

static int esp_set_current_cipher_suite(void *priv, u64 cs)
{
    (void)priv;
    wpa_printf(MSG_DEBUG, "MKA: set_current_cipher_suite: 0x%llx", (unsigned long long)cs);
    if (cs != CS_ID_GCM_AES_128) {
        wpa_printf(MSG_ERROR, "MKA: only GCM-AES-128 is supported by the integrated SecY");
        return -1;
    }
    return 0;
}

static int esp_enable_controlled_port(void *priv, bool enabled)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->security_ctx) {
        return -1;
    }
    wpa_printf(MSG_DEBUG, "MKA: enable_controlled_port: %d", enabled);
    if (enabled && (ctx->topology_failed || ctx->backend_faulted ||
                    (ctx->kay && ctx->kay->backend_faulted) ||
                    !mka_any_sa_enabled(ctx->rx_sa_enabled) ||
                    !mka_any_sa_enabled(ctx->tx_sa_enabled))) {
        /* Integrated Ethernet MKA is intentionally secure-only. Keep that
         * ESP policy in the SecY adapter instead of changing hostap KaY
         * semantics for an authenticated-but-unprotected peer. */
        (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
        return -1;
    }
    return esp_eth_security_set_controlled_port(ctx->security_ctx, enabled) == ESP_OK ? 0 : -1;
}

static int esp_get_receive_lowest_pn(void *priv, struct receive_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa) {
        return -1;
    }
    return esp_eth_macsec_get_rx_sa_lowest_pn(ctx->macsec_ctx, sa->an, &sa->lowest_pn) == ESP_OK ? 0 : -1;
}

static int esp_get_transmit_next_pn(void *priv, struct transmit_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa) {
        return -1;
    }
    return esp_eth_macsec_get_tx_sa_next_pn(ctx->macsec_ctx, sa->an, &sa->next_pn) == ESP_OK ? 0 : -1;
}

static int esp_set_transmit_next_pn(void *priv, struct transmit_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa || sa->next_pn == 0) {
        return -1;
    }
    return esp_eth_macsec_set_tx_sa_next_pn(ctx->macsec_ctx, sa->an, sa->next_pn) == ESP_OK ? 0 : -1;
}

static int esp_set_receive_lowest_pn(void *priv, struct receive_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa || sa->lowest_pn == 0) {
        return -1;
    }
    return esp_eth_macsec_set_rx_sa_lowest_pn(ctx->macsec_ctx, sa->an, sa->lowest_pn) == ESP_OK ? 0 : -1;
}

static int esp_set_offload(void *priv, u8 offload)
{
    (void)priv;
    wpa_printf(MSG_DEBUG, "MKA: set_offload: %d", offload);
    return offload == 0 ? 0 : -1;
}

static int esp_create_receive_sc(void *priv, struct receive_sc *sc,
                                 enum validate_frames vf,
                                 enum confidentiality_offset co)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sc ||
            (vf != Strict && vf != Checked) ||
            (co != CONFIDENTIALITY_NONE &&
             co != CONFIDENTIALITY_OFFSET_0 &&
             co != CONFIDENTIALITY_OFFSET_30 &&
             co != CONFIDENTIALITY_OFFSET_50)) {
        return -1;
    }

    wpa_printf(MSG_INFO, "MKA: create_receive_sc: SCI=%02x:%02x:%02x:%02x:%02x:%02x:%04x",
               sc->sci.addr[0], sc->sci.addr[1], sc->sci.addr[2],
               sc->sci.addr[3], sc->sci.addr[4], sc->sci.addr[5],
               be_to_host16(sc->sci.port));

    uint8_t sci[8];
    os_memcpy(sci, sc->sci.addr, 6);
    os_memcpy(sci + 6, &sc->sci.port, 2);
    if (ctx->rx_sc_created && os_memcmp(ctx->pending_rx_sci, sci, sizeof(sci)) != 0) {
        wpa_printf(MSG_ERROR, "MKA: second remote SCI unsupported; closing this MKA generation");
        ctx->topology_failed = true;
        (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
        (void)esp_eth_security_fail_session(ctx->security_ctx, ESP_ERR_NOT_SUPPORTED);
        return -1;
    }
    if (ctx->topology_failed) {
        return -1;
    }
    os_memcpy(ctx->pending_rx_sci, sci, sizeof(sci));
    ctx->rx_sc_created = true;
    switch (vf) {
    case Strict:
        ctx->validate_frames = ESP_ETH_MACSEC_VALIDATE_STRICT;
        break;
    case Checked:
        ctx->validate_frames = ESP_ETH_MACSEC_VALIDATE_CHECKED;
        break;
    case Disabled:
    default:
        /* Disabled validation would require accepting unauthenticated
         * protected frames, which this software SecY deliberately does not do. */
        return -1;
    }

    /* Store the translated SecY representation for diagnostics/policy. */
    esp_eth_macsec_conf_offset_t rx_conf_offset;
    if (mka_confidentiality_to_macsec(co, &rx_conf_offset) < 0) {
        return -1;
    }
    ctx->pending_rx_conf_offset = rx_conf_offset;
    wpa_printf(MSG_INFO, "MKA: create_receive_sc: stored pending conf_offset=%u", ctx->pending_rx_conf_offset);
    esp_mka_update_security_policy(ctx);
    return 0;
}

static int esp_delete_receive_sc(void *priv, struct receive_sc *sc)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !sc || !ctx->rx_sc_created || mka_any_sa_created(ctx->rx_sa_created)) {
        return -1;
    }
    uint8_t sci[8];
    os_memcpy(sci, sc->sci.addr, 6);
    os_memcpy(sci + 6, &sc->sci.port, 2);
    if (os_memcmp(ctx->pending_rx_sci, sci, sizeof(sci)) != 0) {
        return -1;
    }
    ctx->rx_sc_created = false;
    os_memset(ctx->pending_rx_sci, 0, sizeof(ctx->pending_rx_sci));
    esp_mka_update_security_policy(ctx);
    (void)sc;
    return 0;
}

static int esp_create_receive_sa(void *priv, struct receive_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !ctx->rx_sc_created ||
            !sa || !sa->pkey || sa->an > 3 || ctx->rx_sa_created[sa->an]) {
        return -1;
    }
    wpa_printf(MSG_INFO, "MKA: create_receive_sa: AN=%d", sa->an);

    /* The PAE enum carries the compact IEEE 802.1X/MKA wire code.
     * Convert it here to the software SecY's literal cleartext-byte offset. */
    esp_eth_macsec_conf_offset_t rx_conf_offset;
    if (mka_confidentiality_to_macsec(sa->pkey->confidentiality_offset,
                                      &rx_conf_offset) < 0) {
        wpa_printf(MSG_ERROR, "MKA: unsupported RX SAK confidentiality offset %u",
                   sa->pkey->confidentiality_offset);
        return -1;
    }
    wpa_printf(MSG_INFO, "MKA: RX SA AN=%u negotiated offset=%u (SC offset=%u)",
               sa->an, rx_conf_offset, ctx->pending_rx_conf_offset);

    esp_eth_macsec_sa_t rx_sa = {
        .sak = sa->pkey->key,
        .sak_len = sa->pkey->key_len,
        .an = sa->an,
        .conf_offset = rx_conf_offset,
        .initial_pn = sa->lowest_pn ? sa->lowest_pn : 1,
    };
    os_memcpy(rx_sa.sci, ctx->pending_rx_sci, 8);

    esp_err_t err = esp_eth_macsec_install_rx_sa(ctx->macsec_ctx, &rx_sa);
    if (err != ESP_OK) {
        wpa_printf(MSG_ERROR,
                   "MKA: Failed to install RX SA: %s (AN=%u key_len=%zu offset=%u)",
                   esp_err_to_name(err), sa->an, sa->pkey->key_len, rx_conf_offset);
        return -1;
    }
    ctx->rx_sa_created[sa->an] = true;
    return 0;
}

static int esp_delete_receive_sa(void *priv, struct receive_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    wpa_printf(MSG_INFO, "MKA: delete_receive_sa: AN=%d", sa ? sa->an : -1);

    if (!ctx || !ctx->macsec_ctx || !sa || sa->an > 3 ||
            !ctx->rx_sa_created[sa->an] || ctx->rx_sa_enabled[sa->an]) {
        return -1;
    }
    if (esp_eth_macsec_delete_rx_sa(ctx->macsec_ctx, sa->an) != ESP_OK) {
        esp_mka_backend_fault(ctx, "delete RX SA");
        return -1;
    }
    ctx->rx_sa_created[sa->an] = false;
    return 0;
}

static int esp_enable_receive_sa(void *priv, struct receive_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa || sa->an > 3 || !ctx->rx_sa_created[sa->an]) {
        return -1;
    }
    if (esp_eth_macsec_enable_rx_sa(ctx->macsec_ctx, sa->an) != ESP_OK) {
        return -1;
    }
    ctx->rx_sa_enabled[sa->an] = true;
    esp_mka_update_security_policy(ctx);
    return 0;
}

static int esp_disable_receive_sa(void *priv, struct receive_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa || sa->an > 3 ||
            !ctx->rx_sa_created[sa->an] || !ctx->rx_sa_enabled[sa->an]) {
        return -1;
    }
    if (esp_eth_macsec_disable_rx_sa(ctx->macsec_ctx, sa->an) != ESP_OK) {
        esp_mka_backend_fault(ctx, "disable RX SA");
        return -1;
    }
    ctx->rx_sa_enabled[sa->an] = false;
    esp_mka_update_security_policy(ctx);
    return 0;
}

static int esp_create_transmit_sc(void *priv, struct transmit_sc *sc,
                                  enum confidentiality_offset co)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sc ||
            (co != CONFIDENTIALITY_NONE &&
             co != CONFIDENTIALITY_OFFSET_0 &&
             co != CONFIDENTIALITY_OFFSET_30 &&
             co != CONFIDENTIALITY_OFFSET_50)) {
        return -1;
    }

    wpa_printf(MSG_INFO, "MKA: create_transmit_sc: SCI=%02x:%02x:%02x:%02x:%02x:%02x:%04x",
               sc->sci.addr[0], sc->sci.addr[1], sc->sci.addr[2],
               sc->sci.addr[3], sc->sci.addr[4], sc->sci.addr[5],
               be_to_host16(sc->sci.port));

    uint8_t sci[8];
    os_memcpy(sci, sc->sci.addr, 6);
    os_memcpy(sci + 6, &sc->sci.port, 2);
    if (ctx->tx_sc_created && os_memcmp(ctx->pending_tx_sci, sci, sizeof(sci)) != 0) {
        wpa_printf(MSG_ERROR, "MKA: additional TransmitSC topology is unsupported");
        return -1;
    }
    os_memcpy(ctx->pending_tx_sci, sci, sizeof(sci));
    ctx->tx_sc_created = true;

    /* Store the translated SecY representation for diagnostics/policy. */
    esp_eth_macsec_conf_offset_t tx_conf_offset;
    if (mka_confidentiality_to_macsec(co, &tx_conf_offset) < 0) {
        return -1;
    }
    ctx->pending_tx_conf_offset = tx_conf_offset;
    wpa_printf(MSG_INFO, "MKA: create_transmit_sc: stored pending conf_offset=%u", ctx->pending_tx_conf_offset);
    esp_mka_update_security_policy(ctx);
    return 0;
}

static int esp_delete_transmit_sc(void *priv, struct transmit_sc *sc)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !sc || !ctx->tx_sc_created || mka_any_sa_created(ctx->tx_sa_created)) {
        return -1;
    }
    uint8_t sci[8];
    os_memcpy(sci, sc->sci.addr, 6);
    os_memcpy(sci + 6, &sc->sci.port, 2);
    if (os_memcmp(ctx->pending_tx_sci, sci, sizeof(sci)) != 0) {
        return -1;
    }
    ctx->tx_sc_created = false;
    os_memset(ctx->pending_tx_sci, 0, sizeof(ctx->pending_tx_sci));
    esp_mka_update_security_policy(ctx);
    (void)sc;
    return 0;
}

static int esp_create_transmit_sa(void *priv, struct transmit_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !ctx->tx_sc_created ||
            !sa || !sa->pkey || sa->an > 3 || ctx->tx_sa_created[sa->an]) {
        wpa_printf(MSG_ERROR, "MKA: create_transmit_sa: invalid params/state");
        return -1;
    }
    wpa_printf(MSG_INFO, "MKA: create_transmit_sa: AN=%d", sa->an);

    /* Translate the compact IEEE MKA confidentiality code to the SecY
     * byte-offset representation used by the ESP MACsec datapath. */
    esp_eth_macsec_conf_offset_t conf_offset;
    if (mka_confidentiality_to_macsec(sa->pkey->confidentiality_offset,
                                      &conf_offset) < 0) {
        wpa_printf(MSG_ERROR, "MKA: unsupported TX SAK confidentiality offset %u",
                   sa->pkey->confidentiality_offset);
        return -1;
    }
    wpa_printf(MSG_INFO, "MKA: TX SA AN=%u negotiated offset=%u (SC offset=%u)",
               sa->an, conf_offset, ctx->pending_tx_conf_offset);

    /* Use consolidated install API with the pending SCI and SAK policy. */
    esp_eth_macsec_sa_t tx_sa = {
        .sak = sa->pkey->key,
        .sak_len = sa->pkey->key_len,
        .an = sa->an,
        .conf_offset = conf_offset,
        .initial_pn = sa->next_pn ? sa->next_pn : 1,
    };
    os_memcpy(tx_sa.sci, ctx->pending_tx_sci, 8);

    esp_err_t err = esp_eth_macsec_install_tx_sa(ctx->macsec_ctx, &tx_sa);
    if (err != ESP_OK) {
        wpa_printf(MSG_ERROR,
                   "MKA: Failed to install TX SA: %s (AN=%u key_len=%zu offset=%u)",
                   esp_err_to_name(err), sa->an, sa->pkey->key_len, conf_offset);
        return -1;
    }
    ctx->tx_sa_created[sa->an] = true;
    return 0;
}

static int esp_delete_transmit_sa(void *priv, struct transmit_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    wpa_printf(MSG_INFO, "MKA: delete_transmit_sa: AN=%d", sa ? sa->an : -1);

    if (!ctx || !ctx->macsec_ctx || !sa || sa->an > 3 ||
            !ctx->tx_sa_created[sa->an] || ctx->tx_sa_enabled[sa->an]) {
        return -1;
    }
    if (esp_eth_macsec_delete_tx_sa(ctx->macsec_ctx, sa->an) != ESP_OK) {
        esp_mka_backend_fault(ctx, "delete TX SA");
        return -1;
    }
    ctx->tx_sa_created[sa->an] = false;
    return 0;
}

static int esp_enable_transmit_sa(void *priv, struct transmit_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa || sa->an > 3 || !ctx->tx_sa_created[sa->an]) {
        return -1;
    }
    if (esp_eth_macsec_enable_tx_sa(ctx->macsec_ctx, sa->an) != ESP_OK) {
        return -1;
    }
    ctx->tx_sa_enabled[sa->an] = true;
    esp_mka_update_security_policy(ctx);
    return 0;
}

static int esp_disable_transmit_sa(void *priv, struct transmit_sa *sa)
{
    esp_eth_mka_ctx_t *ctx = (esp_eth_mka_ctx_t *)priv;
    if (!ctx || !ctx->macsec_ctx || !sa || sa->an > 3 ||
            !ctx->tx_sa_created[sa->an] || !ctx->tx_sa_enabled[sa->an]) {
        return -1;
    }
    if (esp_eth_macsec_disable_tx_sa(ctx->macsec_ctx, sa->an) != ESP_OK) {
        esp_mka_backend_fault(ctx, "disable TX SA");
        return -1;
    }
    ctx->tx_sa_enabled[sa->an] = false;
    esp_mka_update_security_policy(ctx);
    return 0;
}

void esp_eth_eapol_rx_handler(esp_eth_handle_t eth_handle,
                              const uint8_t *frame,
                              size_t len,
                              void *priv)
{
    if (!atomic_load(&s_mka_lock) || !eth_handle || !frame ||
            len < sizeof(struct ieee8023_hdr) + sizeof(struct ieee802_1x_hdr)) {
        return;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx || !ctx->kay || !ctx->kay->l2_mka) {
        mka_unlock();
        wpa_printf(MSG_DEBUG, "MKA: RX handler dropped for uninitialized interface");
        return;
    }

    const uint8_t *src_addr = frame + 6;
    l2_packet_notify_rx(ctx->kay->l2_mka, src_addr, frame, len);
    mka_unlock();
}

static enum macsec_policy convert_policy(esp_eth_macsec_policy_t policy)
{
    switch (policy) {
    case ESP_ETH_MACSEC_POLICY_SHOULD_SECURE:
        return SHOULD_SECURE;
    case ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT:
    default:
        return SHOULD_ENCRYPT;
    }
}

static struct ieee802_1x_kay_ctx *esp_eth_mka_alloc_kay_ctx(esp_eth_mka_ctx_t *ctx)
{
    struct ieee802_1x_kay_ctx *kay_ctx = os_zalloc(sizeof(*kay_ctx));
    if (!kay_ctx) {
        return NULL;
    }

    kay_ctx->ctx = ctx;
    kay_ctx->macsec_init = esp_macsec_init;
    kay_ctx->macsec_deinit = esp_macsec_deinit;
    kay_ctx->macsec_get_capability = esp_macsec_get_capability;
    kay_ctx->enable_protect_frames = esp_enable_protect_frames;
    kay_ctx->enable_encrypt = esp_enable_encrypt;
    kay_ctx->set_replay_protect = esp_set_replay_protect;
    kay_ctx->set_offload = esp_set_offload;
    kay_ctx->set_current_cipher_suite = esp_set_current_cipher_suite;
    kay_ctx->enable_controlled_port = esp_enable_controlled_port;
    kay_ctx->get_receive_lowest_pn = esp_get_receive_lowest_pn;
    kay_ctx->get_transmit_next_pn = esp_get_transmit_next_pn;
    kay_ctx->set_transmit_next_pn = esp_set_transmit_next_pn;
    kay_ctx->set_receive_lowest_pn = esp_set_receive_lowest_pn;
    kay_ctx->create_receive_sc = esp_create_receive_sc;
    kay_ctx->delete_receive_sc = esp_delete_receive_sc;
    kay_ctx->create_receive_sa = esp_create_receive_sa;
    kay_ctx->delete_receive_sa = esp_delete_receive_sa;
    kay_ctx->enable_receive_sa = esp_enable_receive_sa;
    kay_ctx->disable_receive_sa = esp_disable_receive_sa;
    kay_ctx->create_transmit_sc = esp_create_transmit_sc;
    kay_ctx->delete_transmit_sc = esp_delete_transmit_sc;
    kay_ctx->create_transmit_sa = esp_create_transmit_sa;
    kay_ctx->delete_transmit_sa = esp_delete_transmit_sa;
    kay_ctx->enable_transmit_sa = esp_enable_transmit_sa;
    kay_ctx->disable_transmit_sa = esp_disable_transmit_sa;

    return kay_ctx;
}

esp_err_t esp_eth_mka_init(const esp_eth_mka_config_t *config, const esp_eth_mka_psk_t *psk)
{
    if (!config || !config->eth_handle || !config->security_ctx ||
            esp_eth_security_get_eth_handle(config->security_ctx) != config->eth_handle ||
            config->policy < ESP_ETH_MACSEC_POLICY_SHOULD_SECURE ||
            config->policy > ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT ||
            config->replay_window > 63) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t lock_ret = mka_ensure_lock();
    if (lock_ret != ESP_OK) {
        return lock_ret;
    }

    mka_lock();
    if (mka_find_locked(config->eth_handle)) {
        mka_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    esp_eth_mka_ctx_t *ctx = os_zalloc(sizeof(*ctx));
    if (!ctx) {
        mka_unlock();
        return ESP_ERR_NO_MEM;
    }

    os_memcpy(&ctx->config, config, sizeof(*config));
    ctx->eth_handle = config->eth_handle;
    ctx->security_ctx = config->security_ctx;
    ctx->protect_frames = true;
    ctx->macsec_encrypt = config->policy == ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT;
    ctx->validate_frames = ESP_ETH_MACSEC_VALIDATE_STRICT;

    if (psk) {
        if ((psk->cak_len != 16 && psk->cak_len != 32) ||
                psk->ckn_len == 0 || psk->ckn_len > ESP_ETH_MKA_MAX_KEY_LEN) {
            os_free(ctx);
            mka_unlock();
            return ESP_ERR_INVALID_ARG;
        }
        ctx->psk_cak_len = psk->cak_len;
        ctx->psk_ckn_len = psk->ckn_len;
        os_memcpy(ctx->psk_cak, psk->cak, ctx->psk_cak_len);
        os_memcpy(ctx->psk_ckn, psk->ckn, ctx->psk_ckn_len);
    }

    esp_err_t ret = esp_eth_ioctl(config->eth_handle, ETH_CMD_G_MAC_ADDR, ctx->own_addr);
    if (ret != ESP_OK) {
        forced_memzero(ctx->psk_cak, sizeof(ctx->psk_cak));
        forced_memzero(ctx->psk_ckn, sizeof(ctx->psk_ckn));
        os_free(ctx);
        mka_unlock();
        return ret;
    }

    ret = esp_eth_security_get_macsec_ctx(ctx->security_ctx, (void **)&ctx->macsec_ctx);
    if (ret != ESP_OK || !ctx->macsec_ctx) {
        forced_memzero(ctx->psk_cak, sizeof(ctx->psk_cak));
        forced_memzero(ctx->psk_ckn, sizeof(ctx->psk_ckn));
        os_free(ctx);
        mka_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    /* Commit externally visible policy only after every prerequisite that can
     * fail during construction has succeeded. */
    esp_mka_update_security_policy(ctx);

    ctx->initialized = true;
    ctx->next = s_mka_ctx_list;
    s_mka_ctx_list = ctx;
    mka_unlock();

    wpa_printf(MSG_INFO, "MKA: initialized for " MACSTR, MAC2STR(ctx->own_addr));
    return ESP_OK;
}

esp_err_t esp_eth_mka_deinit(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = mka_dispatch_enter();
    if (!atomic_load(&s_mka_lock) || !eth_handle) {
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    mka_lock();
    esp_eth_mka_ctx_t **link = &s_mka_ctx_list;
    while (*link && (*link)->eth_handle != eth_handle) {
        link = &(*link)->next;
    }
    if (!*link) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    esp_eth_mka_ctx_t *ctx = *link;
    *link = ctx->next;
    ctx->initialized = false;

    /* Deinit is a hard fail-closed boundary even when invoked through the
     * low-level/internal API rather than the unified session owner. */
    (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
    (void)esp_eth_security_set_secy_operational(ctx->security_ctx, false);
    mka_unlock();

    if (ctx->kay) {
        ctx->backend_faulted |= ctx->kay->backend_faulted;
        ieee802_1x_kay_deinit(ctx->kay);
        if (mka_any_sa_created(ctx->rx_sa_created) ||
                mka_any_sa_created(ctx->tx_sa_created)) {
            esp_mka_backend_fault(ctx, "orphan association during KaY teardown");
        }
        ctx->kay = NULL;
    }
    ctx->active = false;
    forced_memzero(ctx->psk_cak, sizeof(ctx->psk_cak));
    forced_memzero(ctx->psk_ckn, sizeof(ctx->psk_ckn));
    os_free(ctx);
    mka_dispatch_leave(dispatch_acquired);
    return ESP_OK;
}

esp_err_t esp_eth_mka_set_psk(esp_eth_handle_t eth_handle, const esp_eth_mka_psk_t *psk)
{
    if (!atomic_load(&s_mka_lock) || !eth_handle || !psk) {
        return ESP_ERR_INVALID_ARG;
    }

    if ((psk->cak_len != 16 && psk->cak_len != 32) ||
            psk->ckn_len == 0 || psk->ckn_len > ESP_ETH_MKA_MAX_KEY_LEN) {
        return ESP_ERR_INVALID_ARG;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx || ctx->active) {
        mka_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    forced_memzero(ctx->psk_cak, sizeof(ctx->psk_cak));
    forced_memzero(ctx->psk_ckn, sizeof(ctx->psk_ckn));
    ctx->psk_cak_len = psk->cak_len;
    ctx->psk_ckn_len = psk->ckn_len;
    os_memcpy(ctx->psk_cak, psk->cak, ctx->psk_cak_len);
    os_memcpy(ctx->psk_ckn, psk->ckn, ctx->psk_ckn_len);
    mka_unlock();
    return ESP_OK;
}

esp_err_t esp_eth_mka_set_policy(esp_eth_handle_t eth_handle, esp_eth_macsec_policy_t policy)
{
    if (!atomic_load(&s_mka_lock) || !eth_handle ||
            policy < ESP_ETH_MACSEC_POLICY_SHOULD_SECURE ||
            policy > ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT) {
        return ESP_ERR_INVALID_ARG;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx || ctx->active || mka_any_sa_created(ctx->tx_sa_created) ||
            mka_any_sa_created(ctx->rx_sa_created)) {
        mka_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    ctx->config.policy = policy;
    ctx->protect_frames = true;
    ctx->macsec_encrypt = policy == ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT;
    esp_mka_update_security_policy(ctx);
    mka_unlock();
    return ESP_OK;
}

esp_err_t esp_eth_mka_notify_eap_reauth_start(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = mka_dispatch_enter();
    if (!atomic_load(&s_mka_lock) || !eth_handle) {
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_ARG;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    /* A configured PSK identifies the independent MKA-PSK mode. EAP
     * reauthentication must not disturb that participant. */
    if (ctx->psk_cak_len != 0) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_OK;
    }

    (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
    (void)esp_eth_security_set_secy_operational(ctx->security_ctx, false);

    if (ctx->kay) {
        ctx->backend_faulted |= ctx->kay->backend_faulted;
        ieee802_1x_kay_deinit(ctx->kay);
        if (mka_any_sa_created(ctx->rx_sa_created) ||
                mka_any_sa_created(ctx->tx_sa_created)) {
            esp_mka_backend_fault(ctx, "orphan association during KaY teardown");
        }
        ctx->kay = NULL;
    }
    os_memset(ctx->rx_sa_created, 0, sizeof(ctx->rx_sa_created));
    os_memset(ctx->tx_sa_created, 0, sizeof(ctx->tx_sa_created));
    os_memset(ctx->rx_sa_enabled, 0, sizeof(ctx->rx_sa_enabled));
    os_memset(ctx->tx_sa_enabled, 0, sizeof(ctx->tx_sa_enabled));
    ctx->rx_sc_created = false;
    ctx->tx_sc_created = false;
    ctx->topology_failed = false;
    ctx->active = false;
    esp_mka_update_security_policy(ctx);

    mka_unlock();
    mka_dispatch_leave(dispatch_acquired);
    return ESP_OK;
}

esp_err_t esp_eth_mka_notify_eap_success(esp_eth_handle_t eth_handle,
                                         const uint8_t *msk, size_t msk_len,
                                         const uint8_t *peer_addr,
                                         const uint8_t *session_id, size_t session_id_len)
{
    bool dispatch_acquired = mka_dispatch_enter();
    if (!atomic_load(&s_mka_lock) || !eth_handle || !msk || msk_len < 16 || !peer_addr ||
            !session_id || session_id_len == 0) {
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_ARG;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx || ctx->backend_faulted) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    /* Derive replacement keying material before creating the new KaY.
     * Closed reauthentication has already withdrawn the old EAP-derived
     * participant and readiness at EAP start. */
    struct mka_key_name ckn;
    struct mka_key cak;
    forced_memzero(&ckn, sizeof(ckn));
    forced_memzero(&cak, sizeof(cak));

    const size_t kdk_len = 16;
    cak.len = DEFAULT_KEY_LEN;
    if (ieee802_1x_cak_aes_cmac(msk, kdk_len, ctx->own_addr,
                                peer_addr, cak.key, cak.len) < 0) {
        forced_memzero(&cak, sizeof(cak));
        forced_memzero(&ckn, sizeof(ckn));
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_FAIL;
    }

    ckn.len = DEFAULT_CKN_LEN;
    if (ieee802_1x_ckn_aes_cmac(msk, kdk_len, ctx->own_addr,
                                peer_addr, session_id, session_id_len, ckn.name) < 0) {
        forced_memzero(&cak, sizeof(cak));
        forced_memzero(&ckn, sizeof(ckn));
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_FAIL;
    }

    struct ieee802_1x_kay_ctx *kay_ctx = esp_eth_mka_alloc_kay_ctx(ctx);
    if (!kay_ctx) {
        forced_memzero(&cak, sizeof(cak));
        forced_memzero(&ckn, sizeof(ckn));
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_NO_MEM;
    }

    /* Closed reauth deliberately tears down the old protected session before
     * activating the replacement. If any replacement step fails, readiness
     * remains down and data stays closed. */
    if (ctx->kay) {
        ctx->backend_faulted |= ctx->kay->backend_faulted;
        ieee802_1x_kay_deinit(ctx->kay);
        if (mka_any_sa_created(ctx->rx_sa_created) ||
                mka_any_sa_created(ctx->tx_sa_created)) {
            esp_mka_backend_fault(ctx, "orphan association during KaY teardown");
        }
        ctx->kay = NULL;
        ctx->active = false;
        os_memset(ctx->rx_sa_created, 0, sizeof(ctx->rx_sa_created));
        os_memset(ctx->tx_sa_created, 0, sizeof(ctx->tx_sa_created));
        os_memset(ctx->rx_sa_enabled, 0, sizeof(ctx->rx_sa_enabled));
        os_memset(ctx->tx_sa_enabled, 0, sizeof(ctx->tx_sa_enabled));
        ctx->rx_sc_created = false;
        ctx->tx_sc_created = false;
        esp_mka_update_security_policy(ctx);
    }

    if (ctx->backend_faulted) {
        forced_memzero(&cak, sizeof(cak));
        forced_memzero(&ckn, sizeof(ckn));
        os_free(kay_ctx);
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }
    esp_eth_mka_config_t *cfg = &ctx->config;
    ctx->kay = ieee802_1x_kay_init(kay_ctx, convert_policy(cfg->policy),
                                   cfg->replay_protect, cfg->replay_window,
                                   0, cfg->port, cfg->actor_priority, 0,
                                   cfg->include_icv_indicator, "eth", ctx->own_addr);
    if (!ctx->kay) {
        forced_memzero(&cak, sizeof(cak));
        forced_memzero(&ckn, sizeof(ckn));
        (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
        (void)esp_eth_security_set_secy_operational(ctx->security_ctx, false);
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_FAIL;
    }
    if (ctx->kay->l2_mka) {
        l2_packet_set_esp_mka_ctx(ctx->kay->l2_mka, ctx);
    }

    struct ieee802_1x_mka_participant *participant =
        ieee802_1x_kay_create_mka(ctx->kay, &ckn, &cak, 0, EAP_EXCHANGE, false);
    forced_memzero(&cak, sizeof(cak));
    forced_memzero(&ckn, sizeof(ckn));
    if (!participant) {
        ctx->backend_faulted |= ctx->kay->backend_faulted;
        ieee802_1x_kay_deinit(ctx->kay);
        if (mka_any_sa_created(ctx->rx_sa_created) ||
                mka_any_sa_created(ctx->tx_sa_created)) {
            esp_mka_backend_fault(ctx, "orphan association during KaY teardown");
        }
        ctx->kay = NULL;
        ctx->active = false;
        (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
        (void)esp_eth_security_set_secy_operational(ctx->security_ctx, false);
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_FAIL;
    }

    ctx->active = true;
#if CONFIG_ETH_MACSEC_TEST_ENABLE
    ctx->test_generation++;
#endif
    mka_unlock();
    mka_dispatch_leave(dispatch_acquired);
    return ESP_OK;
}

esp_err_t esp_eth_mka_start(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = mka_dispatch_enter();
    if (!atomic_load(&s_mka_lock) || !eth_handle) {
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx || ctx->psk_cak_len == 0 || ctx->backend_faulted) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }
    if (ctx->active) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_OK;
    }

    esp_eth_mka_config_t *cfg = &ctx->config;
    struct ieee802_1x_kay_ctx *kay_ctx = esp_eth_mka_alloc_kay_ctx(ctx);
    if (!kay_ctx) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_NO_MEM;
    }

    ctx->kay = ieee802_1x_kay_init(kay_ctx, convert_policy(cfg->policy),
                                   cfg->replay_protect, cfg->replay_window,
                                   0, cfg->port, cfg->actor_priority, 0,
                                   cfg->include_icv_indicator, "eth", ctx->own_addr);
    if (!ctx->kay) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_FAIL;
    }
    if (ctx->kay->l2_mka) {
        l2_packet_set_esp_mka_ctx(ctx->kay->l2_mka, ctx);
    }

    struct mka_key_name ckn;
    struct mka_key cak;
    forced_memzero(&ckn, sizeof(ckn));
    forced_memzero(&cak, sizeof(cak));
    cak.len = ctx->psk_cak_len;
    ckn.len = ctx->psk_ckn_len;
    os_memcpy(cak.key, ctx->psk_cak, cak.len);
    os_memcpy(ckn.name, ctx->psk_ckn, ckn.len);

    struct ieee802_1x_mka_participant *participant =
        ieee802_1x_kay_create_mka(ctx->kay, &ckn, &cak, 0, PSK, true);
    forced_memzero(&cak, sizeof(cak));
    forced_memzero(&ckn, sizeof(ckn));
    if (!participant) {
        ctx->backend_faulted |= ctx->kay->backend_faulted;
        ieee802_1x_kay_deinit(ctx->kay);
        if (mka_any_sa_created(ctx->rx_sa_created) ||
                mka_any_sa_created(ctx->tx_sa_created)) {
            esp_mka_backend_fault(ctx, "orphan association during KaY teardown");
        }
        ctx->kay = NULL;
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_FAIL;
    }

    ctx->active = true;
#if CONFIG_ETH_MACSEC_TEST_ENABLE
    ctx->test_generation++;
#endif
    mka_unlock();
    mka_dispatch_leave(dispatch_acquired);
    return ESP_OK;
}

esp_err_t esp_eth_mka_stop(esp_eth_handle_t eth_handle)
{
    bool dispatch_acquired = mka_dispatch_enter();
    if (!atomic_load(&s_mka_lock) || !eth_handle) {
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }
    (void)esp_eth_security_set_controlled_port(ctx->security_ctx, false);
    (void)esp_eth_security_set_secy_operational(ctx->security_ctx, false);
    if (ctx->kay) {
        ctx->backend_faulted |= ctx->kay->backend_faulted;
        ieee802_1x_kay_deinit(ctx->kay);
        if (mka_any_sa_created(ctx->rx_sa_created) ||
                mka_any_sa_created(ctx->tx_sa_created)) {
            esp_mka_backend_fault(ctx, "orphan association during KaY teardown");
        }
        ctx->kay = NULL;
    }
    os_memset(ctx->rx_sa_created, 0, sizeof(ctx->rx_sa_created));
    os_memset(ctx->tx_sa_created, 0, sizeof(ctx->tx_sa_created));
    os_memset(ctx->rx_sa_enabled, 0, sizeof(ctx->rx_sa_enabled));
    os_memset(ctx->tx_sa_enabled, 0, sizeof(ctx->tx_sa_enabled));
    ctx->rx_sc_created = false;
    ctx->tx_sc_created = false;
    ctx->topology_failed = false;
    ctx->active = false;
    mka_unlock();
    mka_dispatch_leave(dispatch_acquired);
    return ESP_OK;
}

#if CONFIG_ETH_MACSEC_TEST_ENABLE
uint32_t esp_eth_mka_test_generation(esp_eth_handle_t eth_handle)
{
    if (!atomic_load(&s_mka_lock) || !eth_handle) {
        return 0;
    }
    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    uint32_t generation = ctx ? ctx->test_generation : 0;
    mka_unlock();
    return generation;
}

esp_err_t esp_eth_mka_test_create_receive_sc(esp_eth_handle_t eth_handle,
                                             const uint8_t sci[8])
{
    if (!eth_handle || !sci) {
        return ESP_ERR_INVALID_ARG;
    }

    bool dispatch_acquired = mka_dispatch_enter();
    if (!atomic_load(&s_mka_lock)) {
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    mka_lock();
    esp_eth_mka_ctx_t *ctx = mka_find_locked(eth_handle);
    if (!ctx) {
        mka_unlock();
        mka_dispatch_leave(dispatch_acquired);
        return ESP_ERR_INVALID_STATE;
    }

    struct receive_sc sc = {0};
    os_memcpy(sc.sci.addr, sci, ETH_ALEN);
    os_memcpy(&sc.sci.port, sci + ETH_ALEN, sizeof(sc.sci.port));
    int ret = esp_create_receive_sc(ctx, &sc, Strict,
                                    CONFIDENTIALITY_OFFSET_0);
    mka_unlock();
    mka_dispatch_leave(dispatch_acquired);
    return ret == 0 ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}
#endif /* CONFIG_ETH_MACSEC_TEST_ENABLE */

#endif /* CONFIG_ETH_MACSEC_MKA_ENABLE */
