/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#if (defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)) || defined(CONFIG_OWE_SOFTAP)

#if defined(CONFIG_WPA3_SAE) || defined(CONFIG_SAE)
#include "common/sae.h"
#endif
#include "common/ieee802_11_defs.h"
#include "esp_wifi_driver.h"
#include "rsn_supp/wpa.h"
#include "ap/hostapd.h"
#include "ap/ieee802_11.h"
#include "ap/sta_info.h"
#include "ap/comeback_token.h"
#include "ap/wpa_auth.h"
#include "crypto/crypto.h"
#include "crypto/sha256.h"
#include "esp_wpa3_i.h"
#include "utils/eloop.h"
#include "endian.h"
#include "esp_hostap.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stddef.h>
#include "common/defs.h"
#ifdef CONFIG_OWE_SOFTAP
#include "esp_owe_i.h"
#endif

_Static_assert(WPA3_HOSTAP_SAE_DONE_QUEUE_DEPTH >=
               WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH,
               "SAE done queue must hold every outstanding worker job");

/*
 * SAE for SoftAP keeps the SAE state machine and all sta_info / hostapd access
 * on the Wi-Fi task. Only expensive public-key math is offloaded to a dedicated
 * crypto worker operating on a detached SAE context. The worker never
 * dereferences sta_info or hostapd_data, so those structures remain single-owner.
 *
 *   Phase 1 (Wi-Fi task)  wpa3_sae_process_commit_queue() ->
 *                         parse/validate and queue the job to the worker.
 *   Phase 2 (worker)      esp_sae_crypto_task() -> run the heavy math, hand the
 *                         job back via the done queue + a Wi-Fi IPC kick.
 *   Phase 3 (Wi-Fi task)  wpa3_sae_crypto_done() -> reattach, complete the state
 *                         machine or PMKSA cache insertion and start handshake.
 */

struct sae_crypto_worker {
    QueueHandle_t jobs;
    QueueHandle_t done;
    SemaphoreHandle_t exited;
    atomic_uint refs;
    atomic_bool stop_requested;
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    struct sae_pt *retired_pt;
#endif
#ifdef CONFIG_OWE_SOFTAP
    struct owe_ap_key_state *owe;
#endif
};

/* Wi-Fi and crypto tasks each own one reference. Only Wi-Fi accesses the
 * active worker pointer; the crypto task uses its own argument. */
static struct sae_crypto_worker *g_sae_worker;
static atomic_bool g_sae_active = ATOMIC_VAR_INIT(false);
static struct hostapd_data *g_sae_hapd;
static atomic_uint g_sae_jobs_in_flight = ATOMIC_VAR_INIT(0);
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
static u64 g_sae_gen_counter;

/*
 * Send the SAE Authentication reply for an error/anti-clogging response.
 * No reply is sent on success. The optional @data buffer (e.g. an
 * anti-clogging token request) is owned by the caller and not freed here.
 */
void wpa3_sae_send_auth_reply_tail(struct hostapd_data *hapd,
                                   struct sta_info *sta, u8 *buf, size_t len,
                                   u8 *bssid, u16 auth_transaction, u16 resp,
                                   struct wpabuf *data)
{
    struct wpabuf *group_copy = NULL;

    (void) sta;
    if (resp == WLAN_STATUS_SUCCESS) {
        return;
    }

    /* Copy the Finite Cyclic Group field from the request if we rejected it
     * as an unsupported group. */
    if (resp == WLAN_STATUS_FINITE_CYCLIC_GROUP_NOT_SUPPORTED &&
            !data && len >= 2) {
        group_copy = wpabuf_alloc_copy(buf, 2);
        data = group_copy;
    }

    esp_send_sae_auth_reply(hapd, bssid, bssid, WLAN_AUTH_SAE,
                            auth_transaction, resp,
                            data ? wpabuf_head(data) : (u8 *) "",
                            data ? wpabuf_len(data) : 0);
    wpabuf_free(group_copy);
}

/*
 * Locate an H2E anti-clogging token without constructing the peer EC point.
 * The scalar and element have fixed sizes once the group has been selected;
 * optional data following them is encoded as IEs. This is intentionally a
 * structural pre-parse only; sae_parse_commit() remains the authoritative
 * protocol parser after a valid comeback token has been verified.
 *
 * Returns 1 when a token container is found, 0 when absent, and -1 when the
 * fixed body or trailing IE stream is malformed.
 */
static int sae_h2e_find_token_fast(struct sae_data *sae,
                                   const u8 *buf, size_t len,
                                   const u8 **token, size_t *token_len)
{
    const u8 *pos, *end;
    size_t scalar_elem_len;

    *token = NULL;
    *token_len = 0;

    if (!sae || !sae->tmp || !buf || len < 2) {
        return -1;
    }

    scalar_elem_len = (sae->tmp->ec ? 3 : 2) * sae->tmp->prime_len;
    if (scalar_elem_len > len - 2) {
        return -1;
    }

    pos = buf + 2 + scalar_elem_len;
    end = buf + len;

    while (pos < end) {
        size_t ie_len;

        if ((size_t)(end - pos) < 2) {
            return -1;
        }
        ie_len = pos[1];
        if (ie_len > (size_t)(end - pos - 2)) {
            return -1;
        }

        if (pos[0] == WLAN_EID_EXTENSION && ie_len >= 1 &&
                pos[2] == WLAN_EID_EXT_ANTI_CLOGGING_TOKEN) {
            if (ie_len == 1) {
                return -1;
            }
            *token = pos + 3;
            *token_len = ie_len - 1;
            return 1;
        }

        pos += 2 + ie_len;
    }

    return 0;
}

/*
 * Legacy hunt-and-peck carries the anti-clogging token immediately after the
 * group and before the fixed scalar/element body. This mirrors
 * sae_parse_commit_token(), but lets us authenticate the token before creating
 * the peer EC point.
 */
static int sae_hnp_find_token_fast(struct sae_data *sae,
                                   const u8 *buf, size_t len,
                                   const u8 **token, size_t *token_len)
{
    size_t scalar_elem_len, body_len;

    *token = NULL;
    *token_len = 0;

    if (!sae || !sae->tmp || !buf || len < 2) {
        return -1;
    }

    scalar_elem_len = (sae->tmp->ec ? 3 : 2) * sae->tmp->prime_len;
    body_len = len - 2;
    if (body_len < scalar_elem_len) {
        return -1;
    }
    if (body_len == scalar_elem_len) {
        return 0;
    }
    if (body_len - scalar_elem_len < SHA256_MAC_LEN) {
        return 0;
    }

    *token = buf + 2;
    *token_len = body_len - scalar_elem_len;
    return 1;
}

/*
 * check_comeback_token() clears the pending token on success. Check the MAC
 * early without using up the token: only the Wi-Fi task can access this table
 * and no wpa_cb or SAE completion handler can interleave with this callback.
 * A validated peer Commit consumes its token after worker EC validation.
 */
static int wpa3_sae_verify_comeback_token(struct hostapd_data *hapd,
                                          const u8 *addr, const u8 *token,
                                          size_t token_len)
{
    u8 hash[SHA256_MAC_LEN];
    u8 idx;
    u16 pending;
    int res;

    if (!token || token_len != SHA256_MAC_LEN ||
            hmac_sha256(hapd->comeback_key, COMEBACK_KEY_SIZE,
                        addr, ETH_ALEN, hash) < 0) {
        return -1;
    }
    idx = hash[0];
    forced_memzero(hash, sizeof(hash));
    pending = hapd->comeback_pending_idx[idx];
    res = check_comeback_token(hapd->comeback_key,
                               hapd->comeback_pending_idx,
                               addr, token, token_len);
    hapd->comeback_pending_idx[idx] = pending;
    return res;
}

/*
 * Phase 1 (Wi-Fi task): parse and validate a received SAE Commit and decide
 * whether the heavy public-key crypto needs to run.
 *
 * On return, *offload is true only when the commit passed all checks and the
 * expensive math (PWE/own-commit derivation and/or shared-key derivation) must
 * be performed; the caller is then responsible for running that crypto (on the
 * SAE crypto worker) and calling wpa3_sae_handle_commit_post(). *need_prepare
 * and *need_process indicate which heavy primitives are required, mirroring
 * what esp_sae_sm_step() would call for the current state.
 *
 * When *offload is false, any required reply (error or anti-clogging token)
 * has already been sent, and a non-SUCCESS return value indicates the STA
 * should be removed/deauthenticated.
 */
