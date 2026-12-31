/*
 * SPDX-FileCopyrightText: 2020-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "crypto/crypto.h"
#include "esp_owe_i.h"
#include "rsn_supp/wpa.h"

#ifdef CONFIG_OWE_SOFTAP
#include "ap/hostapd.h"
#include "ap/sta_info.h"
#include "ap/wpa_auth.h"
#include "ap/wpa_auth_i.h"
#include "common/ieee802_11_defs.h"
#include "crypto/sha256.h"
#include "utils/eloop.h"
#include "esp_timer.h"
#include <stdatomic.h>
#endif

#ifdef CONFIG_OWE_STA
uint8_t *owe_build_dhie(uint16_t group)
{
    struct wpa_sm *sm = NULL;
    sm = get_wpa_sm();
    return (uint8_t *)(owe_build_assoc_req(sm, group));
}

void owe_deinit(void)
{
    struct wpa_sm *sm;
    sm = get_wpa_sm();
    if (sm->key_mgmt == WPA_KEY_MGMT_OWE) {
        if (sm->owe_ie) {
            wpabuf_free(sm->owe_ie);
            sm->owe_ie = NULL;
        }
        crypto_ecdh_deinit(sm->owe_ecdh);
        sm->owe_ecdh = NULL;
    }
}

void esp_wifi_register_owe_cb(struct wpa_funcs *wpa_cb)
{
    wpa_cb->owe_build_dhie = owe_build_dhie;
    wpa_cb->owe_process_assoc_resp = owe_process_assoc_resp;
}
#endif /* CONFIG_OWE_STA */

#ifdef CONFIG_OWE_SOFTAP
/* An AP key is referenced by the current AP and by each queued job.
 * Station state retains only the public key and completed PMK for retries.
 * Rotation never changes the key selected by an outstanding job. */
/* Lifetime of a shared AP key. The worker generates the replacement
 * OWE_KEY_ROTATE_LEAD_US before the current key expires, so a new key is
 * normally published before the old one is dropped. */
#define OWE_KEY_MAX_AGE_US (60LL * 1000 * 1000)
#define OWE_KEY_ROTATE_LEAD_US (5LL * 1000 * 1000)
#define OWE_KEY_ROTATE_US (OWE_KEY_MAX_AGE_US - OWE_KEY_ROTATE_LEAD_US)
#define OWE_KEY_RETRY_US (1LL * 1000 * 1000)

struct owe_ap_key {
    atomic_uint refs;
    struct crypto_ecdh *ecdh;
    u8 pub[OWE_PRIME_LEN];
    int64_t created_us;
};

/* Only Wi-Fi accesses the active pointer and current key. Rotation belongs
 * to the crypto task; the owning worker keeps this state alive. */
struct owe_ap_key_state {
    struct owe_ap_key *current;
    _Atomic(struct owe_ap_key *) replacement;
    int64_t next_rotation;
};
static struct owe_ap_key_state *owe_active;

static void owe_key_put(struct owe_ap_key *key)
{
    if (key && atomic_fetch_sub_explicit(&key->refs, 1,
                                         memory_order_acq_rel) == 1) {
        if (key->ecdh) {
            crypto_ecdh_deinit(key->ecdh);
        }
        forced_memzero(key, sizeof(*key));
        os_free(key);
    }
}

static struct owe_ap_key *owe_key_new(void)
{
    struct owe_ap_key *key = os_zalloc(sizeof(*key));
    if (!key) {
        return NULL;
    }
    atomic_init(&key->refs, 1);
    key->ecdh = crypto_ecdh_init(OWE_DH_GRP19);
    struct wpabuf *pub = key->ecdh ?
                         crypto_ecdh_get_pubkey(key->ecdh, 0) : NULL;
    pub = wpabuf_zeropad(pub, OWE_PRIME_LEN);
    if (!pub || wpabuf_len(pub) != OWE_PRIME_LEN) {
        wpabuf_free(pub);
        owe_key_put(key);
        return NULL;
    }
    os_memcpy(key->pub, wpabuf_head(pub), sizeof(key->pub));
    wpabuf_free(pub);
    key->created_us = esp_timer_get_time();
    return key;
}

