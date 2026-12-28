/*
 * SPDX-FileCopyrightText: 2019-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <string.h>
#include <inttypes.h>
#include "esp_err.h"

#include "utils/includes.h"
#include "utils/common.h"
#include "utils/wpa_debug.h"
#include "common/wpa_ctrl.h"
#include "common/eapol_common.h"
#include "common/ieee802_11_defs.h"
#include "utils/state_machine.h"
#include "rsn_supp/wpa.h"

#include "crypto/crypto.h"

#include "utils/ext_password.h"
#include "crypto/tls.h"
#include "eap_peer/eap_i.h"
#include "eap_peer/eap_config.h"
#include "eap_peer/eap.h"
#include "eap_peer/eap_tls.h"
#ifdef EAP_PEER_METHOD
#include "eap_peer/eap_methods.h"
#include "esp_private/esp_supplicant_eap.h"
#endif

#include "esp_wifi_driver.h"
#include "esp_private/wifi.h"
#include "esp_wpa_err.h"
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#include "esp_wpas_glue.h"
#include "esp_eap_client_i.h"
#include "esp_eap_client.h"
#include "eloop.h"

#define WPA2_VERSION    "v2.0"

#define DATA_MUTEX_TAKE() os_mutex_lock(s_wpa2_data_lock)
#define DATA_MUTEX_GIVE() os_mutex_unlock(s_wpa2_data_lock)

//length of the string "fast_provisioning={0/1/2} "
#define FAST_PROVISIONING_CONFIG_STR_LEN 20
//length of the string "fast_max_pac_list_len=(int < 100) "
#define FAST_MAX_PAC_LIST_CONFIG_STR_LEN 25
//length of the string "fast_pac_format=binary"
#define FAST_PAC_FORMAT_STR_LEN 22
//Total
#define PHASE1_PARAM_STRING_LEN FAST_PROVISIONING_CONFIG_STR_LEN + FAST_MAX_PAC_LIST_CONFIG_STR_LEN + FAST_PAC_FORMAT_STR_LEN

static void *s_wpa2_data_lock = NULL;

static struct eap_sm *gEapSm = NULL;

static int eap_peer_sm_init(void);
static void eap_peer_sm_deinit(void);
static void eap_start_eapol(void *ctx, void *data);

static int eap_sm_rx_eapol_internal(u8 *src_addr, u8 *buf, u32 len, uint8_t *bssid);
static int wpa2_start_eapol_internal(void);
extern bool g_wpa_config_changed;

#ifdef USE_WPA2_TASK
#define WPA2_TASK_PRIORITY 7
/* Flag carried in ETSEvent.par: the poster waits until wpa2T handled the event */
#define WPA2_EVT_WAIT 0x1u
static void *s_wpa2_task_hdl = NULL;
static void *s_wpa2_queue = NULL;
static wpa2_state_t s_wpa2_state = WPA2_STATE_DISABLED;
static void *s_wpa2_api_lock = NULL;
static void *s_wifi_wpa2_sync_sem = NULL;
static void *s_wpa2_evt_done_sem = NULL;
/* Set once SIG_WPA2_TASK_DEL is posted; wpa2T answers no wait after that. */
static bool s_wpa2_task_del_posted = false;
static bool s_disable_time_check = true;

static int wpa2_post(uint32_t sig, uint32_t par, bool wait);

/*
 * EAP-Success/EAP-Failure publish the PMK that the 4-way handshake derives its
 * PTK from (wpa_set_pmk()) and cost no crypto, so handling them synchronously
 * keeps an EAPOL-Key frame that follows them from being processed before the
 * PMK is published. EAP-Request frames, which are the expensive ones, stay
 * asynchronous.
 */
static bool eap_frame_publishes_completion(const u8 *buf, u32 len)
{
    const struct ieee802_1x_hdr *hdr = (const struct ieee802_1x_hdr *)buf;
    const struct eap_hdr *ehdr;

    if (buf == NULL || len < sizeof(*hdr) + sizeof(*ehdr) ||
            hdr->type != IEEE802_1X_TYPE_EAP_PACKET) {
        return false;
    }
    ehdr = (const struct eap_hdr *)(hdr + 1);
    return (ehdr->code == EAP_CODE_SUCCESS || ehdr->code == EAP_CODE_FAILURE);
}

static void config_changed_handler(void *ctx, void *data)
{
    g_wpa_config_changed = true;
}

static void wpa2_api_lock(void)
{
    if (s_wpa2_api_lock == NULL) {
        s_wpa2_api_lock = os_recursive_mutex_create();
        if (!s_wpa2_api_lock) {
            wpa_printf(MSG_ERROR, "EAP: failed to create EAP api lock");
            return;
        }
    }

    os_mutex_lock(s_wpa2_api_lock);
}

static void wpa2_api_unlock(void)
{
    if (s_wpa2_api_lock) {
        os_mutex_unlock(s_wpa2_api_lock);
    }
}

static bool inline wpa2_is_enabled(void)
{
    return (s_wpa2_state == WPA2_STATE_ENABLED);
}

static bool inline wpa2_is_disabled(void)
{
    return (s_wpa2_state == WPA2_STATE_DISABLED);
}

static void inline wpa2_set_state(wpa2_state_t state)
{
    s_wpa2_state = state;
}

static void wpa2_set_eap_state(wpa2_ent_eap_state_t state)
{
    if (!gEapSm) {
        return;
    }

    gEapSm->finish_state = state;
    esp_wifi_set_wpa2_ent_state_internal(state);
}

wpa2_ent_eap_state_t eap_client_get_eap_state(void)
{
    if (!gEapSm) {
        return WPA2_ENT_EAP_STATE_NOT_START;
    }

    return gEapSm->finish_state;
}

static inline void wpa2_task_delete(void *arg)
{
    void *my_task_hdl = os_task_get_current_task();
    int ret = ESP_OK;

    /*
     * eap_peer_sm_init() can fail before wpa2T is started (the semaphores, the
     * queue, the task itself, the blobs, the config, tls) and then call this
     * through eap_peer_sm_deinit(). wpa2T also clears the handle and queue on
     * its way out. Either way there is nothing to join.
     */
    if (!s_wpa2_task_hdl || !s_wpa2_queue) {
        wpa_printf(MSG_DEBUG, "EAP: no wpa2 task to join");
        return;
    }

    if (my_task_hdl == s_wpa2_task_hdl) {
        wpa_printf(MSG_ERROR, "EAP: should never call task delete api in eap task context");
        abort();
    }

    /*
     * Continuing into eap_peer_sm_deinit()'s frees is only safe once wpa2T is
     * known to have exited; treat any failed join as fatal rather than racing
     * with a still-running wpa2T.
     */
    if (!s_wifi_wpa2_sync_sem) {
        wpa_printf(MSG_ERROR, "EAP: null wifi->EAP sync sem");
        abort();
    }

    ret = wpa2_post(SIG_WPA2_TASK_DEL, 0, false);

    if (ESP_OK != ret) {
        wpa_printf(MSG_ERROR, "EAP: failed to post task delete event, ret=%d", ret);
        abort();
    }
}