static u16 wpa3_sae_handle_commit_pre(struct hostapd_data *hapd, struct sta_info *sta,
                                      u8 *buf, size_t len, u8 *bssid, u16 status,
                                      int *allow_reuse, bool *offload,
                                      bool *need_prepare, bool *need_process,
                                      size_t *validated_token_offset,
                                      size_t *validated_token_len)
{
    u16 resp = WLAN_STATUS_SUCCESS;
    struct wpabuf *data = NULL;
    int *groups = hapd->conf->sae_groups;
    int default_group[] = ESP_SUPPORTED_GROUPS_INIT;
    const u8 *pos, *end;
    const u8 *token = NULL;
    size_t token_len = 0;
    bool token_preverified = false;
    const u8 *fast_token = NULL;
    size_t fast_token_len = 0;

    *validated_token_offset = 0;
    *validated_token_len = 0;
    *allow_reuse = 0;
    *offload = false;
    *need_prepare = false;
    *need_process = false;

    if (!groups) {
        groups = default_group;
    }

    if (!sta->sae) {
        if (!esp_sae_status_success(hapd, status)) {
            wpa_printf(MSG_DEBUG, "SAE: Unexpected Status Code %u", status);
            resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
            goto reply;
        }
        sta->sae = os_zalloc(sizeof(*sta->sae));
        if (!sta->sae) {
            resp = WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
            goto reply;
        }
        esp_sae_set_state(sta, SAE_NOTHING, "Init");
        sta->sae->sync = 0;
    }

    if (!esp_sae_status_success(hapd, status)) {
        resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
        goto remove;
    }

    /*
     * Reauthentication must not mutate the context that protects the current
     * association. Park the accepted context and run the new exchange in a
     * fresh candidate. The accepted PMK remains available to the WPA state
     * machine until the candidate reaches SAE_ACCEPTED.
     */
    if (sta->sae->state == SAE_ACCEPTED && !sta->sae_accepted) {
        struct sae_data *candidate = os_zalloc(sizeof(*candidate));

        if (!candidate) {
            resp = WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
            goto reply;
        }

        sta->sae_accepted = sta->sae;
        sta->sae = candidate;
        esp_sae_set_state(sta, SAE_NOTHING, "Start isolated reauthentication");
        sta->sae->sync = 0;
    }

    if (sta->sae->state == SAE_COMMITTED) {
        /* This is needed in the infrastructure BSS case to address a
         * sequence where a STA entry may remain in hostapd across two
         * attempts to do SAE authentication by the same STA. The second
         * attempt may end up trying to use a different group and that would
         * not be allowed if we remain in Committed state with the previously
         * set parameters. */
        pos = buf;
        end = buf + len;
        if ((size_t)(end - pos) >= sizeof(le16) &&
                sae_group_allowed(sta->sae, groups, WPA_GET_LE16(pos)) ==
                WLAN_STATUS_SUCCESS) {
            /* Do not waste resources deriving the same PWE again since the
             * same group is reused. */
            esp_sae_set_state(sta, SAE_NOTHING, "Allow previous PWE to be reused");
            *allow_reuse = 1;
        } else {
            esp_sae_set_state(sta, SAE_NOTHING,
                              "Clear existing state to allow restart");
            sae_clear_data(sta->sae);
        }
    }

    /*
     * Under anti-clogging pressure, validate the comeback token before
     * sae_parse_commit() constructs and validates the peer EC point. H2E uses
     * a trailing token-container IE; hunt-and-peck carries a raw token before
     * the fixed scalar/element body.
     */
    if (!*allow_reuse && esp_sae_use_anti_clogging(hapd)) {
        int token_state;
        bool h2e = status == WLAN_STATUS_SAE_HASH_TO_ELEMENT;

        if (!buf || len < sizeof(le16)) {
            resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
            goto reply;
        }

        resp = sae_group_allowed(sta->sae, groups, WPA_GET_LE16(buf));
        if (resp != WLAN_STATUS_SUCCESS) {
            goto reply;
        }

        if (h2e) {
            token_state = sae_h2e_find_token_fast(sta->sae, buf, len,
                                                  &token, &token_len);
        } else {
            token_state = sae_hnp_find_token_fast(sta->sae, buf, len,
                                                  &token, &token_len);
        }
        if (token_state < 0) {
            resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
            goto reply;
        }

        if (token_state == 0) {
            data = auth_build_token_req(&hapd->last_comeback_key_update,
                                        hapd->comeback_key,
                                        &hapd->comeback_idx,
                                        hapd->comeback_pending_idx,
                                        sizeof(hapd->comeback_pending_idx),
                                        sta->sae->group, sta->addr, h2e);
            if (!data) {
                resp = WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
                goto reply;
            }
            resp = WLAN_STATUS_ANTI_CLOGGING_TOKEN_REQ;
            goto reply;
        }

        if (wpa3_sae_verify_comeback_token(hapd, sta->addr,
                                           token, token_len) < 0) {
            wpa_printf(MSG_DEBUG,
                       "SAE: reject Commit with invalid comeback token before EC parsing");
            resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
            goto remove;
        }

        /*
         * The full parser must identify exactly this token. The one-time
         * pending slot is deliberately not invalidated yet.
         */
        token_preverified = true;
        fast_token = token;
        fast_token_len = token_len;
    }

    /*
     * Select/validate the finite cyclic group before setting the deferred
     * parser flag. sae_set_group() calls sae_clear_data() and clears the
     * entire sae_data object, including defer_commit_element_ecc.
     *
     * Without this ordering, a first SAE Commit that does not require an
     * anti-clogging token silently loses deferred validation, leaving a
     * zero-length peer point for the worker and rejecting valid clients.
     */
    if (!buf || len < sizeof(le16)) {
        resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
        goto reply;
    }
    resp = sae_group_allowed(sta->sae, groups, WPA_GET_LE16(buf));
    if (resp != WLAN_STATUS_SUCCESS) {
        goto reply;
    }

    /*
     * Parse the scalar, coordinate bounds, and optional IEs on the Wi-Fi
     * task, but leave peer EC point instantiation and curve validation to
     * the detached worker. Full reflection checking is also done there.
     */
    sta->sae->defer_commit_element_ecc = 1;
    resp = sae_parse_commit(sta->sae, buf, len, &token, &token_len,
                            groups,
                            status == WLAN_STATUS_SAE_HASH_TO_ELEMENT);
    sta->sae->defer_commit_element_ecc = 0;
    if (resp == SAE_SILENTLY_DISCARD) {
        wpa_printf(MSG_DEBUG,
                   "SAE: Drop commit message from " MACSTR
                   " due to reflection attack", MAC2STR(sta->addr));
        resp = WLAN_STATUS_SUCCESS;
        goto remove;
    }

    if (resp == WLAN_STATUS_UNKNOWN_PASSWORD_IDENTIFIER) {
        esp_sae_set_state(sta, SAE_NOTHING, "Unknown Password Identifier");
        goto remove;
    }

    /*
     * A fresh candidate no longer carries peer_commit_scalar_accepted from
     * the active association, so preserve the reflection/replay check across
     * the accepted/candidate split explicitly.
     */
    if (resp == WLAN_STATUS_SUCCESS && sta->sae_accepted &&
            sta->sae_accepted->group == sta->sae->group &&
            sta->sae_accepted->peer_commit_scalar_accepted &&
            sta->sae->peer_commit_scalar &&
            crypto_bignum_cmp(sta->sae_accepted->peer_commit_scalar_accepted,
                              sta->sae->peer_commit_scalar) == 0) {
        wpa_printf(MSG_DEBUG,
                   "SAE: silently discard reauthentication that reuses the accepted peer scalar");
        resp = WLAN_STATUS_SUCCESS;
        goto remove;
    }

    if (token_preverified &&
            (token != fast_token || token_len != fast_token_len)) {
        wpa_printf(MSG_DEBUG, "SAE: fast and full token parsers disagree");
        resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
        goto remove;
    }
    if (token && !token_preverified &&
            wpa3_sae_verify_comeback_token(hapd, sta->addr,
                                           token, token_len) < 0) {
        wpa_printf(MSG_DEBUG, "SAE: Drop commit message with incorrect token "
                   "from " MACSTR, MAC2STR(sta->addr));
        resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
        goto remove;
    }

    if (esp_sae_check_rejected_groups(hapd, sta->sae)) {
        resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
        goto reply;
    }

    if (resp != WLAN_STATUS_SUCCESS) {
        goto reply;
    }

    if (!token && esp_sae_use_anti_clogging(hapd) && !*allow_reuse) {
        int h2e = 0;

        wpa_printf(MSG_DEBUG, "SAE: Request anti-clogging token from " MACSTR,
                   MAC2STR(sta->addr));
        if (sta->sae->tmp) {
            h2e = sta->sae->h2e;
        }
        if (status == WLAN_STATUS_SAE_HASH_TO_ELEMENT) {
            h2e = 1;
        }
        data = auth_build_token_req(&hapd->last_comeback_key_update,
                                    hapd->comeback_key, &hapd->comeback_idx,
                                    hapd->comeback_pending_idx,
                                    sizeof(hapd->comeback_pending_idx),
                                    sta->sae->group, sta->addr, h2e);
        if (!data) {
            resp = WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
            goto reply;
        }
        resp = WLAN_STATUS_ANTI_CLOGGING_TOKEN_REQ;
        goto reply;
    }

    /* Remember the token offset in the copied Commit, not a borrowed pointer.
     * Worker failure / rejected peer EC point leaves the token reusable. */
    if (token) {
        *validated_token_offset = (size_t)(token - buf);
        *validated_token_len = token_len;
    }

    /* All checks passed: the heavy commit crypto must run now. After the
     * SAE_COMMITTED reuse handling above, the only states reaching this point
     * are SAE_NOTHING, SAE_CONFIRMED and SAE_ACCEPTED. */
    *need_process = true;
    if (sta->sae->state == SAE_NOTHING) {
        *need_prepare = !*allow_reuse;
    } else {
        *need_prepare = true;    /* CONFIRMED / ACCEPTED re-authentication */
    }
    *offload = true;
    return WLAN_STATUS_SUCCESS;

reply:
    wpa3_sae_send_auth_reply_tail(hapd, sta, buf, len, bssid, 1, resp, data);
remove:
    wpabuf_free(data);
    return resp;
}