struct owe_ap_key_state *esp_owe_key_start(void)
{
    if (owe_active) {
        return NULL;
    }
    struct owe_ap_key_state *state = os_zalloc(sizeof(*state));
    if (!state) {
        return NULL;
    }
    atomic_init(&state->replacement, NULL);
    state->current = owe_key_new();
    if (!state->current) {
        os_free(state);
        return NULL;
    }
    state->next_rotation = state->current->created_us + OWE_KEY_ROTATE_US;
    owe_active = state;
    return state;
}

bool esp_owe_worker_poll(struct owe_ap_key_state *state)
{
    if (atomic_load_explicit(&state->replacement, memory_order_acquire)) {
        return true;
    }
    int64_t now = esp_timer_get_time();
    if (now < state->next_rotation) {
        return false;
    }
    struct owe_ap_key *key = owe_key_new();
    if (!key) {
        state->next_rotation = esp_timer_get_time() + OWE_KEY_RETRY_US;
        return true;
    }
    state->next_rotation = key->created_us + OWE_KEY_ROTATE_US;
    atomic_store_explicit(&state->replacement, key, memory_order_release);
    return true;
}

void esp_owe_key_publish(void)
{
    struct owe_ap_key_state *state = owe_active;
    if (!state) {
        return;
    }
    struct owe_ap_key *key = atomic_exchange_explicit(&state->replacement, NULL,
                                                      memory_order_acq_rel);
    if (key) {
        struct owe_ap_key *old = state->current;
        state->current = key;
        owe_key_put(old);
    }
    if (state->current &&
            esp_timer_get_time() - state->current->created_us >= OWE_KEY_MAX_AGE_US) {
        owe_key_put(state->current);
        state->current = NULL;
    }
}

void esp_owe_key_detach(struct owe_ap_key_state *state)
{
    /* Wi-Fi task only; a retiring worker cannot clear a new AP. */
    if (owe_active == state) {
        owe_active = NULL;
    }
}

void esp_owe_key_stop(struct owe_ap_key_state *state)
{
    /* Last worker owner only, after Wi-Fi detachment. */
    if (state) {
        owe_key_put(atomic_exchange(&state->replacement, NULL));
        owe_key_put(state->current);
        os_free(state);
    }
}

static void owe_pending_timeout(void *eloop_ctx, void *timeout_ctx);

void esp_owe_sta_clear_exchange(struct sta_info *sta)
{
    if (sta->owe_job) {
        eloop_cancel_timeout(owe_pending_timeout, ELOOP_ALL_CTX, sta);
    }
    /* The queued job retains its own key and is reaped by the worker path.
     * Clearing this identity invalidates its eventual completion. */
    sta->owe_job = NULL;
    wpabuf_free(sta->owe_pubkey);
    sta->owe_pubkey = NULL;
    bin_clear_free(sta->owe_pmk, sta->owe_pmk_len);
    sta->owe_pmk = NULL;
    sta->owe_pmk_len = 0;
    sta->owe_pmksa_reused = false;
    sta->owe_group = 0;
    sta->owe_peer_dh_len = 0;
    forced_memzero(sta->owe_peer_dh, sizeof(sta->owe_peer_dh));
}

static void owe_fail_sta(struct sta_info *sta)
{
    u8 addr[ETH_ALEN];
    os_memcpy(addr, sta->addr, sizeof(addr));
    esp_owe_sta_clear_exchange(sta);
    if (sta->wpa_sm) {
        struct wpa_state_machine *sm = sta->wpa_sm;
        sta->wpa_sm = NULL;
        wpa_auth_sta_deinit(sm);
    }
    /* The driver owns the associated station and invokes its remove
     * callback. Do not release a driver-visible station pointer here. */
    esp_wifi_ap_deauth_internal(addr, WLAN_REASON_UNSPECIFIED);
}