#define WPA_ADDR_LEN 6
struct wpa2_rx_param {
    uint8_t *bssid;
    u8 sa[WPA_ADDR_LEN];
    u8 *buf;
    int len;
    STAILQ_ENTRY(wpa2_rx_param) bqentry;
};
static STAILQ_HEAD(, wpa2_rx_param) s_wpa2_rxq;
static unsigned int s_wpa2_rxq_len;

/*
 * The Wi-Fi task no longer waits while wpa2T processes an EAP-Request, so
 * frames that arrive during a TLS step pile up here. EAPOL is unauthenticated
 * before the 4-way handshake, so cap the backlog to keep a spoofed sender from
 * exhausting the heap.
 */
#define WPA2_RXQ_MAX_PENDING 8

static void wpa2_rxq_init(void)
{
    DATA_MUTEX_TAKE();
    STAILQ_INIT(&s_wpa2_rxq);
    s_wpa2_rxq_len = 0;
    DATA_MUTEX_GIVE();
}

/*
 * EAP-Success/Failure frames ('completion') are always accepted, so a backlog
 * of EAP-Requests can never make the station drop the frame that publishes
 * the PMK. They are posted with a wait, so the Wi-Fi task cannot queue another
 * one until wpa2T has drained it.
 */
static bool wpa2_rxq_enqueue(struct wpa2_rx_param *param, bool completion)
{
    DATA_MUTEX_TAKE();
    if (!completion && s_wpa2_rxq_len >= WPA2_RXQ_MAX_PENDING) {
        DATA_MUTEX_GIVE();
        return false;
    }
    STAILQ_INSERT_TAIL(&s_wpa2_rxq, param, bqentry);
    s_wpa2_rxq_len++;
    DATA_MUTEX_GIVE();
    return true;
}

/*
 * @discard is set when SIG_WPA2_TASK_DEL has been posted: the frame is stale
 * and must be freed, not processed. It is read under the same lock as the
 * dequeue, so it reflects the state at the time this frame was taken.
 */
static struct wpa2_rx_param * wpa2_rxq_dequeue(bool *discard)
{
    struct wpa2_rx_param *param = NULL;
    DATA_MUTEX_TAKE();
    if ((param = STAILQ_FIRST(&s_wpa2_rxq)) != NULL) {
        STAILQ_REMOVE_HEAD(&s_wpa2_rxq, bqentry);
        STAILQ_NEXT(param, bqentry) = NULL;
        s_wpa2_rxq_len--;
    }
    *discard = s_wpa2_task_del_posted;
    DATA_MUTEX_GIVE();
    return param;
}

static bool wpa2_rxq_remove(struct wpa2_rx_param *target)
{
    struct wpa2_rx_param *param;
    bool removed = false;

    DATA_MUTEX_TAKE();
    STAILQ_FOREACH(param, &s_wpa2_rxq, bqentry) {
        if (param == target) {
            STAILQ_REMOVE(&s_wpa2_rxq, param, wpa2_rx_param, bqentry);
            STAILQ_NEXT(param, bqentry) = NULL;
            s_wpa2_rxq_len--;
            removed = true;
            break;
        }
    }
    DATA_MUTEX_GIVE();

    return removed;
}

static void wpa2_rxq_deinit(void)
{
    struct wpa2_rx_param *param = NULL;
    DATA_MUTEX_TAKE();
    while ((param = STAILQ_FIRST(&s_wpa2_rxq)) != NULL) {
        STAILQ_REMOVE_HEAD(&s_wpa2_rxq, bqentry);
        STAILQ_NEXT(param, bqentry) = NULL;
        os_free(param->buf);
        os_free(param);
    }
    s_wpa2_rxq_len = 0;
    DATA_MUTEX_GIVE();
}

void wpa2_task(void *pvParameters)
{
    ETSEvent e;
    struct eap_sm *sm = gEapSm;
    bool task_del = false;

    if (!sm) {
        return;
    }

    for (;;) {
        if (TRUE == os_queue_recv(s_wpa2_queue, &e, OS_BLOCK)) {
            if (e.sig < SIG_WPA2_MAX) {
                DATA_MUTEX_TAKE();
                if (sm->wpa2_sig_cnt[e.sig]) {
                    sm->wpa2_sig_cnt[e.sig]--;
                } else {
                    wpa_printf(MSG_ERROR, "wpa2_task: invalid sig cnt, sig=%" PRId32 " cnt=%d", e.sig, sm->wpa2_sig_cnt[e.sig]);
                }
                DATA_MUTEX_GIVE();
            }
            switch (e.sig) {
            case SIG_WPA2_TASK_DEL:
                task_del = true;
                break;
            case SIG_WPA2_START:
                wpa2_start_eapol_internal();
                break;
            case SIG_WPA2_RX: {
                struct wpa2_rx_param *param = NULL;
                bool discard = false;

                /*
                 * Once task delete is posted, the station is tearing down EAP
                 * (e.g. disconnect) and its caller is waiting for wpa2T to exit:
                 * drop the remaining frames instead of running TLS steps and
                 * sending responses for an association that is going away.
                 */
                while ((param = wpa2_rxq_dequeue(&discard)) != NULL) {
                    if (discard) {
                        wpa_printf(MSG_DEBUG, "EAP: task delete pending, drop queued RX frame");
                    } else {
                        eap_sm_rx_eapol_internal(param->sa, param->buf, param->len, param->bssid);
                    }
                    os_free(param->buf);
                    os_free(param);
                }
                break;
            }
            default:
                break;
            }
            if (task_del) {
                break;
            }
            if ((e.par & WPA2_EVT_WAIT) && s_wpa2_evt_done_sem) {
                os_semphr_give(s_wpa2_evt_done_sem);
            }
        }
    }

    wpa_printf(MSG_DEBUG, "EAP: queue deleted");
    os_queue_delete(s_wpa2_queue);
    wpa_printf(MSG_DEBUG, "EAP: task deleted");
    s_wpa2_queue = NULL;
    s_wpa2_task_hdl = NULL;
    /* Wake wpa2_task_delete() which waits only for SIG_WPA2_TASK_DEL. */
    if (s_wifi_wpa2_sync_sem) {
        wpa_printf(MSG_DEBUG, "EAP: wifi->EAP api completed");
        os_semphr_give(s_wifi_wpa2_sync_sem);
    } else {
        wpa_printf(MSG_ERROR, "EAP: null wifi->EAP sync sem");
    }

    /* At this point, we completed */
    os_task_delete(NULL);
}