/*
 * Phase 3 (Wi-Fi task): run the SAE state machine for a received Commit after
 * the heavy crypto has been computed. Explicit continuation flags tell
 * esp_sae_sm_step() which prepare/process primitives were already completed by
 * the worker, then the resulting Commit/Confirm frames or error reply are emitted.
 */
static u16 wpa3_sae_handle_commit_post(struct hostapd_data *hapd, struct sta_info *sta,
                                       u8 *buf, size_t len, u8 *bssid, u16 status,
                                       int allow_reuse, bool prepared_by_worker,
                                       bool processed_by_worker)
{
    int sta_removed = 0;
    u16 resp;

    resp = esp_sae_sm_step(hapd, sta, bssid, 1, status, allow_reuse,
                           prepared_by_worker, processed_by_worker, &sta_removed);

    if (!sta_removed) {
        wpa3_sae_send_auth_reply_tail(hapd, sta, buf, len, bssid, 1, resp, NULL);
    }
    return resp;
}

static int wpa3_sae_queue_auth(struct hostapd_data *hapd,
                               u8 *buf, size_t len, u8 *bssid, u16 status, u32 auth_transaction)
{
    struct hostapd_sae_commit_queue *q, *q2;
    unsigned int queue_len;

    if (!hapd || !buf || !bssid || auth_transaction != SAE_MSG_COMMIT) {
        wpa_printf(MSG_ERROR, "SAE: invalid queued authentication message");
        return -1;
    }

    if (len > 2048) {
        wpa_printf(MSG_ERROR, "SAE: Commit length too large: %zu", len);
        return -1;
    }

    queue_len = dl_list_len(&hapd->sae_commit_queue);

    /*
     * A retry from the same STA should replace the older queued Commit even
     * when the queue is otherwise full. Check this before enforcing capacity
     * so stale work cannot block the peer's latest attempt.
     */
    dl_list_for_each(q2, &hapd->sae_commit_queue,
                     struct hostapd_sae_commit_queue, list) {
        if (os_memcmp(bssid, q2->bssid, ETH_ALEN) == 0 &&
                auth_transaction == q2->auth_transaction) {
            q = os_zalloc(sizeof(*q) + len);
            if (!q) {
                return -1;
            }
            q->len = len;
            os_memcpy(q->msg, buf, len);
            os_memcpy(q->bssid, bssid, ETH_ALEN);
            q->auth_transaction = auth_transaction;
            q->status = status;

            wpa_printf(MSG_DEBUG,
                       "SAE: Replace queued message from same STA with same transaction number");
            dl_list_add(&q2->list, &q->list);
            dl_list_del(&q2->list);
            os_free(q2);
            return 0;
        }
    }

    if (queue_len >= hapd->conf->max_num_sta) {
        wpa_printf(MSG_DEBUG,
                   "SAE: No more room in message queue - drop the new frame from "
                   MACSTR, MAC2STR(bssid));
        return 0;
    }

    wpa_printf(MSG_DEBUG, "SAE: Queue Authentication message from "
               MACSTR " for processing (queue_len %u)", MAC2STR(bssid),
               queue_len);
    q = os_zalloc(sizeof(*q) + len);
    if (!q) {
        return -1;
    }

    q->len = len;
    os_memcpy(q->msg, buf, len);
    os_memcpy(q->bssid, bssid, ETH_ALEN);
    q->auth_transaction = auth_transaction;
    q->status = status;

    /* No pending identical entry, so add to the end of the queue */
    dl_list_add_tail(&hapd->sae_commit_queue, &q->list);
    return 0;
}

#endif /* SoftAP SAE */

static inline bool sae_worker_active(void)
{
    return atomic_load_explicit(&g_sae_active, memory_order_acquire);
}

static inline void sae_worker_set_active(bool active)
{
    atomic_store_explicit(&g_sae_active, active, memory_order_release);
}

static bool sae_worker_stopping(const struct sae_crypto_worker *worker)
{
    return atomic_load_explicit(&worker->stop_requested, memory_order_acquire);
}

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
static void wpa3_sae_process_commit_queue(void *eloop_ctx, void *user_ctx);
#endif
static void wpa3_sae_crypto_done(void);
static void wpa3_sae_crypto_done_eloop(void *eloop_ctx, void *user_ctx);
static int wpa3_sae_crypto_done_ipc(void *arg);
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
static void wpa3_sae_abort_attempt(struct hostapd_data *hapd,
                                   struct sta_info *sta, bool sta_created);
static void wpa3_sae_drop_pending_commits_for_peer(struct hostapd_data *hapd,
                                                   const u8 *peer);
#endif

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
/*
 * A single received Commit may be expensive to validate on the Wi-Fi task.
 * Process at most one per scheduled callback so a queued flood cannot turn
 * into a single unbounded Wi-Fi-task stall.
 */
#define WPA3_SAE_COMMITS_PER_DRAIN 1
/* A positive timeout is essential: eloop_run() dispatches all *expired*
 * timers in one Wi-Fi IPC call. Zero-delay requeue would defeat slicing. */
#define WPA3_SAE_DRAIN_YIELD_US 1000
static bool s_in_commit_drain = false;

/* Bound half-open SAE sessions, including peers that never send Confirm. */
static void wpa3_sae_pending_timeout(void *eloop_ctx, void *timeout_ctx)
{
    struct hostapd_data *hapd = eloop_ctx;
    struct sta_info *sta = timeout_ctx;

    /* STA removal cancels this timeout on the Wi-Fi task. */
    if (!hapd || !sta || ap_get_sta(hapd, sta->addr) != sta) {
        return;
    }
    if (sta->sae && sta->sae->state == SAE_ACCEPTED &&
            !sta->sae_accepted) {
        return;
    }

    wpa_printf(MSG_INFO, "SAE: expiring unfinished authentication for " MACSTR,
               MAC2STR(sta->addr));
    /*
     * A Commit held in the worker-capacity backlog belongs to this same
     * authentication deadline. Drop it before releasing the station so it
     * cannot recreate the peer from a stale frame when capacity returns.
     */
    wpa3_sae_drop_pending_commits_for_peer(hapd, sta->addr);
    if (sta->crypto_busy) {
        /* Invalidate the detached job; it will be freed on completion. */
        sta->crypto_busy = false;
        sta->crypto_gen = ++g_sae_gen_counter;
    }
    wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
}

void wpa3_hostap_auth_cancel_pending_timeout(struct hostapd_data *hapd,
                                             struct sta_info *sta)
{
    eloop_cancel_timeout(wpa3_sae_pending_timeout, hapd, sta);
}

static bool wpa3_sae_arm_pending_timeout(struct hostapd_data *hapd,
                                         struct sta_info *sta)
{
    if (eloop_is_timeout_registered(wpa3_sae_pending_timeout, hapd, sta)) {
        return true; /* Retransmissions must not extend the deadline. */
    }
    return eloop_register_timeout(WPA3_HOSTAP_SAE_PENDING_TIMEOUT_SEC, 0,
                                  wpa3_sae_pending_timeout, hapd, sta) == 0;
}

/* An eloop allocation failure must never cause synchronous EC parsing on
 * the Wi-Fi task. Discard pending frames; callers report failure to the driver. */
static void wpa3_sae_drop_pending_commits(void)
{
    struct hostapd_data *hapd = g_sae_hapd;
    struct hostapd_sae_commit_queue *q, *tmp;

    if (!hapd) {
        return;
    }
    dl_list_for_each_safe(q, tmp, &hapd->sae_commit_queue,
                          struct hostapd_sae_commit_queue, list) {
        dl_list_del(&q->list);
        os_free(q);
    }
}

static void wpa3_sae_drop_pending_commits_for_peer(struct hostapd_data *hapd,
                                                   const u8 *peer)
{
    struct hostapd_sae_commit_queue *q, *tmp;

    if (!hapd || !peer) {
        return;
    }
    dl_list_for_each_safe(q, tmp, &hapd->sae_commit_queue,
                          struct hostapd_sae_commit_queue, list) {
        if (os_memcmp(q->bssid, peer, ETH_ALEN) != 0) {
            continue;
        }
        dl_list_del(&q->list);
        os_free(q);
    }
}

/* Schedule a Phase 1 drain pass on the Wi-Fi task (idempotent). */
static bool wpa3_sae_schedule_commit_drain(void)
{
    if (s_in_commit_drain ||
            eloop_is_timeout_registered(wpa3_sae_process_commit_queue,
                                        NULL, NULL)) {
        return true;
    }
    if (eloop_register_timeout(0, 0, wpa3_sae_process_commit_queue,
                               NULL, NULL) == 0) {
        return true;
    }
    wpa_printf(MSG_ERROR, "SAE: cannot schedule Commit drain");
    wpa3_sae_drop_pending_commits();
    return false;
}
#endif

static int wpa3_sae_schedule_crypto_done(struct sae_crypto_worker *worker)
{
    wifi_ipc_config_t cfg = {
        .fn = wpa3_sae_crypto_done_ipc,
        .arg = NULL,
        .arg_size = 0,
    };

    /*
     * Use the Wi-Fi driver's fixed IPC path instead of allocating an eloop
     * timeout. Never spin here: the worker periodically retries while the done
     * queue is non-empty, so even the final completion cannot be stranded by
     * transient IPC queue pressure.
     */
    if (sae_worker_stopping(worker)) {
        return -1;
    }
    return esp_wifi_ipc_internal(&cfg, false) == 0 ? 0 : -1;
}