static void owe_pending_timeout(void *eloop_ctx, void *timeout_ctx)
{
    struct hostapd_data *hapd = eloop_ctx;
    struct sta_info *sta = timeout_ctx;

    if (hapd && sta && sta->owe_job &&
            ap_get_sta(hapd, sta->addr) == sta) {
        wpa_printf(MSG_INFO, "OWE: expiring unfinished key exchange");
        owe_fail_sta(sta);
    }
}

void esp_owe_job_free(struct owe_crypto_job *job)
{
    if (job) {
        owe_key_put(job->key);
        forced_memzero(job, sizeof(*job));
        os_free(job);
    }
}

void esp_owe_job_run(struct owe_crypto_job *job)
{
    /* Keep the existing OWE group-19 derivation, without accessing STA or
     * hostapd state from the worker. */
    struct wpabuf *secret = crypto_ecdh_set_peerkey(job->key->ecdh, 0,
                                                    job->peer_pubkey,
                                                    OWE_PRIME_LEN);
    u8 padded_secret[OWE_PRIME_LEN] = {0};
    u8 salt[2 * OWE_PRIME_LEN + 2];
    u8 prk[SHA256_MAC_LEN];
    const char *info = "OWE Key Generation";
    job->result = -1;
    if (!secret || !wpabuf_len(secret) || wpabuf_len(secret) > sizeof(padded_secret)) {
        wpabuf_clear_free(secret);
        return;
    }
    os_memcpy(padded_secret + sizeof(padded_secret) - wpabuf_len(secret),
              wpabuf_head(secret), wpabuf_len(secret));
    wpabuf_clear_free(secret);
    os_memcpy(salt, job->peer_pubkey, OWE_PRIME_LEN);
    os_memcpy(salt + OWE_PRIME_LEN, job->key->pub, OWE_PRIME_LEN);
    WPA_PUT_LE16(salt + 2 * OWE_PRIME_LEN, OWE_DH_GRP19);
    if (hmac_sha256(salt, sizeof(salt), padded_secret,
                    sizeof(padded_secret), prk) == 0) {
        job->result = hmac_sha256_kdf(prk, sizeof(prk), NULL,
                                      (const u8 *)info, os_strlen(info),
                                      job->pmk, sizeof(job->pmk));
    }
    forced_memzero(prk, sizeof(prk));
    forced_memzero(padded_secret, sizeof(padded_secret));
}

/* Validate the compact public point before Association Success. P-256
 * has cofactor one; a non-infinity point on the curve is sufficient. */
static bool owe_validate_peer(const u8 *pub)
{
    struct crypto_ec *ec = crypto_ec_init(OWE_DH_GRP19);
    struct crypto_bignum *x = crypto_bignum_init_set(pub, OWE_PRIME_LEN);
    struct crypto_ec_point *point = ec ? crypto_ec_point_init(ec) : NULL;
    bool valid = ec && x && point &&
                 crypto_bignum_cmp(x, crypto_ec_get_prime(ec)) < 0 &&
                 crypto_ec_point_solve_y_coord(ec, point, x, 0) == 0 &&
                 !crypto_ec_point_is_at_infinity(ec, point) &&
                 crypto_ec_point_is_on_curve(ec, point) == 1;
    if (point) {
        crypto_ec_point_deinit(point, 0);
    }
    if (x) {
        crypto_bignum_deinit(x, 0);
    }
    if (ec) {
        crypto_ec_deinit(ec);
    }
    return valid;
}