static int wpa2_post(uint32_t sig, uint32_t par, bool wait)
{
    struct eap_sm *sm = gEapSm;
    ETSEvent evt;

    if (!sm) {
        return ESP_FAIL;
    }

    DATA_MUTEX_TAKE();
    /*
     * A waited event must never be queued behind SIG_WPA2_TASK_DEL: wpa2T
     * exits on that event and would never answer the wait.
     */
    if (wait && (sig == SIG_WPA2_TASK_DEL || !s_wpa2_evt_done_sem || s_wpa2_task_del_posted)) {
        wait = false;
    }
    if (sm->wpa2_sig_cnt[sig] && !wait) {
        DATA_MUTEX_GIVE();
        return ESP_OK;
    }
    sm->wpa2_sig_cnt[sig]++;
    evt.sig = sig;
    evt.par = par | (wait ? WPA2_EVT_WAIT : 0);
    /* Queue under the data lock so a task delete cannot slip in between the check above and this event. */
    if (os_queue_send(s_wpa2_queue, &evt, os_task_ms_to_tick(10)) != TRUE) {
        if (sm->wpa2_sig_cnt[sig]) {
            sm->wpa2_sig_cnt[sig]--;
        }
        DATA_MUTEX_GIVE();
        wpa_printf(MSG_ERROR, "EAP: Q S E");
        return ESP_FAIL;
    }
    if (sig == SIG_WPA2_TASK_DEL) {
        s_wpa2_task_del_posted = true;
    }
    DATA_MUTEX_GIVE();
    /*
     * EAP-Request/START must not block the Wi-Fi task during EAP-TLS crypto.
     * EAP completion frames ('wait') must, so that the PMK is published before
     * the next EAPOL-Key frame is processed; task delete joins before teardown.
     */
    if (wait) {
        os_semphr_take(s_wpa2_evt_done_sem, OS_BLOCK);
    } else if (sig == SIG_WPA2_TASK_DEL) {
        /* wpa2_task_delete(), the only sender, aborts if this is NULL. */
        assert(s_wifi_wpa2_sync_sem);
        os_semphr_take(s_wifi_wpa2_sync_sem, OS_BLOCK);
        wpa_printf(MSG_DEBUG, "EAP: EAP api return, sm->state(%d)", sm->finish_state);
    }
    return ESP_OK;
}

#endif /* USE_WPA2_TASK */