static void crypto_job_free(void *job_ptr)
{
    struct crypto_job_hdr *hdr = job_ptr;
    if (!hdr) {
        return;
    }
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    if (hdr->type == CRYPTO_JOB_SAE) {
        struct sae_crypto_job *job = (struct sae_crypto_job *)hdr;
        if (job->sae) {
            sae_clear_data(job->sae);
            os_free(job->sae);
        }
        /* Wipe the copied plaintext password in the variable-length tail,
         * plus the complete job object, on every release path. */
        size_t allocation_len = sizeof(*job) + job->len + job->password_len;
        forced_memzero(job, allocation_len);
        os_free(job);
        return;
    }
#endif
#ifdef CONFIG_OWE_SOFTAP
    if (hdr->type == CRYPTO_JOB_OWE) {
        esp_owe_job_free((struct owe_crypto_job *)hdr);
    }
#endif
}

static void sae_worker_release(struct sae_crypto_worker *worker)
{
    if (atomic_fetch_sub_explicit(&worker->refs, 1, memory_order_acq_rel) != 1) {
        return;
    }
    if (worker->done) {
        void *job;
        while (xQueueReceive(worker->done, &job, 0) == pdTRUE) {
            crypto_job_free(job);
        }
        vQueueDelete(worker->done);
    }
    if (worker->jobs) {
        vQueueDelete(worker->jobs);
    }
    if (worker->exited) {
        vSemaphoreDelete(worker->exited);
    }
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    sae_deinit_pt(worker->retired_pt);
#endif
#ifdef CONFIG_OWE_SOFTAP
    esp_owe_key_stop(worker->owe);
#endif
    os_free(worker);
}

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
static bool sae_reauth_abort(struct hostapd_data *hapd, struct sta_info *sta)
{
    struct sae_data *candidate;

    if (!sta || !sta->sae_accepted) {
        return false;
    }

    candidate = sta->sae;
    sta->sae = sta->sae_accepted;
    sta->sae_accepted = NULL;

    if (candidate) {
        sae_clear_data(candidate);
        os_free(candidate);
    }

    if (sta->sae_data) {
        wpabuf_free(sta->sae_data);
        sta->sae_data = NULL;
    }

    /* The PMKSA cache was not modified by this candidate. The old entry
     * remains valid until the driver accepts the new authentication. */
    /* The reauthentication candidate is gone; do not expire the accepted
     * association because of its abandoned Confirm deadline. */
    wpa3_hostap_auth_cancel_pending_timeout(hapd, sta);

    wpa_printf(MSG_DEBUG, "SAE: restored accepted context for " MACSTR,
               MAC2STR(sta->addr));
    return true;
}

static void sae_reauth_commit(struct sta_info *sta)
{
    if (!sta || !sta->sae_accepted) {
        return;
    }

    sae_clear_data(sta->sae_accepted);
    os_free(sta->sae_accepted);
    sta->sae_accepted = NULL;
}

/*
 * Phase 2 (SAE crypto worker only): validate the peer EC point before any
 * shared-secret operation. This function owns the deferred point and leaves
 * no unvalidated value reachable on failure. Reflection remains a silent
 * discard even though point comparison now occurs after initial parsing.
 */
static int sae_validate_deferred_commit_element(struct sae_data *sae)
{
    struct sae_temporary_data *tmp;
    struct crypto_ec_point *point;
    size_t point_len;
    int result = 0;

    if (!sae || !sae->tmp) {
        return -1;
    }
    tmp = sae->tmp;
    point_len = tmp->deferred_ecc_point_len;
    /*
     * Every SoftAP ECC Commit sent to this worker must carry freshly parsed
     * coordinates. Never fall back to an older peer point if the deferred
     * buffer was unexpectedly absent.
     */
    if (!point_len) {
        return tmp->ec ? -1 : 0;
    }

    if (!tmp->ec || !tmp->prime_len ||
            point_len != 2 * (size_t)tmp->prime_len ||
            point_len > sizeof(tmp->deferred_ecc_point)) {
        result = -1;
        goto done;
    }

    point = crypto_ec_point_from_bin(tmp->ec, tmp->deferred_ecc_point);
    if (!point) {
        goto invalid;
    }
    if (!crypto_ec_point_is_on_curve(tmp->ec, point)) {
        crypto_ec_point_deinit(point, 0);
        goto invalid;
    }

    crypto_ec_point_deinit(tmp->peer_commit_element_ecc, 0);
    tmp->peer_commit_element_ecc = point;

    if (tmp->own_commit_scalar && tmp->own_commit_element_ecc &&
            sae->peer_commit_scalar &&
            crypto_bignum_cmp(tmp->own_commit_scalar,
                              sae->peer_commit_scalar) == 0 &&
            crypto_ec_point_cmp(tmp->ec, tmp->own_commit_element_ecc,
                                tmp->peer_commit_element_ecc) == 0) {
        result = -2; /* Reflection: silently discard. */
    }
    goto done;

invalid:
    wpa_printf(MSG_DEBUG, "SAE: deferred peer EC point invalid");
    result = -1;
done:
    forced_memzero(tmp->deferred_ecc_point,
                   sizeof(tmp->deferred_ecc_point));
    tmp->deferred_ecc_point_len = 0;
    return result;
}

/* Deauthenticate the peer on a hard SAE failure (matches the legacy path). */
static void wpa3_sae_handle_commit_result(struct hostapd_data *hapd,
                                          const u8 *peer, u16 resp)
{
    uint16_t aid = 0;

    (void) hapd;
    if (resp == WLAN_STATUS_SUCCESS ||
            resp == WLAN_STATUS_ANTI_CLOGGING_TOKEN_REQ) {
        return;
    }
    /*
     * A driver query error is NOT proof that a station is unassociated.
     * In particular, keep the pre-existing WPA2 connection after a failed
     * SAE candidate, even during transient driver/teardown failures.
     */
    if (esp_wifi_ap_get_sta_aid(peer, &aid) == ESP_OK && aid == 0) {
        esp_wifi_ap_deauth_internal((u8 *) peer, WLAN_REASON_PREV_AUTH_NOT_VALID);
    }
}

static void wpa3_sae_abort_attempt(struct hostapd_data *hapd,
                                   struct sta_info *sta,
                                   bool sta_created)
{
    if (!sta) {
        return;
    }

    /*
     * Reauthentication failures must leave the current association intact.
     * Fresh, unauthenticated STA entries created only for this exchange are
     * discarded immediately so malformed/token-request traffic cannot fill
     * the station table.
     */
    if (sae_reauth_abort(hapd, sta)) {
        return;
    }
    if (sta->sae_preserve_legacy_assoc ||
            (sta->wpa_sm && sta->auth_alg != WLAN_AUTH_SAE)) {
        /*
         * Keep a previously existing WPA2 state machine even if the driver
         * AID lookup failed and we could not set the preservation flag.
         * Failure to query association state is never permission to discard
         * the old session. Candidate PMKSA has not been installed.
         */
        wpa3_hostap_auth_cancel_pending_timeout(hapd, sta);
        if (sta->sae) {
            sae_clear_data(sta->sae);
            os_free(sta->sae);
            sta->sae = NULL;
        }
        wpabuf_free(sta->sae_data);
        sta->sae_data = NULL;
        if (sta->sae_preserve_legacy_assoc) {
            sta->auth_alg = sta->sae_previous_auth_alg;
        }
        sta->sae_preserve_legacy_assoc = false;
        return;
    }
    /*
     * Once this attempt reached SAE_ACCEPTED, sae_accept_sta() has already
     * marked the STA authenticated. If sending the final Confirm or notifying
     * the driver then fails, there is no accepted association to preserve here:
     * SAE reauthentication was handled by sae_reauth_abort() above and legacy
     * WPA associations were handled by the preservation branch above. Match
     * the legacy failure behavior and remove the unusable STA even when its
     * table entry predated this SAE attempt.
     */
    if (sta_created || (sta->sae && sta->sae->state == SAE_ACCEPTED)) {
        ap_free_sta(hapd, sta);
        return;
    }

    /*
     * The STA may predate the rejected Commit. Do not leave a partly parsed
     * SAE context (possibly with a deferred, never-validated peer point)
     * reachable by a subsequent Confirm or retransmission.
     */
    wpa3_hostap_auth_cancel_pending_timeout(hapd, sta);
    if (sta->sae) {
        sae_clear_data(sta->sae);
        os_free(sta->sae);
        sta->sae = NULL;
    }
    wpabuf_free(sta->sae_data);
    sta->sae_data = NULL;
}

/*
 * Called only after a replacement WPS/PSK association has been committed.
 * Keep failure paths untouched: a rejected replacement must retain the
 * accepted SAE context and PMK. All callers and completion paths run on the
 * Wi-Fi task, so no separate lock is needed.
 */