uint16_t owe_process_assoc_req(struct hostapd_data *hapd, struct sta_info *sta,
                               const u8 *owe_dh, u8 owe_dh_len)
{
    sta->owe_pmksa_reused = false;
    if (wpa_auth_sta_get_pmksa(sta->wpa_sm)) {
        esp_owe_sta_clear_exchange(sta);
        sta->owe_pmksa_reused = true;
        return WLAN_STATUS_SUCCESS;
    }
    if (!owe_dh || owe_dh_len != OWE_DHIE_LEN - 2 ||
            owe_dh[0] != WLAN_EID_EXTENSION || owe_dh[1] != owe_dh_len ||
            owe_dh[2] != WLAN_EID_EXT_OWE_DH_PARAM) {
        return WLAN_STATUS_INVALID_IE;
    }
    sta->owe_group = WPA_GET_LE16(owe_dh + 3);
    if (sta->owe_group != OWE_DH_GRP19) {
        return WLAN_STATUS_FINITE_CYCLIC_GROUP_NOT_SUPPORTED;
    }

    /* Exact retries keep the original public key and pending/completed PMK,
     * even after the corresponding AP private key has been retired. */
    if (!sta->owe_pubkey) {
        if (!owe_validate_peer(owe_dh + 5)) {
            return WLAN_STATUS_UNSPECIFIED_FAILURE;
        }
        esp_owe_key_publish();
        struct owe_ap_key *key = owe_active ? owe_active->current : NULL;
        if (!key) {
            return WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
        }
        struct owe_crypto_job *job = os_zalloc(sizeof(*job));
        if (!job) {
            return WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
        }
        job->hdr.type = CRYPTO_JOB_OWE;
        job->key = key;
        atomic_fetch_add_explicit(&key->refs, 1, memory_order_relaxed);
        os_memcpy(job->peer_addr, sta->addr, ETH_ALEN);
        os_memcpy(job->peer_pubkey, owe_dh + 5, OWE_PRIME_LEN);
        sta->owe_pubkey = wpabuf_alloc_copy(key->pub, sizeof(key->pub));
        sta->owe_job = job;
        /* Retransmissions do not extend this deadline. */
        if (!sta->owe_pubkey ||
                eloop_register_timeout(10, 0, owe_pending_timeout, hapd, sta) < 0 ||
                esp_owe_post_job(job) != 0) {
            esp_owe_sta_clear_exchange(sta);
            esp_owe_job_free(job);
            return WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
        }
    }

    /* PMKID depends only on the public keys and can be installed before
     * the response. The four-way handshake waits for the worker's PMK. */
    const u8 *addr[] = { owe_dh + 5, wpabuf_head(sta->owe_pubkey) };
    size_t len[] = { OWE_PRIME_LEN, wpabuf_len(sta->owe_pubkey) };
    u8 pmkid[SHA256_MAC_LEN];
    if (sha256_vector(2, addr, len, pmkid) < 0) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    os_memcpy(sta->wpa_sm->pmkid, pmkid, PMKID_LEN);
    sta->wpa_sm->pmkid_set = 1;
    return WLAN_STATUS_SUCCESS;
}

void esp_owe_job_complete(struct hostapd_data *hapd, struct owe_crypto_job *job,
                          bool run_handshake)
{
    struct sta_info *sta = hapd ? ap_get_sta(hapd, job->peer_addr) : NULL;
    if (!sta || sta->owe_job != job) {
        return;
    }
    if (!run_handshake) {
        esp_owe_sta_clear_exchange(sta);
        return;
    }
    if (job->result != 0 || !sta->wpa_sm ||
            sta->wpa_sm->wpa_key_mgmt != WPA_KEY_MGMT_OWE ||
            !sta->wpa_sm->pmkid_set) {
        goto fail;
    }
    sta->owe_pmk = os_malloc(sizeof(job->pmk));
    if (!sta->owe_pmk) {
        goto fail;
    }
    os_memcpy(sta->owe_pmk, job->pmk, sizeof(job->pmk));
    sta->owe_pmk_len = sizeof(job->pmk);
    int ret = wpa_auth_sta_associated(hapd->wpa_auth, sta->wpa_sm);
    sta = ap_get_sta(hapd, job->peer_addr);
    if (!sta || sta->owe_job != job) {
        return;
    }
    if (ret != 0 || !sta->wpa_sm) {
        if (ret > 0) {
            sta->wpa_sm = NULL;
        }
        goto fail;
    }
    eloop_cancel_timeout(owe_pending_timeout, hapd, sta);
    sta->owe_job = NULL;
    if (wpa_auth_pmksa_add2(hapd->wpa_auth, sta->addr, sta->owe_pmk,
                            sta->owe_pmk_len, sta->wpa_sm->pmkid, 0,
                            WPA_KEY_MGMT_OWE, NULL) < 0) {
        wpa_printf(MSG_DEBUG, "OWE: failed to cache accepted PMK");
    }
    return;

fail:
    owe_fail_sta(sta);
}