int eap_sm_send_eapol(struct eap_sm *sm, struct wpabuf *resp)
{
    size_t outlen;
    int ret;
    u8 *outbuf = NULL;

    u8 bssid[6];
    ret = esp_wifi_get_assoc_bssid_internal(bssid);

    if (ret != 0) {
        wpa_printf(MSG_DEBUG, "bssid is empty");
        return WPA_ERR_INVALID_BSSID;
    }

    outbuf = wpa_alloc_eapol(sm, IEEE802_1X_TYPE_EAP_PACKET,
                             wpabuf_head_u8(resp), wpabuf_len(resp),
                             &outlen, NULL);
    if (!outbuf) {
        return ESP_ERR_NO_MEM;
    }

    ret = wpa_ether_send(sm, bssid, ETH_P_EAPOL, outbuf, outlen);
    wpa_free_eapol(outbuf);
    if (ret) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

int eap_sm_process_request(struct eap_sm *sm, struct wpabuf *reqData)
{
    size_t plen;
    u32 reqVendor, reqVendorMethod;
    u8 type, *pos;
    struct eap_hdr *ehdr;
    const struct eap_method *m = NULL;
    struct wpabuf *resp = NULL;
    struct eap_method_ret m_res;
    int ret = 0;

    if (reqData == NULL || wpabuf_len(reqData) < sizeof(*ehdr)) {
        return ESP_ERR_INVALID_ARG;
    }

    ehdr = (struct eap_hdr *)wpabuf_head(reqData);
    plen = be_to_host16(ehdr->length);
    if (plen > wpabuf_len(reqData) || plen < sizeof(*ehdr) + 1) {
        return ESP_FAIL;
    }

    if (ehdr->identifier == sm->current_identifier &&
            sm->lastRespData != NULL) {
        /*Retransmit*/
        resp = sm->lastRespData;
        goto send_resp;
    }

    sm->current_identifier = ehdr->identifier;

    pos = (u8 *)(ehdr + 1);
    type = *pos++;
    if (type == EAP_TYPE_IDENTITY) {
        resp = (struct wpabuf *)eap_sm_build_identity_resp(sm, ehdr->identifier, 0);
        goto send_resp;
    } else if (type == EAP_TYPE_NOTIFICATION) {
        /*Ignore*/
        goto out;
    } else if (type == EAP_TYPE_EXPANDED) {
        if (plen < sizeof(*ehdr) + 8) {
            return ESP_FAIL;
        }
        reqVendor = WPA_GET_BE24(pos);
        pos += 3;
        reqVendorMethod = WPA_GET_BE32(pos);
    } else {
        reqVendor = EAP_VENDOR_IETF;
        reqVendorMethod = type;
    }

    if (sm->m && sm->m->process && sm->eap_method_priv &&
            reqVendor == sm->m->vendor &&
            reqVendorMethod == sm->m->method) {
        resp = sm->m->process(sm, sm->eap_method_priv,
                              &m_res, reqData);
    } else {
        m = eap_peer_get_eap_method(reqVendor, reqVendorMethod);
        if (m == NULL) {
            goto build_nak;
        }

        if (!eap_sm_allowMethod(sm, reqVendor, reqVendorMethod)) {
            wpa_printf(MSG_DEBUG, "EAP: vendor %" PRIu32 " method %" PRIu32 " not allowed",
                       reqVendor, reqVendorMethod);
            wpa_msg(sm->msg_ctx, MSG_INFO, WPA_EVENT_EAP_PROPOSED_METHOD
                    "vendor=%" PRIu32 " method=%" PRIu32 " -> NAK",
                    reqVendor, reqVendorMethod);
            goto build_nak;
        }
        if (sm->m) {
            eap_deinit_prev_method(sm, "GET_METHOD");
        }
        sm->m = m;
        sm->eap_method_priv = sm->m->init(sm);
        if (sm->eap_method_priv == NULL) {
            wpa_printf(MSG_ERROR, "Method private structure allocated failure");
            sm->m = NULL;
            goto build_nak;
        }

        if (sm->m->process) {
            resp = sm->m->process(sm, sm->eap_method_priv, &m_res, reqData);
        }
    }

    if (sm->m->isKeyAvailable && sm->m->getKey &&
            sm->m->isKeyAvailable(sm, sm->eap_method_priv)) {
        if (sm->eapKeyData) {
            os_free(sm->eapKeyData);
        }
        sm->eapKeyData = sm->m->getKey(sm, sm->eap_method_priv,
                                       &sm->eapKeyDataLen);
    }
    goto send_resp;

build_nak:
    resp = (struct wpabuf *)eap_sm_build_nak(sm, type, ehdr->identifier);
    if (resp == NULL) {
        return ESP_FAIL;
    }
send_resp:
    if (resp == NULL) {
        wpa_printf(MSG_ERROR, "Response build fail, return.");
        wpabuf_free(sm->lastRespData);
        sm->lastRespData = resp;
        wpa2_set_eap_state(WPA2_ENT_EAP_STATE_FAIL);
        return WPA2_ENT_EAP_STATE_FAIL;
    }
    ret = eap_sm_send_eapol(sm, resp);
    if (resp != sm->lastRespData) {
        wpabuf_free(sm->lastRespData);
    }
    if (ret == WPA_ERR_INVALID_BSSID) {
        /* Not associated anymore, nothing to retransmit to */
        wpabuf_free(resp);
        resp = NULL;
        ret = WPA2_ENT_EAP_STATE_FAIL;
        wpa2_set_eap_state(WPA2_ENT_EAP_STATE_FAIL);
    } else if (ret != ESP_OK) {
        /*
         * Keep the response even though TX failed: the server will
         * retransmit the request with the same identifier and the stored
         * response is then sent again (RFC 3748, 4.1). Dropping it would
         * make the method process the duplicate request, which breaks
         * fragmented EAP-TLS/PEAP/TTLS exchanges.
         */
        wpa_printf(MSG_WARNING, "EAP: failed to send response id=%d (ret=%d), "
                   "will resend on server retransmission",
                   sm->current_identifier, ret);
    }
    sm->lastRespData = resp;
out:
    return ret;
}

static int eap_sm_rx_eapol(u8 *src_addr, u8 *buf, u32 len, uint8_t *bssid)
{
    struct eap_sm *sm = gEapSm;

    if (!sm) {
        return ESP_FAIL;
    }

    /*
     * Runs on the Wi-Fi task, like the EAPOL-Start timer: cancelling it here,
     * before the frame is queued for wpa2T, ensures the timer cannot fire
     * between this frame and wpa2T handling it and send an EAPOL-Start after
     * our Identity Response (which makes the authenticator restart EAP).
     */
    if (!sm->eap_process_started) {
        sm->eap_process_started = true;
        eloop_cancel_timeout(eap_start_eapol, NULL, NULL);
    }
#ifdef USE_WPA2_TASK
    {
        bool completion = eap_frame_publishes_completion(buf, len);
        struct wpa2_rx_param *param = (struct wpa2_rx_param *)os_zalloc(sizeof(struct wpa2_rx_param));   /* free in task */

        if (!param) {
            return ESP_ERR_NO_MEM;
        }

        param->buf = (u8 *)os_zalloc(len);   /* free in task */
        if (!param->buf) {
            os_free(param);
            return ESP_ERR_NO_MEM;
        }
        param->bssid = bssid;
        memcpy(param->buf, buf, len);
        param->len = len;
        memcpy(param->sa, src_addr, WPA_ADDR_LEN);

        if (!wpa2_rxq_enqueue(param, completion)) {
            wpa_printf(MSG_DEBUG, "EAP: RX queue full (%d pending), drop frame",
                       WPA2_RXQ_MAX_PENDING);
            os_free(param->buf);
            os_free(param);
            return ESP_FAIL;
        }
        int ret = wpa2_post(SIG_WPA2_RX, 0, completion);
        if (ret != ESP_OK && wpa2_rxq_remove(param)) {
            os_free(param->buf);
            os_free(param);
        }
        return ret;
    }
#else

    return eap_sm_rx_eapol_internal(src_addr, buf, len, bssid);
#endif
}

static int wpa2_ent_rx_eapol(u8 *src_addr, u8 *buf, u32 len, uint8_t *bssid)
{
    struct ieee802_1x_hdr *hdr;
    int ret = ESP_OK;

    hdr = (struct ieee802_1x_hdr *) buf;

    switch (hdr->type) {
    case IEEE802_1X_TYPE_EAPOL_START:
    case IEEE802_1X_TYPE_EAP_PACKET:
    case IEEE802_1X_TYPE_EAPOL_LOGOFF:
        ret = eap_sm_rx_eapol(src_addr, buf, len, bssid);
        break;
    case IEEE802_1X_TYPE_EAPOL_KEY:
        ret = wpa_sm_rx_eapol(src_addr, buf, len);
        break;
    default:
        wpa_printf(MSG_ERROR, "Unknown EAPOL packet type - %d", hdr->type);
        break;
    }

    return ret;
}

static int eap_sm_rx_eapol_internal(u8 *src_addr, u8 *buf, u32 len, uint8_t *bssid)
{
    struct eap_sm *sm = gEapSm;
    u32 plen, data_len;
    struct ieee802_1x_hdr *hdr;
    struct eap_hdr *ehdr;
    struct wpabuf *req = NULL;
    u8 *tmp;
    int ret = ESP_FAIL;

    if (!sm) {
        return ESP_FAIL;
    }

    if (len < sizeof(*hdr) + sizeof(*ehdr)) {
        wpa_printf(MSG_DEBUG, "WPA: EAPOL frame too short to be a WPA "
                   "EAPOL-Key (len %lu, expecting at least %lu)",
                   (unsigned long) len,
                   (unsigned long) sizeof(*hdr) + sizeof(*ehdr));
        return ESP_FAIL;
    }

    tmp = buf;

    hdr = (struct ieee802_1x_hdr *) tmp;
    ehdr = (struct eap_hdr *)(hdr + 1);
    plen = be_to_host16(hdr->length);
    data_len = plen + sizeof(*hdr);

    wpa_printf(MSG_DEBUG, "IEEE 802.1X RX: version=%d type=%d length=%" PRId32 "",
               hdr->version, hdr->type, plen);
    if (hdr->version < EAPOL_VERSION) {
        /* TODO: backwards compatibility */
    }
    if (hdr->type != IEEE802_1X_TYPE_EAP_PACKET) {
        wpa_printf(MSG_DEBUG, "EAP: EAP frame (type %u) discarded, "
                   "not a EAP PACKET frame", hdr->type);
        ret = -2;
        goto _out;
    }
    if (plen > len - sizeof(*hdr) || plen < sizeof(*ehdr)) {
        wpa_printf(MSG_DEBUG, "EAP: EAPOL frame payload size %lu "
                   "invalid (frame size %lu)",
                   (unsigned long) plen, (unsigned long) len);
        ret = -2;
        goto _out;
    }

    wpa_hexdump(MSG_MSGDUMP, "EAP: RX EAPOL-EAP PACKET", tmp, len);

    if (data_len < len) {
        wpa_printf(MSG_DEBUG, "WPA: ignoring %lu bytes after the IEEE "
                   "802.1X data\n", (unsigned long) len - data_len);
    }

#ifdef EAP_PEER_METHOD
    switch (ehdr->code) {
    case EAP_CODE_REQUEST:
        /* Handle EAP-reauthentication case */
        if (sm->finish_state == WPA2_ENT_EAP_STATE_SUCCESS) {
            wpa_printf(MSG_INFO, "EAP Re-authentication in progress");
            wpa2_set_eap_state(WPA2_ENT_EAP_STATE_IN_PROGRESS);
        }

        req = wpabuf_alloc_copy((u8 *)ehdr, len - sizeof(*hdr));
        ret = eap_sm_process_request(sm, req);
        break;
    case EAP_CODE_RESPONSE:
        /*Ignore*/
        break;
    case EAP_CODE_SUCCESS: {
        int msk_ok = sm->eapKeyData && sm->eapKeyDataLen >= PMK_LEN;

#ifdef CONFIG_IEEE80211R
        /* FT-EAP XXKey is the second 256 bits of the MSK. A shorter
         * buffer must not be copied into the PMK or treated as success. */
        if (gWpaSm.key_mgmt == WPA_KEY_MGMT_FT_IEEE8021X &&
                (!sm->eapKeyData || sm->eapKeyDataLen < 2 * PMK_LEN)) {
            msk_ok = 0;
        }
#endif /* CONFIG_IEEE80211R */
        if (msk_ok) {
            wpa_set_pmk(sm->eapKeyData, 0, NULL, false);
#ifdef CONFIG_IEEE80211R
            if (gWpaSm.key_mgmt == WPA_KEY_MGMT_FT_IEEE8021X) {
                wpa_sm_set_xxkey(sm->eapKeyData + PMK_LEN, PMK_LEN);
            }
#endif /* CONFIG_IEEE80211R */
            os_free(sm->eapKeyData);
            sm->eapKeyData = NULL;
            wpa_printf(MSG_INFO, ">>>>>EAP FINISH");
            ret = WPA2_ENT_EAP_STATE_SUCCESS;
            wpa2_set_eap_state(WPA2_ENT_EAP_STATE_SUCCESS);
            eap_deinit_prev_method(sm, "EAP Success");
        } else {
            wpa_printf(MSG_INFO, ">>>>>EAP FAILED, EAP-Success MSK unusable (len %u)",
                       sm->eapKeyData ? (unsigned int) sm->eapKeyDataLen : 0);
#ifdef CONFIG_IEEE80211R
            if (gWpaSm.key_mgmt == WPA_KEY_MGMT_FT_IEEE8021X) {
                wpa_sm_set_xxkey(NULL, 0);
            }
#endif /* CONFIG_IEEE80211R */
            os_free(sm->eapKeyData);
            sm->eapKeyData = NULL;
            ret = WPA2_ENT_EAP_STATE_FAIL;
            wpa2_set_eap_state(WPA2_ENT_EAP_STATE_FAIL);
        }
    }
    break;
    case EAP_CODE_FAILURE:
        wpa_printf(MSG_INFO, ">>>>>EAP FAILED");
        ret = WPA2_ENT_EAP_STATE_FAIL;
        wpa2_set_eap_state(WPA2_ENT_EAP_STATE_FAIL);
        break;
    }
_out:
    wpabuf_free(req);
#endif
    return ret;
}

static void eap_start_eapol(void *ctx, void *data)
{
    /*
     * Runs on the Wi-Fi task (eloop timer). Check the PMKSA and FT state here,
     * not on wpa2T, where cur_pmksa could be freed under us by the Wi-Fi task.
     */
    if (wpa_sta_cur_pmksa_matches_akm() && wpa_sta_is_cur_pmksa_set()) {
        wpa_printf(MSG_DEBUG,
                   "RSN: PMKSA caching - do not send EAPOL-Start");
        return;
    }

#ifdef CONFIG_IEEE80211R
    /*
     * FT reassoc already installed PMK-R1 and the PTK. ft_completed is
     * cleared when the next FT auth IEs are prepared, so the flag that
     * is still set when this timer fires is ft_reassoc_completed.
     */
    if (wpa_key_mgmt_ft(gWpaSm.key_mgmt) && gWpaSm.ft_reassoc_completed) {
        wpa_printf(MSG_INFO, "FT: reassociation completed - do not send EAPOL-Start");
        return;
    }
#endif /* CONFIG_IEEE80211R */

#ifdef USE_WPA2_TASK
    wpa2_post(SIG_WPA2_START, 0, false);
#else
    wpa2_start_eapol_internal();
#endif
}

static int eap_start_eapol_timer(void)
{
    /*
     * Do not send EAPOL-Start immediately since in most cases,
     * Authenticator is going to start authentication immediately
     * after association and an extra EAPOL-Start is just going to
     * delay authentication. Use a short timeout to send the first
     * EAPOL-Start if Authenticator does not start authentication.
     */
    eloop_register_timeout(2, 0, eap_start_eapol, NULL, NULL);
    return 0;
}

static int wpa2_start_eapol_internal(void)
{
    struct eap_sm *sm = gEapSm;
    int ret = 0;
    u8 bssid[6];
    u8 *buf;
    size_t len;

    if (!sm) {
        return ESP_FAIL;
    }

    ret = esp_wifi_get_assoc_bssid_internal(bssid);
    if (ret != 0) {
        wpa_printf(MSG_ERROR, "bssid is empty!");
        return WPA_ERR_INVALID_BSSID;
    }

    buf = wpa_alloc_eapol(sm, IEEE802_1X_TYPE_EAPOL_START, (u8 *)"", 0, &len, NULL);
    if (!buf) {
        return ESP_FAIL;
    }

    wpa2_set_eap_state(WPA2_ENT_EAP_STATE_IN_PROGRESS);
    wpa_ether_send(sm, bssid, ETH_P_EAPOL, buf, len);
    wpa_free_eapol(buf);
    return ESP_OK;
}

/**
 * eap_peer_sm_init - Allocate and initialize EAP peer state machine
 * @eapol_ctx: Context data to be used with eapol_cb calls
 * @eapol_cb: Pointer to EAPOL callback functions
 * @msg_ctx: Context data for wpa_msg() calls
 * @conf: EAP configuration
 * Returns: Pointer to the allocated EAP state machine or %NULL on failure
 *
 * This function allocates and initializes an EAP state machine. In addition,
 * this initializes TLS library for the new EAP state machine. eapol_cb pointer
 * will be in use until eap_peer_sm_deinit() is used to deinitialize this EAP
 * state machine. Consequently, the caller must make sure that this data
 * structure remains alive while the EAP state machine is active.
 */
static int eap_peer_sm_init(void)
{
    int ret = 0;
    struct eap_sm *sm;

    if (gEapSm) {
        wpa_printf(MSG_ERROR, "EAP: EAP sm not null, deinit it");
        eap_peer_sm_deinit();
    }

    sm = (struct eap_sm *)os_zalloc(sizeof(*sm));
    if (sm == NULL) {
        ret = ESP_ERR_NO_MEM;
        return ret;
    }

    gEapSm = sm;
    s_wpa2_data_lock = os_recursive_mutex_create();
    if (!s_wpa2_data_lock) {
        wpa_printf(MSG_ERROR, "EAP eap_peer_sm_init: failed to alloc data lock");
        ret = ESP_ERR_NO_MEM;
        goto _err;
    }

    wpa2_set_eap_state(WPA2_ENT_EAP_STATE_NOT_START);
    sm->current_identifier = 0xff;
    esp_wifi_get_macaddr_internal(WIFI_IF_STA, sm->ownaddr);
    ret = eap_peer_blob_init(sm);
    if (ret) {
        wpa_printf(MSG_ERROR, "eap_peer_blob_init failed");
        ret = ESP_FAIL;
        goto _err;
    }

    ret = eap_peer_config_init(sm, g_wpa_private_key_passwd, g_wpa_private_key_passwd_len);
    if (ret) {
        wpa_printf(MSG_ERROR, "eap_peer_config_init failed");
        ret = ESP_FAIL;
        goto _err;
    }

    sm->ssl_ctx = tls_init(NULL);
    if (sm->ssl_ctx == NULL) {
        wpa_printf(MSG_WARNING, "SSL: Failed to initialize TLS context.");
        ret = ESP_FAIL;
        goto _err;
    }

    wpa2_rxq_init();

    sm->workaround = 1;
    sm->eap_process_started = false;
    gEapSm = sm;
#ifdef USE_WPA2_TASK
    s_wpa2_task_del_posted = false;
    s_wpa2_task_hdl = NULL;
    s_wpa2_evt_done_sem = os_semphr_create(1, 0);
    if (!s_wpa2_evt_done_sem) {
        wpa_printf(MSG_ERROR, "EAP: failed create EAP event completion sem");
        ret = ESP_FAIL;
        goto _err;
    }
    s_wifi_wpa2_sync_sem = os_semphr_create(1, 0);
    if (!s_wifi_wpa2_sync_sem) {
        wpa_printf(MSG_ERROR, "EAP: failed create wifi EAP task sync sem");
        ret = ESP_FAIL;
        goto _err;
    }
    /* one slot per distinct signal, plus one non-coalesced synchronous RX */
    s_wpa2_queue = os_queue_create(SIG_WPA2_MAX + 1, sizeof(ETSEvent));
    if (!s_wpa2_queue) {
        wpa_printf(MSG_ERROR, "EAP: failed create EAP event queue");
        ret = ESP_FAIL;
        goto _err;
    }
    ret = os_task_create(wpa2_task, "wpa2T", WPA2_TASK_STACK_SIZE, NULL, WPA2_TASK_PRIORITY, &s_wpa2_task_hdl);
    if (ret != TRUE) {
        wpa_printf(MSG_ERROR, "wps enable: failed to create task");
        s_wpa2_task_hdl = NULL;
        ret = ESP_FAIL;
        goto _err;
    }

    wpa_printf(MSG_INFO, "wifi_task prio:%d, stack:%d", WPA2_TASK_PRIORITY, WPA2_TASK_STACK_SIZE);
#endif
    return ESP_OK;

_err:
    eap_peer_sm_deinit();
    return ret;
}

/**
 * eap_peer_sm_deinit - Deinitialize and free an EAP peer state machine
 * @sm: Pointer to EAP state machine allocated with eap_peer_sm_init()
 *
 * This function deinitializes EAP state machine and frees all allocated
 * resources.
 */
static void eap_peer_sm_deinit(void)
{
    struct eap_sm *sm = gEapSm;

    if (sm == NULL) {
        return;
    }

#ifdef USE_WPA2_TASK
    /*
     * Join wpa2T before freeing anything it uses: RX/START are posted
     * asynchronously, so wpa2T may still be processing an EAP frame.
     */
    wpa2_task_delete(0);
#endif
    eap_peer_config_deinit(sm);
    eap_peer_blob_deinit(sm);
    eap_deinit_prev_method(sm, "EAP deinit");
    eap_sm_abort(sm);
    tls_deinit(sm->ssl_ctx);

    if (STAILQ_FIRST((&s_wpa2_rxq)) != NULL) {
        wpa2_rxq_deinit();
    }

    if (s_wifi_wpa2_sync_sem) {
        os_semphr_delete(s_wifi_wpa2_sync_sem);
        s_wifi_wpa2_sync_sem = NULL;
    }

    if (s_wpa2_evt_done_sem) {
        os_semphr_delete(s_wpa2_evt_done_sem);
        s_wpa2_evt_done_sem = NULL;
    }

    if (s_wpa2_data_lock) {
        os_mutex_delete(s_wpa2_data_lock);
        s_wpa2_data_lock = NULL;
        wpa_printf(MSG_DEBUG, "EAP: eap_peer_sm_deinit: free data lock");
    }

    if (s_wpa2_queue) {
        os_queue_delete(s_wpa2_queue);
        s_wpa2_queue = NULL;
    }
    os_free(sm);
    gEapSm = NULL;
}

static esp_err_t esp_client_enable_fn(void *arg)
{
    struct wpa2_funcs *wpa2_cb;

    wpa_printf(MSG_INFO, "WiFi Enterprise enable");

    wpa2_cb = (struct wpa2_funcs *)os_zalloc(sizeof(struct wpa2_funcs));
    if (wpa2_cb == NULL) {
        wpa_printf(MSG_ERROR, "EAP: no mem for eap cb");
        return ESP_ERR_NO_MEM;
    }

    wpa2_cb->wpa2_sm_rx_eapol = wpa2_ent_rx_eapol;
    wpa2_cb->wpa2_start = eap_start_eapol_timer;
    wpa2_cb->wpa2_init = eap_peer_sm_init;
    wpa2_cb->wpa2_deinit = eap_peer_sm_deinit;

    esp_wifi_register_wpa2_cb_internal(wpa2_cb);

    wpa_printf(MSG_DEBUG, "WiFi Enterprise crypto init.\r");

#ifdef EAP_PEER_METHOD
    if (esp_supplicant_eap_methods_acquire()) {
        wpa_printf(MSG_ERROR, "Register EAP Peer methods Failure");
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
        /* No registry reference is held, so a later disable must not drop
         * the one that belongs to Ethernet. */
        esp_wifi_unregister_wpa2_cb_internal();
        return ESP_FAIL;
#endif
    }
#endif
    g_wpa_config_changed = true;
    /* Enable opportunistic key caching support */
    esp_wifi_set_okc_support(true);
    return ESP_OK;
}

void esp_wifi_set_okc_support(bool enable)
{
    struct wpa_sm *sm = &gWpaSm;
    if (enable) {
        sm->okc = 1;
    } else {
        sm->okc = 0;
    }
    wpa_printf(MSG_DEBUG, "OKC set to %d", sm->okc);
}

esp_err_t esp_wifi_sta_enterprise_enable(void)
{
    wifi_wpa2_param_t param;
    esp_err_t ret;
    struct wpa_sm *sm = &gWpaSm;

    wpa2_api_lock();

    if (wpa2_is_enabled()) {
        wpa_printf(MSG_INFO, "EAP: already enabled");
        wpa2_api_unlock();
        return ESP_OK;
    }

    param.fn = (wifi_wpa2_fn_t)esp_client_enable_fn;
    param.param = NULL;

    ret = esp_wifi_sta_wpa2_ent_enable_internal(&param);

    if (ESP_OK == ret) {
        wpa2_set_state(WPA2_STATE_ENABLED);
        sm->wpa_sm_eap_disable = esp_wifi_sta_enterprise_disable;
    } else {
        wpa_printf(MSG_ERROR, "failed to enable eap ret=%d", ret);
    }

    wpa2_api_unlock();

    return ret;
}

static void eap_globals_reset(void)
{
    os_free(g_wpa_anonymous_identity);
    g_wpa_anonymous_identity = NULL;
    g_wpa_anonymous_identity_len = 0;

    os_free(g_wpa_username);
    g_wpa_username = NULL;
    g_wpa_username_len = 0;

    g_wpa_client_cert = NULL;
    g_wpa_client_cert_len = 0;

    g_wpa_private_key = NULL;
    g_wpa_private_key_len = 0;

    g_wpa_private_key_passwd = NULL;
    g_wpa_private_key_passwd_len = 0;

    g_wpa_ca_cert = NULL;
    g_wpa_ca_cert_len = 0;

    os_free(g_wpa_password);
    g_wpa_password = NULL;
    g_wpa_password_len = 0;

    os_free(g_wpa_new_password);
    g_wpa_new_password = NULL;
    g_wpa_new_password_len = 0;

    g_eap_phase2_type = NULL;
    os_free(g_wpa_phase1_options);
    g_wpa_phase1_options = NULL;

    os_free(g_wpa_pac_file);
    g_wpa_pac_file = NULL;
    g_wpa_pac_file_len = 0;

    g_wpa_suiteb_certification = false;

#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    g_wpa_default_cert_bundle = false;
    esp_crt_bundle_attach_fn = NULL;
#endif

#ifndef CONFIG_TLS_INTERNAL_CLIENT
    os_free(g_wpa_domain_match);
    g_wpa_domain_match = NULL;
#endif
    g_eap_method_mask = ESP_EAP_TYPE_ALL;
}

static esp_err_t eap_client_disable_fn(void *param)
{
    struct wpa_sm *sm = &gWpaSm;
    wpa_printf(MSG_INFO, "WiFi enterprise disable");
    esp_wifi_unregister_wpa2_cb_internal();

    if (gEapSm) {
        eap_peer_sm_deinit();
    }

    eap_globals_reset();
#ifdef EAP_PEER_METHOD
    esp_supplicant_eap_methods_release();
#endif

    sm->wpa_sm_eap_disable = NULL;
    g_wpa_config_changed = true;
    return ESP_OK;
}

esp_err_t esp_wifi_sta_enterprise_disable(void)
{
    wifi_wpa2_param_t param;
    esp_err_t ret;

    wpa2_api_lock();

    if (wpa2_is_disabled()) {
        wpa_printf(MSG_INFO, "EAP: already disabled");
        eap_globals_reset();
        wpa2_api_unlock();
        return ESP_OK;
    }

    param.fn = (wifi_wpa2_fn_t)eap_client_disable_fn;
    param.param = 0;
    ret = esp_wifi_sta_wpa2_ent_disable_internal(&param);

    if (ESP_OK == ret) {
        wpa2_set_state(WPA2_STATE_DISABLED);
    } else {
        wpa_printf(MSG_ERROR, "failed to disable eap ret=%d", ret);
    }

    wpa2_api_unlock();

    return ret;
}

esp_err_t esp_eap_client_set_certificate_and_key(const unsigned char *client_cert, int client_cert_len,
                                                 const unsigned char *private_key, int private_key_len,
                                                 const unsigned char *private_key_passwd, int private_key_passwd_len)
{
    if (client_cert && client_cert_len > 0) {
        g_wpa_client_cert = client_cert;
        g_wpa_client_cert_len = client_cert_len;
    }
    if (private_key && private_key_len > 0) {
        g_wpa_private_key = private_key;
        g_wpa_private_key_len = private_key_len;
    }
    if (private_key_passwd && private_key_passwd_len > 0) {
        g_wpa_private_key_passwd = private_key_passwd;
        g_wpa_private_key_passwd_len = private_key_passwd_len;
    }
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
}

void esp_eap_client_clear_certificate_and_key(void)
{
    g_wpa_client_cert = NULL;
    g_wpa_client_cert_len = 0;
    g_wpa_private_key = NULL;
    g_wpa_private_key_len = 0;
    g_wpa_private_key_passwd = NULL;
    g_wpa_private_key_passwd_len = 0;
    os_free(g_wpa_pac_file);
    g_wpa_pac_file = NULL;
    g_wpa_pac_file_len = 0;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
}

esp_err_t esp_eap_client_set_ca_cert(const unsigned char *ca_cert, int ca_cert_len)
{
    if (ca_cert && ca_cert_len > 0) {
        g_wpa_ca_cert = ca_cert;
        g_wpa_ca_cert_len = ca_cert_len;
    }

    /* CA certs Set/updated, flushing current PMK cache */
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
}

void esp_eap_client_clear_ca_cert(void)
{
    g_wpa_ca_cert = NULL;
    g_wpa_ca_cert_len = 0;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
}

#define ANONYMOUS_ID_LEN_MAX 128
esp_err_t esp_eap_client_set_identity(const unsigned char *identity, int len)
{
    if (len <= 0 || len > ANONYMOUS_ID_LEN_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    if (g_wpa_anonymous_identity) {
        os_free(g_wpa_anonymous_identity);
        g_wpa_anonymous_identity = NULL;
    }

    g_wpa_anonymous_identity = (u8 *)os_zalloc(len);
    if (g_wpa_anonymous_identity == NULL) {
        eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
        return ESP_ERR_NO_MEM;
    }

    os_memcpy(g_wpa_anonymous_identity, identity, len);
    g_wpa_anonymous_identity_len = len;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
}

void esp_eap_client_clear_identity(void)
{
    if (!g_wpa_anonymous_identity) {
        return;
    }

    os_free(g_wpa_anonymous_identity);
    g_wpa_anonymous_identity = NULL;
    g_wpa_anonymous_identity_len = 0;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
}

#define USERNAME_LEN_MAX 128
esp_err_t esp_eap_client_set_username(const unsigned char *username, int len)
{
    if (len <= 0 || len > USERNAME_LEN_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    if (g_wpa_username) {
        os_free(g_wpa_username);
        g_wpa_username = NULL;
    }

    g_wpa_username = (u8 *)os_zalloc(len);
    if (g_wpa_username == NULL) {
        eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
        return ESP_ERR_NO_MEM;
    }

    os_memcpy(g_wpa_username, username, len);
    g_wpa_username_len = len;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
}

void esp_eap_client_clear_username(void)
{
    if (g_wpa_username) {
        os_free(g_wpa_username);
    }

    g_wpa_username = NULL;
    g_wpa_username_len = 0;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
}

esp_err_t esp_eap_client_set_password(const unsigned char *password, int len)
{
    if (len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (g_wpa_password) {
        os_free(g_wpa_password);
        g_wpa_password = NULL;
    }

    g_wpa_password = (u8 *)os_zalloc(len);
    if (g_wpa_password == NULL) {
        eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
        return ESP_ERR_NO_MEM;
    }

    os_memcpy(g_wpa_password, password, len);
    g_wpa_password_len = len;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
}

void esp_eap_client_clear_password(void)
{
    if (g_wpa_password) {
        os_free(g_wpa_password);
    }
    g_wpa_password = NULL;
    g_wpa_password_len = 0;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
}

esp_err_t esp_eap_client_set_new_password(const unsigned char *new_password, int len)
{
    if (len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (g_wpa_new_password) {
        os_free(g_wpa_new_password);
        g_wpa_new_password = NULL;
    }

    g_wpa_new_password = (u8 *)os_zalloc(len);
    if (g_wpa_new_password == NULL) {
        eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
        return ESP_ERR_NO_MEM;
    }

    os_memcpy(g_wpa_new_password, new_password, len);
    g_wpa_new_password_len = len;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
}

void esp_eap_client_clear_new_password(void)
{
    if (g_wpa_new_password) {
        os_free(g_wpa_new_password);
    }
    g_wpa_new_password = NULL;
    g_wpa_new_password_len = 0;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
}

esp_err_t esp_eap_client_set_disable_time_check(bool disable)
{
    s_disable_time_check = disable;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
    return ESP_OK;
}

bool wifi_sta_get_enterprise_disable_time_check(void)
{
    return s_disable_time_check;
}

esp_err_t esp_eap_client_get_disable_time_check(bool *disable)
{
    *disable = wifi_sta_get_enterprise_disable_time_check();
    return ESP_OK;
}

esp_err_t esp_eap_client_set_phase2_method(esp_eap_phase2_types type)
{
    switch (type) {
    case ESP_EAP_PHASE2_EAP:
        g_eap_phase2_type = "auth=EAP";
        break;
    case ESP_EAP_PHASE2_MSCHAPV2:
        g_eap_phase2_type = "auth=MSCHAPV2";
        break;
    case ESP_EAP_PHASE2_MSCHAP:
        g_eap_phase2_type = "auth=MSCHAP";
        break;
    case ESP_EAP_PHASE2_PAP:
        g_eap_phase2_type = "auth=PAP";
        break;
    case ESP_EAP_PHASE2_CHAP:
        g_eap_phase2_type = "auth=CHAP";
        break;
    case ESP_EAP_PHASE2_GTC:
        /* PEAP matches the "auth=" prefix. TTLS matches "autheap=" for a tunneled EAP method. */
        g_eap_phase2_type = "auth=GTC autheap=GTC";
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
    return ESP_OK;
}

/* The legacy TTLS enum is a separate type; the cast below is valid only while the values match. */
static_assert((int)ESP_EAP_PHASE2_EAP == (int)ESP_EAP_TTLS_PHASE2_EAP, "phase 2 enum mismatch");
static_assert((int)ESP_EAP_PHASE2_MSCHAPV2 == (int)ESP_EAP_TTLS_PHASE2_MSCHAPV2, "phase 2 enum mismatch");
static_assert((int)ESP_EAP_PHASE2_MSCHAP == (int)ESP_EAP_TTLS_PHASE2_MSCHAP, "phase 2 enum mismatch");
static_assert((int)ESP_EAP_PHASE2_PAP == (int)ESP_EAP_TTLS_PHASE2_PAP, "phase 2 enum mismatch");
static_assert((int)ESP_EAP_PHASE2_CHAP == (int)ESP_EAP_TTLS_PHASE2_CHAP, "phase 2 enum mismatch");
static_assert((int)ESP_EAP_PHASE2_GTC == (int)ESP_EAP_TTLS_PHASE2_GTC, "phase 2 enum mismatch");

esp_err_t esp_eap_client_set_ttls_phase2_method(esp_eap_ttls_phase2_types type)
{
    return esp_eap_client_set_phase2_method((esp_eap_phase2_types)type);
}

esp_err_t esp_eap_client_set_suiteb_192bit_certification(bool enable)
{
#ifdef CONFIG_SUITEB192
    g_wpa_suiteb_certification = enable;
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
    return ESP_OK;
#else
    return ESP_FAIL;
#endif
}

esp_err_t esp_eap_client_set_pac_file(const unsigned char *pac_file, int pac_file_len)
{
    if (pac_file && pac_file_len > -1) {
        if (pac_file_len < 512) { // The file contains less than 1 pac and is to be rewritten later
            g_wpa_pac_file = (u8 *)os_zalloc(512);
            if (g_wpa_pac_file == NULL) {
                return ESP_ERR_NO_MEM;
            }
            g_wpa_pac_file_len = 0;
        } else { // The file contains pac data
            g_wpa_pac_file = (u8 *)os_zalloc(pac_file_len);
            if (g_wpa_pac_file == NULL) {
                eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
                return ESP_ERR_NO_MEM;
            }
            os_memcpy(g_wpa_pac_file, pac_file, pac_file_len);
            g_wpa_pac_file_len = pac_file_len;
        }
    } else {
        return ESP_FAIL;
    }
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
}

esp_err_t esp_eap_client_set_fast_params(esp_eap_fast_config config)
{
    char config_for_supplicant[PHASE1_PARAM_STRING_LEN] = "";
    if ((config.fast_provisioning > -1) && (config.fast_provisioning <= 2)) {
        os_snprintf((char *) &config_for_supplicant, PHASE1_PARAM_STRING_LEN, "fast_provisioning=%d ", config.fast_provisioning);
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    if (config.fast_max_pac_list_len && config.fast_max_pac_list_len < 100) {
        os_snprintf((char *) &config_for_supplicant + strlen(config_for_supplicant),
                    PHASE1_PARAM_STRING_LEN - strlen(config_for_supplicant),
                    "fast_max_pac_list_len=%d ", config.fast_max_pac_list_len);
    } else if (config.fast_max_pac_list_len >= 100) {
        return ESP_ERR_INVALID_ARG;
    }
    if (config.fast_pac_format_binary) {
        os_strcat((char *) &config_for_supplicant, (const char *) "fast_pac_format=binary");
    }

    // Free the old buffer if it already exists
    if (g_wpa_phase1_options != NULL) {
        os_free(g_wpa_phase1_options);
    }
    g_wpa_phase1_options = (char *)os_zalloc(sizeof(config_for_supplicant));
    if (g_wpa_phase1_options == NULL) {
        eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
        return ESP_ERR_NO_MEM;
    }
    os_memcpy(g_wpa_phase1_options, &config_for_supplicant, sizeof(config_for_supplicant));
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
    return ESP_OK;

}

esp_err_t esp_eap_client_use_default_cert_bundle(bool use_default_bundle)
{
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    g_wpa_default_cert_bundle = use_default_bundle;
    if (use_default_bundle) {
        esp_crt_bundle_attach_fn = esp_crt_bundle_attach;
    } else {
        esp_crt_bundle_attach_fn = NULL;
    }
    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
    return ESP_OK;
#else
    return ESP_FAIL;
#endif
}

#define MAX_DOMAIN_MATCH_LEN 255 /* Maximum host name defined in RFC 1035 */
esp_err_t esp_eap_client_set_domain_name(const char *domain_name)
{
#ifdef CONFIG_TLS_INTERNAL_CLIENT
    return ESP_ERR_NOT_SUPPORTED;
#else
    int len = domain_name ? os_strnlen(domain_name, MAX_DOMAIN_MATCH_LEN + 1) : 0;
    if (len > MAX_DOMAIN_MATCH_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (g_wpa_domain_match && domain_name && os_strcmp(g_wpa_domain_match, domain_name) == 0) {
        return ESP_OK;
    }
    if (g_wpa_domain_match) {
        os_free(g_wpa_domain_match);
        g_wpa_domain_match = NULL;
    }

    if (!domain_name) {
        eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
        return ESP_OK;
    }
    g_wpa_domain_match = os_strdup(domain_name);
    if (!g_wpa_domain_match) {
        eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);
        return ESP_ERR_NO_MEM;
    }

    eloop_register_timeout(0, 0, config_changed_handler, NULL, NULL);

    return ESP_OK;
#endif
}

esp_err_t esp_eap_client_set_eap_methods(esp_eap_method_t methods)
{

    if ((methods & ~ESP_EAP_TYPE_ALL) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    g_eap_method_mask = methods;
    return ESP_OK;
}