void wpa3_hostap_auth_retire_sae(struct hostapd_data *hapd, struct sta_info *sta)
{
    if (!hapd || !sta ||
            (!sta->sae && !sta->sae_accepted && !sta->sae_data &&
             !sta->crypto_busy && !sta->sae_preserve_legacy_assoc &&
             sta->auth_alg != WLAN_AUTH_SAE)) {
        return;
    }

    /*
     * A WPA2-only AP never initialized the SAE worker/commit list, even
     * though SoftAP SAE support is compiled in. Only inspect that queue
     * when this hostap instance owns the running or stopping worker.
     */
    if (g_sae_hapd == hapd) {
        wpa3_sae_drop_pending_commits_for_peer(hapd, sta->addr);
        wpa3_hostap_auth_cancel_pending_timeout(hapd, sta);
    }

    if (sta->crypto_busy) {
        /* The worker owns the detached SAE context. Its eventual completion
         * will see a stale generation and release it, not touch this STA. */
        sta->crypto_busy = false;
        sta->crypto_gen = ++g_sae_gen_counter;
    }
    if (sta->sae) {
        sae_clear_data(sta->sae);
        os_free(sta->sae);
        sta->sae = NULL;
    }
    if (sta->sae_accepted) {
        sae_clear_data(sta->sae_accepted);
        os_free(sta->sae_accepted);
        sta->sae_accepted = NULL;
    }
    wpabuf_free(sta->sae_data);
    sta->sae_data = NULL;
    sta->auth_alg = WLAN_AUTH_OPEN;
    sta->sae_preserve_legacy_assoc = false;
    sta->sae_attempt_sta_created = false;
}

static int wpa3_sae_post_job(struct sae_crypto_job *job)
{
    wpa3_hostap_auth_event_t evt;
    int ret = ESP_FAIL;

    if (sae_worker_active() && g_sae_worker) {
        evt.id = SIG_SAE_CRYPTO_JOB;
        evt.data = (uintptr_t) job;
        if (xQueueSend(g_sae_worker->jobs, &evt, 0) == pdPASS) {
            ret = ESP_OK;
        }
    }
    return ret;
}

static void sae_crypto_job_run(struct sae_crypto_job *job)
{
    job->result = 0;

    /*
     * Never derive the SAE shared secret with an unchecked peer point.
     * Invalid points are handled as ordinary authentication failure;
     * reflection (-2) must remain a silent discard.
     */
    job->result = sae_validate_deferred_commit_element(job->sae);
    if (job->result < 0) {
        return;
    }

    if (job->need_prepare) {
        int ret;

        if (job->use_pt) {
            ret = sae_prepare_commit_pt(job->sae, job->pt, job->own_addr,
                                        job->peer_addr, NULL, NULL);
        } else {
            ret = sae_prepare_commit(job->own_addr, job->peer_addr,
                                     job->password, job->password_len,
                                     job->sae);
        }
        if (ret < 0) {
            wpa_printf(MSG_ERROR, "SAE: offload prepare_commit failed");
            job->result = -1;
            return;
        }
    }

    if (job->need_process) {
        if (sae_process_commit(job->sae) < 0) {
            wpa_printf(MSG_ERROR, "SAE: offload process_commit failed");
            job->result = -1;
            return;
        }
    }
}

#endif /* CONFIG_SAE */

#ifdef CONFIG_OWE_SOFTAP
int esp_owe_post_job(struct owe_crypto_job *job)
{
    if (!g_sae_worker || !g_sae_worker->owe || !sae_worker_active() ||
            atomic_load_explicit(&g_sae_jobs_in_flight, memory_order_relaxed) >=
            WPA3_HOSTAP_SAE_DONE_QUEUE_DEPTH) {
        return -1;
    }
    wpa3_hostap_auth_event_t evt = {
        .id = SIG_OWE_CRYPTO_JOB,
        .data = (uintptr_t)job,
    };
    atomic_fetch_add_explicit(&g_sae_jobs_in_flight, 1, memory_order_relaxed);
    if (xQueueSend(g_sae_worker->jobs, &evt, 0) != pdPASS) {
        atomic_fetch_sub_explicit(&g_sae_jobs_in_flight, 1, memory_order_relaxed);
        return -1;
    }
    return 0;
}

static void owe_complete(struct hostapd_data *hapd, struct owe_crypto_job *job,
                         bool run_handshake)
{
    atomic_fetch_sub_explicit(&g_sae_jobs_in_flight, 1, memory_order_relaxed);
    if (!run_handshake && sae_worker_active()) {
        /* A continuation allocation failure is not AP shutdown. Fail the
         * pending association rather than leaving it waiting indefinitely. */
        job->result = -1;
        run_handshake = true;
    }
    esp_owe_job_complete(hapd, job, run_handshake);
    esp_owe_job_free(job);
}
#endif

static void crypto_job_deliver_done(struct sae_crypto_worker *worker,
                                    void *job, const char *proto)
{
    if (sae_worker_stopping(worker)) {
        crypto_job_free(job);
        return;
    }
    /* Never waits: a job leaves the in-flight count only when the Wi-Fi task
     * takes it off this queue, and no job is posted once that count reaches
     * the queue depth. If completions stall, posting stops instead. */
    if (xQueueSend(worker->done, &job, 0) != pdPASS) {
        wpa_printf(MSG_ERROR, "%s: failed to deliver completed job", proto);
        crypto_job_free(job);
        return;
    }
    (void) wpa3_sae_schedule_crypto_done(worker);
}

static void esp_sae_crypto_task(void *pvParameters)
{
    struct sae_crypto_worker *worker = pvParameters;
    wpa3_hostap_auth_event_t evt;

    while (!sae_worker_stopping(worker)) {
#ifdef CONFIG_OWE_SOFTAP
        if (worker->owe && esp_owe_worker_poll(worker->owe)) {
            (void)wpa3_sae_schedule_crypto_done(worker);
        }
#endif
        if (xQueueReceive(worker->jobs, &evt, pdMS_TO_TICKS(100)) != pdTRUE) {
            if (!sae_worker_stopping(worker) && uxQueueMessagesWaiting(worker->done) > 0) {
                (void)wpa3_sae_schedule_crypto_done(worker);
            }
            continue;
        }
        if (sae_worker_stopping(worker)) {
            crypto_job_free((void *)(uintptr_t)evt.data);
            break;
        }
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
        if (evt.id == SIG_SAE_CRYPTO_JOB) {
            struct sae_crypto_job *job = (struct sae_crypto_job *)(uintptr_t)evt.data;
            sae_crypto_job_run(job);
            crypto_job_deliver_done(worker, job, "SAE");
        }
#endif
#ifdef CONFIG_OWE_SOFTAP
        if (evt.id == SIG_OWE_CRYPTO_JOB) {
            struct owe_crypto_job *job = (struct owe_crypto_job *)(uintptr_t)evt.data;
            esp_owe_job_run(job);
            crypto_job_deliver_done(worker, job, "OWE");
        }
#endif
    }

    while (xQueueReceive(worker->jobs, &evt, 0) == pdTRUE) {
        crypto_job_free((void *)(uintptr_t)evt.data);
    }

    xSemaphoreGive(worker->exited);
    sae_worker_release(worker);
    vTaskDelete(NULL);
}