struct wpabuf *esp_owe_build_assoc_resp_dhie(struct hostapd_data *hapd, const u8 *bssid, int *owe_ie_len)
{

    if (!hapd || !hapd->wpa_auth || !hapd->wpa_auth->wpa_ie) {
        wpa_printf(MSG_ERROR, "Invalid hapd or WPA auth data");
        return NULL;
    }

    struct wpabuf *pub;
    struct sta_info *sta = ap_get_sta(hapd, bssid);
    if (!sta) {
        return NULL;
    }

    struct wpabuf *owe_buf = wpabuf_alloc(OWE_IE_INIT_LEN);
    if (!owe_buf) {
        wpa_printf(MSG_ERROR, "Memory allocation failed for OWE IE");
        return NULL;
    }

    // If PMKSA caching is used, write and return only RSN IE with PMKID
    if (sta->wpa_sm && sta->wpa_sm->pmksa) {
        u8 *pos, buf[257];
        pos = buf;

        wpa_printf(MSG_DEBUG, "OWE: Using PMKSA caching for Assoc Resp");
        pos = wpa_auth_write_assoc_resp_owe(hapd, sta->wpa_sm, pos,
                                            buf + sizeof(buf) - pos);

        if (wpabuf_resize(&owe_buf, pos - buf) < 0) {
            wpa_printf(MSG_ERROR, "OWE: wpabuf_resize failed for PMKSA assoc resp");
            wpabuf_free(owe_buf);
            *owe_ie_len = 0;
            return NULL;
        }
        wpabuf_put_data(owe_buf, buf, pos - buf);
        *owe_ie_len = pos - buf;
        return owe_buf;
    }

    if (sta->owe_pubkey) {
        if (!sta->wpa_sm) {
            wpa_printf(MSG_ERROR, "OWE: Missing WPA state machine for assoc resp");
            wpabuf_free(owe_buf);
            *owe_ie_len = 0;
            return NULL;
        }

        u8 buf[257];
        u8 *pos = buf;

        pos = wpa_auth_write_assoc_resp_owe(hapd, sta->wpa_sm, pos,
                                            buf + sizeof(buf) - pos);
        size_t rsne_len = (size_t)(pos - buf);

        if (rsne_len == 0 || pos > buf + sizeof(buf)) {
            wpa_printf(MSG_ERROR, "OWE: Failed to write RSN IE for assoc resp");
            wpabuf_free(owe_buf);
            *owe_ie_len = 0;
            return NULL;
        }

        pub = sta->owe_pubkey;

        wpa_hexdump_buf(MSG_DEBUG, "Own public key", pub);

        size_t dh_len = 5 + wpabuf_len(pub);

        if (wpabuf_resize(&owe_buf, rsne_len + dh_len) < 0) {
            wpa_printf(MSG_ERROR, "OWE: wpabuf_resize failed for assoc resp IEs");
            wpabuf_free(owe_buf);
            *owe_ie_len = 0;
            return NULL;
        }
        wpabuf_put_data(owe_buf, buf, rsne_len);
        wpabuf_put_u8(owe_buf, WLAN_EID_EXTENSION);
        wpabuf_put_u8(owe_buf, 1 + 2 + wpabuf_len(pub));
        wpabuf_put_u8(owe_buf, WLAN_EID_EXT_OWE_DH_PARAM);
        wpabuf_put_le16(owe_buf, IANA_SECP256R1);
        wpabuf_put_buf(owe_buf, pub);

        wpa_hexdump_buf(MSG_DEBUG, "OWE: Buffer", owe_buf);
    }
    *owe_ie_len = wpabuf_len(owe_buf);

    return owe_buf;
}
#endif /* CONFIG_OWE_SOFTAP */