/* ---- Phase 1: parse + offload, runs on the Wi-Fi task via eloop ---- */

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
static void wpa3_sae_process_commit_queue(void *eloop_ctx, void *user_ctx)
{
    struct hostapd_data *hapd = g_sae_hapd;
    struct hostapd_sae_commit_queue *q;
    struct sae_crypto_job *job;
    struct sta_info *sta;
    int allow_reuse = 0;
    bool offload = false, need_prepare = false, need_process = false;
    bool use_pt = false;
    bool sta_created;
    bool waiting_for_worker = false;
    const u8 *password = NULL;
    const struct sae_pt *pt = NULL;
    size_t password_len = 0;
    size_t token_offset = 0, token_len = 0;
    unsigned int processed = 0;
    u16 resp;
    u8 peer_addr[ETH_ALEN];

    if (!hapd || !sae_worker_active()) {
        return;
    }

    s_in_commit_drain = true;
    while (processed < WPA3_SAE_COMMITS_PER_DRAIN &&
            (q = dl_list_first(&hapd->sae_commit_queue,
                               struct hostapd_sae_commit_queue, list)) != NULL) {
        processed++;
        dl_list_del(&q->list);
        os_memcpy(peer_addr, q->bssid, ETH_ALEN);

        sta_created = false;
        sta = ap_get_sta(hapd, q->bssid);
        if (!sta) {
            sta = ap_sta_add(hapd, q->bssid);
            if (!sta) {
                wpa_printf(MSG_DEBUG, "SAE: ap_sta_add() failed for " MACSTR,
                           MAC2STR(q->bssid));
                esp_send_sae_auth_reply(hapd, q->bssid, q->bssid, WLAN_AUTH_SAE,
                                        q->auth_transaction,
                                        WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA,
                                        NULL, 0);
                os_free(q);
                continue;
            }
            sta_created = true;
        }

        if (!sta_created && sta->auth_alg != WLAN_AUTH_SAE &&
                !sta->sae_accepted && sta->wpa_sm &&
                !sta->sae_preserve_legacy_assoc) {
            uint16_t aid = 0;
            if (esp_wifi_ap_get_sta_aid(sta->addr, &aid) == ESP_OK &&
                    aid != 0) {
                sta->sae_previous_auth_alg = sta->auth_alg;
                sta->sae_preserve_legacy_assoc = true;
            }
        }

        if (sta->crypto_busy) {
            /* Commit crypto already in flight for this peer; drop duplicate. */
            os_free(q);
            continue;
        }

        /*
         * Preserve ownership for the lifetime of the unfinished SAE session,
         * not merely for this particular Commit frame. A retransmitted Commit
         * arrives after the transient STA already exists, so sta_created is
         * false even though timeout/failure must still release that slot.
         * Terminal success clears this flag; freeing the STA discards it.
         */
        if (sta_created) {
            sta->sae_attempt_sta_created = true;
        }

        if (atomic_load_explicit(&g_sae_jobs_in_flight,
                                 memory_order_relaxed) >=
                WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH) {
            /*
             * The Commit is now admitted into a station slot even though no
             * worker job can start yet. Arm the same authentication deadline
             * used by detached jobs before retaining it in the backlog.
             * Retries do not extend an already-running deadline.
             */
            if (!wpa3_sae_arm_pending_timeout(hapd, sta)) {
                esp_send_sae_auth_reply(hapd, sta->addr, sta->addr,
                                        WLAN_AUTH_SAE, 1,
                                        WLAN_STATUS_UNSPECIFIED_FAILURE,
                                        NULL, 0);
                wpa3_sae_abort_attempt(
                    hapd, sta, sta->sae_attempt_sta_created);
                wpa3_sae_handle_commit_result(
                    hapd, peer_addr, WLAN_STATUS_UNSPECIFIED_FAILURE);
                os_free(q);
                continue;
            }
            /*
             * The commit queue is the backlog for the fixed-size worker/done
             * queues. Do not reject a valid peer just because all worker slots
             * are temporarily occupied; put the oldest Commit back at the
             * front and resume draining when a completion arrives.
             */
            dl_list_add(&hapd->sae_commit_queue, &q->list);
            waiting_for_worker = true;
            break;
        }

        allow_reuse = 0;
        offload = false;
        need_prepare = false;
        need_process = false;
        use_pt = false;
        password = NULL;
        password_len = 0;
        token_offset = 0;
        token_len = 0;
        pt = NULL;

        if (sae_offload_drop_excess_confirmed_sync(hapd, sta)) {
            os_free(q);
            continue;
        }

        resp = wpa3_sae_handle_commit_pre(hapd, sta, q->msg, q->len, q->bssid,
                                          q->status, &allow_reuse, &offload,
                                          &need_prepare, &need_process,
                                          &token_offset, &token_len);
        if (!offload) {
            /* Any reply was already sent inside the pre stage. */
            wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
            wpa3_sae_handle_commit_result(hapd, peer_addr, resp);
            os_free(q);
            continue;
        }

        if (q->len > 2048) {
            wpa_printf(MSG_ERROR, "SAE: Commit length too large: %zu", q->len);
            esp_send_sae_auth_reply(hapd, sta->addr, sta->addr, WLAN_AUTH_SAE, 1,
                                    WLAN_STATUS_UNSPECIFIED_FAILURE, NULL, 0);
            wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
            wpa3_sae_handle_commit_result(hapd, peer_addr,
                                          WLAN_STATUS_UNSPECIFIED_FAILURE);
            os_free(q);
            continue;
        }

        if (need_prepare &&
                sae_offload_get_pwe_params(hapd, sta, q->status, &use_pt,
                                           &password, &password_len,
                                           &pt) < 0) {
            esp_send_sae_auth_reply(hapd, sta->addr, sta->addr, WLAN_AUTH_SAE, 1,
                                    WLAN_STATUS_UNSPECIFIED_FAILURE, NULL, 0);
            wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
            wpa3_sae_handle_commit_result(hapd, peer_addr,
                                          WLAN_STATUS_UNSPECIFIED_FAILURE);
            os_free(q);
            continue;
        }

        job = os_zalloc(sizeof(*job) + q->len + password_len);
        if (!job) {
            esp_send_sae_auth_reply(hapd, sta->addr, sta->addr, WLAN_AUTH_SAE, 1,
                                    WLAN_STATUS_UNSPECIFIED_FAILURE, NULL, 0);
            wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
            wpa3_sae_handle_commit_result(hapd, peer_addr,
                                          WLAN_STATUS_UNSPECIFIED_FAILURE);
            os_free(q);
            continue;
        }
        job->hdr.type = CRYPTO_JOB_SAE;
        job->len = q->len;
        os_memcpy(job->msg, q->msg, q->len);
        os_memcpy(job->peer_addr, q->bssid, ETH_ALEN);
        os_memcpy(job->own_addr, hapd->own_addr, ETH_ALEN);
        job->status = q->status;
        job->allow_reuse = allow_reuse;
        job->need_prepare = need_prepare;
        job->need_process = need_process;
        job->sta_created = sta->sae_attempt_sta_created;
        job->use_pt = use_pt;
        job->pt = pt;
        job->password_len = password_len;
        job->token_offset = token_offset;
        job->token_len = token_len;
        if (password_len) {
            job->password = job->msg + q->len;
            os_memcpy((u8 *)job->password, password, password_len);
        }

        os_free(q);

        /*
         * Detach the SAE context. From here it is owned solely by the job until
         * Phase 3. sta->sae is NULL while busy, so ap_free_sta() will not free it
         * if the STA is removed meanwhile; the completion handler frees the
         * orphaned context instead.
         */
        sta->crypto_gen = ++g_sae_gen_counter;
        if (sta->crypto_gen == 0) {
            sta->crypto_gen = ++g_sae_gen_counter;
        }
        job->generation = sta->crypto_gen;
        job->sae = sta->sae;
        sta->sae = NULL;
        sta->crypto_busy = true;

        /*
         * Start the deadline before dispatch so even a worker that stalls
         * during expensive public-key operations cannot permanently hold a
         * station slot. The timer callback invalidates any detached job.
         */
        if (!wpa3_sae_arm_pending_timeout(hapd, sta)) {
            sta->sae = job->sae;
            sta->crypto_busy = false;
            job->sae = NULL;
            crypto_job_free(job);
            esp_send_sae_auth_reply(hapd, sta->addr, sta->addr, WLAN_AUTH_SAE,
                                    1, WLAN_STATUS_UNSPECIFIED_FAILURE, NULL, 0);
            /*
             * A timer-allocation failure must not free a pre-existing STA.
             * Use the actual ownership flag, as for worker-queue failure.
             */
            wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
            wpa3_sae_handle_commit_result(hapd, peer_addr,
                                          WLAN_STATUS_UNSPECIFIED_FAILURE);
            continue;
        }

        if (wpa3_sae_post_job(job) != ESP_OK) {
            /* Could not queue the job: reattach and fail the exchange. */
            wpa3_hostap_auth_cancel_pending_timeout(hapd, sta);
            sta->sae = job->sae;
            sta->crypto_busy = false;
            job->sae = NULL;
            crypto_job_free(job);
            esp_send_sae_auth_reply(hapd, sta->addr, sta->addr, WLAN_AUTH_SAE, 1,
                                    WLAN_STATUS_UNSPECIFIED_FAILURE, NULL, 0);
            wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
            wpa3_sae_handle_commit_result(hapd, peer_addr,
                                          WLAN_STATUS_UNSPECIFIED_FAILURE);
            continue;
        }
        atomic_fetch_add_explicit(&g_sae_jobs_in_flight, 1, memory_order_relaxed);
    }
    s_in_commit_drain = false;

    if (!waiting_for_worker && sae_worker_active() &&
            !dl_list_empty(&hapd->sae_commit_queue)) {
        /*
         * Defer the next item instead of calling ourselves recursively.
         * If the scheduler cannot accept a callback, drop the remaining
         * pending frames rather than retaining a permanently stalled queue.
         */
        if (eloop_register_timeout(0, WPA3_SAE_DRAIN_YIELD_US,
                                   wpa3_sae_process_commit_queue,
                                   NULL, NULL) < 0) {
            wpa_printf(MSG_ERROR, "SAE: no memory to schedule next Commit, dropping backlog");
            wpa3_sae_drop_pending_commits();
        }
    }
}

/* ---- Phase 3: state machine + frame emission, runs on the Wi-Fi task ---- */

static bool wpa3_sae_send_pending_confirm(struct hostapd_data *hapd,
                                          struct sta_info *sta,
                                          const u8 *bssid)
{
    int ret;

    if (!sta->sae_data) {
        return true;
    }

    ret = esp_send_sae_auth_reply(hapd, sta->addr, bssid, WLAN_AUTH_SAE, 2,
                                  WLAN_STATUS_SUCCESS,
                                  wpabuf_head(sta->sae_data),
                                  wpabuf_len(sta->sae_data));
    wpabuf_free(sta->sae_data);
    sta->sae_data = NULL;

    if (ret != ESP_OK) {
        wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
        return false;
    }
    return true;
}
#endif /* CONFIG_SAE */

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
static void wpa3_sae_complete_job(struct hostapd_data *hapd,
                                  struct sae_crypto_job *job,
                                  bool run_state_machine)
{
    struct sta_info *sta;
    u16 resp;

    if (atomic_load_explicit(&g_sae_jobs_in_flight,
                             memory_order_relaxed) > 0) {
        atomic_fetch_sub_explicit(&g_sae_jobs_in_flight, 1,
                                  memory_order_relaxed);
    }

    if (!hapd) {
        crypto_job_free(job);
        return;
    }

    sta = ap_get_sta(hapd, job->peer_addr);
    if (!sta || !sta->crypto_busy || sta->crypto_gen != job->generation) {
        /* STA removed or superseded by a newer session: discard. */
        wpa_printf(MSG_DEBUG,
                   "SAE: discard stale crypto result for " MACSTR,
                   MAC2STR(job->peer_addr));
        crypto_job_free(job);
        return;
    }

    /* Reattach the SAE context (the job no longer owns it). */
    sta->sae = job->sae;
    job->sae = NULL;
    sta->crypto_busy = false;

    if (!run_state_machine) {
        /* A continuation allocation failure or shutdown must not strand a
         * detached candidate / station slot until the 10 second deadline. */
        wpa3_sae_abort_attempt(hapd, sta, job->sta_created);
        crypto_job_free(job);
        return;
    }

    if (job->result == -2) {
        /* Reflected peer Commit: IEEE 802.11 SAE requires silent discard. */
        wpa3_sae_abort_attempt(hapd, sta, job->sta_created);
        crypto_job_free(job);
        return;
    }
    if (job->result == 0 && job->token_len &&
            (job->token_offset > job->len ||
             job->token_len > job->len - job->token_offset ||
             check_comeback_token(hapd->comeback_key,
                                  hapd->comeback_pending_idx,
                                  job->peer_addr,
                                  job->msg + job->token_offset,
                                  job->token_len) < 0)) {
        /* Consume only after the deferred EC point is validated. A stale or
         * newly reissued token must not advance the SAE state machine. */
        job->result = -1;
    }
    if (job->result < 0) {
        resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
        esp_send_sae_auth_reply(hapd, sta->addr, sta->addr, WLAN_AUTH_SAE,
                                1, resp, NULL, 0);
    } else {
        resp = wpa3_sae_handle_commit_post(hapd, sta, job->msg, job->len,
                                           sta->addr, job->status,
                                           job->allow_reuse,
                                           job->need_prepare,
                                           job->need_process);
        if (resp == WLAN_STATUS_SUCCESS &&
                !wpa3_sae_send_pending_confirm(hapd, sta, sta->addr)) {
            crypto_job_free(job);
            return;
        }
    }

    if (resp != WLAN_STATUS_SUCCESS &&
            resp != WLAN_STATUS_ANTI_CLOGGING_TOKEN_REQ) {
        wpa3_sae_abort_attempt(hapd, sta, job->sta_created);
    }
    wpa3_sae_handle_commit_result(hapd, job->peer_addr, resp);
    crypto_job_free(job);
}
#endif /* CONFIG_SAE */

static int wpa3_sae_crypto_done_ipc(void *arg)
{
    (void) arg;
    /*
     * Worker retries may enqueue multiple IPC kicks while a positive-delay
     * continuation is pending. Do not let those kicks bypass the yield and
     * drain the queue back-to-back on the Wi-Fi task.
     */
    if (sae_worker_active() &&
            !eloop_is_timeout_registered(wpa3_sae_crypto_done_eloop, NULL, NULL)) {
        wpa3_sae_crypto_done();
    }
    return 0;
}

/*
 * Each completed SAE job can serialize and transmit authentication frames.
 * A flood of completed work must not run as one unbounded Wi-Fi IPC callback.
 * The positive timeout ensures eloop_run() returns between completion slices.
 */
#define WPA3_SAE_DONE_PER_PASS 1
#define WPA3_SAE_DONE_YIELD_US 1000

static void wpa3_sae_crypto_done_eloop(void *eloop_ctx, void *user_ctx)
{
    (void) eloop_ctx;
    (void) user_ctx;
    wpa3_sae_crypto_done();
}

static void wpa3_sae_crypto_done(void)
{
    struct sae_crypto_worker *worker = g_sae_worker;
    if (!worker || !sae_worker_active()) {
        return;
    }
#ifdef CONFIG_OWE_SOFTAP
    if (worker->owe) {
        esp_owe_key_publish();
    }
#endif
    struct hostapd_data *hapd = g_sae_hapd;
    void *job_ptr = NULL;
    unsigned int completed = 0;

    while (completed < WPA3_SAE_DONE_PER_PASS &&
            xQueueReceive(worker->done, &job_ptr, 0) == pdTRUE) {
        completed++;
        struct crypto_job_hdr *hdr = (struct crypto_job_hdr *)job_ptr;
        if (!hdr) {
            continue;
        }
#ifdef CONFIG_OWE_SOFTAP
        if (hdr->type == CRYPTO_JOB_OWE) {
            owe_complete(hapd, (struct owe_crypto_job *)hdr, sae_worker_active());
            continue;
        }
#endif
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
        if (hdr->type == CRYPTO_JOB_SAE) {
            struct sae_crypto_job *job = (struct sae_crypto_job *)hdr;
            if (!sae_worker_active()) {
                wpa3_sae_complete_job(hapd, job, false);
            } else {
                wpa3_sae_complete_job(hapd, job, true);
            }
            continue;
        }
#endif
    }

    if (sae_worker_active() && uxQueueMessagesWaiting(worker->done) > 0 &&
            !eloop_is_timeout_registered(wpa3_sae_crypto_done_eloop,
                                         NULL, NULL)) {
        if (eloop_register_timeout(0, WPA3_SAE_DONE_YIELD_US,
                                   wpa3_sae_crypto_done_eloop,
                                   NULL, NULL) < 0) {
            /*
             * Fail the remaining completed jobs (bounded by queue depth)
             * rather than leave their stations waiting for the worker's
             * next idle retry.
             */
            wpa_printf(MSG_ERROR,
                       "SAE: cannot schedule completion continuation, discarding backlog");
            while (xQueueReceive(worker->done, &job_ptr, 0) == pdTRUE) {
                struct crypto_job_hdr *hdr = job_ptr;
#ifdef CONFIG_OWE_SOFTAP
                if (hdr && hdr->type == CRYPTO_JOB_OWE) {
                    owe_complete(hapd, (struct owe_crypto_job *)hdr, false);
                    continue;
                }
#endif
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
                if (hdr && hdr->type == CRYPTO_JOB_SAE) {
                    wpa3_sae_complete_job(hapd,
                                          (struct sae_crypto_job *)hdr,
                                          false);
                    continue;
                }
#endif
                crypto_job_free(job_ptr);
            }
        }
    }

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    /* Process any commits that queued up while crypto was running. */
    if (hapd && sae_worker_active() && !dl_list_empty(&hapd->sae_commit_queue)) {
        wpa3_sae_schedule_commit_drain();
    }
#endif
}

int wpa3_hostap_auth_init(void *data)
{
    struct hostapd_data *hapd = data;
    if (!hapd || g_sae_worker) {
        return ESP_FAIL;
    }
    struct sae_crypto_worker *worker = os_zalloc(sizeof(*worker));
    if (!worker) {
        return ESP_FAIL;
    }
    atomic_init(&worker->refs, 1);
    atomic_init(&worker->stop_requested, false);

    worker->jobs = xQueueCreate(WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH,
                                sizeof(wpa3_hostap_auth_event_t));
    worker->done = xQueueCreate(WPA3_HOSTAP_SAE_DONE_QUEUE_DEPTH, sizeof(void *));
    worker->exited = xSemaphoreCreateBinary();
    if (!worker->jobs || !worker->done || !worker->exited) {
        goto fail;
    }
#ifdef CONFIG_OWE_SOFTAP
    if (hapd->conf->wpa_key_mgmt & WPA_KEY_MGMT_OWE) {
        worker->owe = esp_owe_key_start();
        if (!worker->owe) {
            goto fail;
        }
    }
#endif

    g_sae_worker = worker;
    g_sae_hapd = hapd;
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    s_in_commit_drain = false;
    dl_list_init(&hapd->sae_commit_queue);
#endif
    atomic_store_explicit(&g_sae_jobs_in_flight, 0, memory_order_relaxed);
    atomic_fetch_add_explicit(&worker->refs, 1, memory_order_relaxed);
    sae_worker_set_active(true);
    if (xTaskCreate(esp_sae_crypto_task, "esp_sae_crypto_task",
                    WPA3_HOSTAP_HANDLE_AUTH_TASK_STACK_SIZE, worker,
                    WPA3_HOSTAP_HANDLE_AUTH_TASK_PRIORITY, NULL) != pdPASS) {
        sae_worker_set_active(false);
        /* The task never started: drop the reference taken for it. The
         * creator's reference is released under fail:, which frees the worker. */
        atomic_fetch_sub_explicit(&worker->refs, 1, memory_order_relaxed);
        goto fail;
    }
    return ESP_OK;

fail:
#ifdef CONFIG_OWE_SOFTAP
    esp_owe_key_detach(worker->owe);
#endif
    g_sae_worker = NULL;
    g_sae_hapd = NULL;
    sae_worker_release(worker);
    return ESP_FAIL;
}

#define WPA3_SAE_WORKER_JOIN_BUDGET_MS 1000

bool wpa3_hostap_auth_deinit(void *data)
{
    struct hostapd_data *hapd = data;
    struct sae_crypto_worker *worker = g_sae_worker;
    if (!worker) {
        return true;
    }
    if (hapd != g_sae_hapd) {
        wpa_printf(MSG_ERROR, "SAE/OWE: crypto worker owner mismatch");
        return false;
    }

    sae_worker_set_active(false);
    atomic_store_explicit(&worker->stop_requested, true, memory_order_release);
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    for (struct sta_info *sta = hapd->sta_list; sta; sta = sta->next) {
        wpa3_hostap_auth_cancel_pending_timeout(hapd, sta);
    }
    eloop_cancel_timeout(wpa3_sae_process_commit_queue, NULL, NULL);
    wpa3_sae_drop_pending_commits();
    s_in_commit_drain = false;
#endif
#ifdef CONFIG_OWE_SOFTAP
    if (worker->owe) {
        for (struct sta_info *sta = hapd->sta_list; sta; sta = sta->next) {
            if (sta->owe_job) {
                esp_owe_sta_clear_exchange(sta);
            }
        }
        esp_owe_key_detach(worker->owe);
    }
#endif
    eloop_cancel_timeout(wpa3_sae_crypto_done_eloop, NULL, NULL);

    /* Public Wi-Fi stop need not retry deinit. Transfer the borrowed PT
     * on timeout and let the last owner reclaim all worker resources. */
    if (xSemaphoreTake(worker->exited,
                       pdMS_TO_TICKS(WPA3_SAE_WORKER_JOIN_BUDGET_MS)) != pdTRUE) {
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
        worker->retired_pt = hapd->conf->ssid.pt;
        hapd->conf->ssid.pt = NULL;
#endif
        wpa_printf(MSG_WARNING, "SAE/OWE: deferring crypto worker cleanup");
    }

    g_sae_worker = NULL;
    g_sae_hapd = NULL;
    atomic_store_explicit(&g_sae_jobs_in_flight, 0, memory_order_relaxed);
    sae_worker_release(worker);
    return true;
}

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
static int wpa3_hostap_handle_auth(u8 *buf, size_t len,
                                   u32 auth_transaction,
                                   u16 status, u8 *bssid)
{
    struct hostapd_data *hapd =
        (struct hostapd_data *)esp_wifi_get_hostap_private_internal();
    struct sta_info *sta;

    if (!hapd || !bssid || !sae_worker_active() ||
            len > 2048 || (len && !buf)) {
        wpa_printf(MSG_ERROR, "SAE: invalid authentication callback input");
        return ESP_FAIL;
    }

    if (auth_transaction == SAE_MSG_COMMIT) {
        sta = ap_get_sta(hapd, bssid);
        if (sta && sta->crypto_busy) {
            /* Commit crypto in flight for this peer; drop the duplicate. */
            return ESP_OK;
        }
        if (wpa3_sae_queue_auth(hapd, buf, len, bssid, status, auth_transaction) != 0) {
            return ESP_FAIL;
        }
        return wpa3_sae_schedule_commit_drain() ? ESP_OK : ESP_FAIL;
    }

    if (auth_transaction == SAE_MSG_CONFIRM) {
        int ret;

        sta = ap_get_sta(hapd, bssid);
        if (!sta) {
            return ESP_OK;
        }
        if (sta->crypto_busy) {
            /* Commit crypto still running; peer will retransmit Confirm. */
            return ESP_OK;
        }
        if (!sta->sae) {
            return ESP_OK;
        }
        if (sta->sae->state == SAE_ACCEPTED) {
            wpa_printf(MSG_DEBUG, "SAE: Confirm received in ACCEPTED state, ignoring duplicate");
            return ESP_OK;
        }

        if (status != WLAN_STATUS_SUCCESS) {
            wpa_printf(MSG_DEBUG, "SAE: Peer reported Confirm status %u", status);
            wpa3_sae_abort_attempt(hapd, sta,
                                   sta->sae_attempt_sta_created);
            return ESP_OK;
        }

        /* Confirm is cheap (an HMAC check); handle it inline on the Wi-Fi task. */
        ret = handle_auth_sae(hapd, sta, buf, len, bssid, auth_transaction,
                              status);
        if (ret == WLAN_STATUS_SUCCESS) {
            if (!wpa3_sae_send_pending_confirm(hapd, sta, bssid)) {
                return ESP_OK;
            }
            if (sta->sae->state == SAE_ACCEPTED) {
                /*
                 * The proprietary driver notification is synchronous, but
                 * that does not by itself guarantee non-reentrancy. Keep only
                 * value copies across the call: a driver callback may remove
                 * the STA or restart its SAE attempt before returning.
                 */
                u8 peer[ETH_ALEN];
                u64 crypto_gen = sta->crypto_gen;
                struct sae_data *accepted_sae = sta->sae;
                bool notify_ok;

                os_memcpy(peer, bssid, ETH_ALEN);
                notify_ok = esp_wifi_ap_notify_node_sae_auth_done(bssid);
                if (g_sae_hapd != hapd || ap_get_sta(hapd, peer) != sta) {
                    wpa_printf(MSG_DEBUG,
                               "SAE: station removed during driver completion notification");
                    return ESP_FAIL;
                }
                if (sta->crypto_gen != crypto_gen ||
                        sta->sae != accepted_sae || !sta->sae ||
                        sta->sae->state != SAE_ACCEPTED) {
                    wpa_printf(MSG_DEBUG,
                               "SAE: authentication superseded during driver notification");
                    return ESP_FAIL;
                }
                if (!notify_ok) {
                    wpa3_sae_abort_attempt(hapd, sta,
                                           sta->sae_attempt_sta_created);
                    return ESP_FAIL;
                }
                /*
                 * Only now may the candidate replace the previous PMKSA.
                 * If allocation fails, drop the old entry: using stale PMKSA
                 * after a successful reauthentication would be incorrect.
                 */
                if (wpa_auth_pmksa_add_sae(hapd->wpa_auth, sta->addr,
                                           sta->sae->pmk, sta->sae->pmk_len,
                                           sta->sae->pmkid, false,
                                           sta->sae->akmp) != 0) {
                    wpa_printf(MSG_WARNING,
                               "SAE: PMKSA caching failed after successful authentication");
                    wpa_auth_pmksa_remove(hapd->wpa_auth, sta->addr);
                }
                sta->sae_preserve_legacy_assoc = false;
                sta->sae_attempt_sta_created = false;
                sae_reauth_commit(sta);
                wpa3_hostap_auth_cancel_pending_timeout(hapd, sta);
            }
        } else {
            uint16_t aid = 0;

            /*
             * A failed candidate Confirm must not tear down or overwrite the
             * already authenticated association. Restore it before applying
             * the legacy failure behavior for initial authentication.
             */
            if (sae_reauth_abort(hapd, sta)) {
                return ESP_OK;
            }
            /*
             * A failed Confirm must clean up the candidate, whether this
             * was an original STA or a reused entry. Query AID before
             * cleanup: a driver lookup failure is not a disassociation.
             */
            bool deauth_unassociated =
                esp_wifi_ap_get_sta_aid(bssid, &aid) == ESP_OK && aid == 0;
            bool was_legacy = sta->sae_preserve_legacy_assoc ||
                              (sta->wpa_sm &&
                               sta->auth_alg != WLAN_AUTH_SAE);
            wpa3_sae_abort_attempt(hapd, sta, sta->sae_attempt_sta_created);
            if (!was_legacy && deauth_unassociated) {
                esp_wifi_ap_deauth_internal(bssid,
                                            WLAN_REASON_PREV_AUTH_NOT_VALID);
            }
        }
    }

    return ESP_OK;
}

int esp_send_sae_auth_reply(struct hostapd_data *hapd,
                            const u8 *dst, const u8 *bssid,
                            u16 auth_alg, u16 auth_transaction, u16 resp,
                            const u8 *ies, size_t ies_len)
{
    int status = ESP_FAIL;

    if (!dst || (ies_len && !ies) ||
            ies_len > UINT32_MAX - 3 * sizeof(uint16_t) ||
            ies_len > SIZE_MAX - sizeof(wifi_mgmt_frm_req_t) -
            3 * sizeof(uint16_t)) {
        wpa_printf(MSG_ERROR, "Invalid SAE authentication reply length/pointers");
        return status;
    }

    /* Calculate total frame data length (auth_alg + transaction + resp + IEs) */
    size_t data_len = ies_len + 3 * sizeof(uint16_t);

    wifi_mgmt_frm_req_t *req = os_zalloc(sizeof(*req) + data_len);
    if (!req) {
        wpa_printf(MSG_ERROR, "Failed to allocate SAE authentication reply");
        return status;
    }

    /* Populate the frame data */
    ((uint16_t *)req->data)[0] = htole16(auth_alg); /* Authentication algorithm */
    ((uint16_t *)req->data)[1] = htole16(auth_transaction); /* Transaction number */
    ((uint16_t *)req->data)[2] = htole16(resp); /* Response code */

    if (ies && ies_len) {
        os_memcpy(&((uint16_t *)req->data)[3], ies, ies_len);
    }

    req->ifx = WIFI_IF_AP;
    req->subtype = (WLAN_FC_STYPE_AUTH << 4);
    req->data_len = data_len;
    os_memcpy(req->da, dst, ETH_ALEN);

    if (esp_wifi_send_mgmt_frm_internal(req) != 0) {
        wpa_printf(MSG_INFO, "%s: SAE authentication reply send failed", __func__);
    } else {
        status = ESP_OK;
    }

    os_free(req);

    return status;
}
#endif /* CONFIG_SAE */

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
void esp_wifi_register_wpa3_ap_cb(struct wpa_funcs *wpa_cb)
{
    wpa_cb->wpa3_hostap_handle_auth = wpa3_hostap_handle_auth;
}
#endif

#endif /* CONFIG_SAE && CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT */
