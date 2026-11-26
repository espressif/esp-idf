/*
 * hostapd / IEEE 802.11 Management
 * Copyright (c) 2002-2017, Jouni Malinen <j@w1.fi>
 *
 * This software may be distributed under the terms of the BSD license.
 * See README for more details.
 */

#include "utils/includes.h"
#include "utils/common.h"
#include "common/sae.h"
#include "common/ieee802_11_defs.h"
#ifdef ESP_SUPPLICANT
#include "esp_wifi_driver.h"
#endif /* ESP_SUPPLICANT */
#include "ap/wpa_auth.h"
#include "ap/hostapd.h"
#include "ap/sta_info.h"
#include "crypto/sha256.h"
#include "ap/pmksa_cache_auth.h"
#include "ap/comeback_token.h"
#include "crypto/random.h"
#ifdef ESP_SUPPLICANT
#include "esp_wpa3_i.h"
#include "esp_hostap.h"
#endif /* ESP_SUPPLICANT */

#if defined(ESP_SUPPLICANT) && defined(CONFIG_OWE_SOFTAP)
#include "crypto/crypto.h"
#include "ap/wpa_auth_i.h"
#include "esp_owe_i.h"
_Static_assert(sizeof(((struct sta_info *)0)->owe_peer_dh) == OWE_DHIE_LEN,
               "OWE peer-DH storage must match the wire element size");
#endif

#if defined(ESP_SUPPLICANT) && defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)

static void sae_set_state(struct sta_info *sta, enum sae_state state,
                          const char *reason)
{
    wpa_printf(MSG_DEBUG, "SAE: State %s -> %s for peer " MACSTR " (%s)",
               sae_state_txt(sta->sae->state), sae_state_txt(state),
               MAC2STR(sta->addr), reason);
    sta->sae->state = state;
}


static const char * sae_get_password(struct hostapd_data *hapd,
                     struct sta_info *sta,
                     const char *rx_id,
                     struct sae_pt **s_pt)
{
    const char *password = NULL;
    struct sae_pt *pt = NULL;

    if (!password) {
        password = hapd->conf->ssid.wpa_passphrase;
        pt = hapd->conf->ssid.pt;
    }

    if (s_pt) {
        *s_pt = pt;
    }

    return password;
}


static int sae_select_commit_pwe(struct hostapd_data *hapd,
                                 struct sta_info *sta, u16 status,
                                 const char **rx_id, int *use_pt,
                                 const char **password, struct sae_pt **pt)
{
    const char *id = NULL;
    const char *pw;
    struct sae_pt *selected_pt = NULL;
    int selected_use_pt = 0;

    if (sta->sae && sta->sae->tmp) {
        id = sta->sae->tmp->pw_id;
        selected_use_pt = sta->sae->h2e;
    }

    if (id && hapd->conf->sae_pwe != SAE_PWE_FORCE_HUNT_AND_PECK)
        selected_use_pt = 1;
    else if (status == WLAN_STATUS_SUCCESS)
        selected_use_pt = 0;
    else if (status == WLAN_STATUS_SAE_HASH_TO_ELEMENT)
        selected_use_pt = 1;

    pw = sae_get_password(hapd, sta, id, &selected_pt);
    if (!pw || (selected_use_pt && !selected_pt))
        return -1;

    *rx_id = id;
    *use_pt = selected_use_pt;
    *password = pw;
    *pt = selected_pt;
    return 0;
}


static struct wpabuf *auth_build_sae_commit(struct hostapd_data *hapd,
        struct sta_info *sta, int update, int status_code,
        bool prepared_by_worker)
{
    struct wpabuf *buf;
    const char *password;
    const char *rx_id;
    int use_pt;
    struct sae_pt *pt;

    if (sae_select_commit_pwe(hapd, sta, status_code, &rx_id, &use_pt,
                              &password, &pt) < 0) {
        wpa_printf(MSG_DEBUG, "SAE: No password available");
        return NULL;
    }

    if (update && !prepared_by_worker && use_pt &&
        sae_prepare_commit_pt(sta->sae, pt, hapd->own_addr, sta->addr,
                  NULL, NULL) < 0) {
        return NULL;
    }

    if (update && !prepared_by_worker && !use_pt &&
        sae_prepare_commit(hapd->own_addr, sta->addr,
                (u8 *) password, os_strlen(password),
                sta->sae) < 0) {
        wpa_printf(MSG_DEBUG, "SAE: Could not pick PWE");
        return NULL;
    }

    buf = wpabuf_alloc(SAE_COMMIT_MAX_LEN +
                       (rx_id ? 3 + os_strlen(rx_id) : 0));

    if (buf &&
        sae_write_commit(sta->sae, buf, sta->sae->tmp ?
                sta->sae->tmp->anti_clogging_token : NULL,
                rx_id) < 0) {
        wpabuf_free(buf);
        buf = NULL;
    }

    return buf;
}


/*
 * Return the same PWE selection used by auth_build_sae_commit() to the crypto
 * worker. Keeping selection in one helper prevents the worker from deriving a
 * different PWE than the Commit that the Wi-Fi task later serializes.
 */
#ifdef ESP_SUPPLICANT
int sae_offload_get_pwe_params(struct hostapd_data *hapd, struct sta_info *sta,
                               u16 status, bool *use_pt,
                               const u8 **password, size_t *password_len,
                               const struct sae_pt **pt)
{
    const char *rx_id;
    const char *pw;
    struct sae_pt *selected_pt;
    int selected_use_pt;

    if (sae_select_commit_pwe(hapd, sta, status, &rx_id, &selected_use_pt,
                              &pw, &selected_pt) < 0) {
        wpa_printf(MSG_DEBUG, "SAE: No password available for offload");
        return -1;
    }

    (void) rx_id;
    *use_pt = selected_use_pt;
    *password = (const u8 *) pw;
    *password_len = os_strlen(pw);
    *pt = selected_pt;
    return 0;
}
#endif /* ESP_SUPPLICANT */


static struct wpabuf *auth_build_sae_confirm(struct hostapd_data *hapd,
        struct sta_info *sta)
{
    struct wpabuf *buf;

    buf = wpabuf_alloc(SAE_CONFIRM_MAX_LEN);
    if (buf == NULL) {
        return NULL;
    }

    if (sae_write_confirm(sta->sae, buf) < 0) {
        wpabuf_free(buf);
        return NULL;
    }

    return buf;
}


static int auth_sae_send_commit(struct hostapd_data *hapd,
                                struct sta_info *sta,
                                const u8 *bssid, int update, int status_code,
                                bool prepared_by_worker)
{
    struct wpabuf *data;
    int reply_res;
    u16 status;

    data = auth_build_sae_commit(hapd, sta, update, status_code,
                                 prepared_by_worker);
    if (!data && sta->sae->tmp && sta->sae->tmp->pw_id) {
        return WLAN_STATUS_UNKNOWN_PASSWORD_IDENTIFIER;
    }
    if (data == NULL) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }

    if (sta->sae->tmp && sta->sae->h2e) {
        status = WLAN_STATUS_SAE_HASH_TO_ELEMENT;
    } else {
        status = WLAN_STATUS_SUCCESS;
    }

    reply_res = esp_send_sae_auth_reply(hapd, sta->addr, bssid, WLAN_AUTH_SAE, 1,
                                        status, wpabuf_head(data),
                                        wpabuf_len(data));

    wpabuf_free(data);
    return (reply_res == ESP_OK) ? WLAN_STATUS_SUCCESS : WLAN_STATUS_UNSPECIFIED_FAILURE;
}

static int auth_sae_send_confirm(struct hostapd_data *hapd,
                                 struct sta_info *sta,
                                 const u8 *bssid)
{
    struct wpabuf *data;
    int reply_res;

    data = auth_build_sae_confirm(hapd, sta);
    if (data == NULL) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }

#ifdef ESP_SUPPLICANT
    if (sta->sae_data)
        wpabuf_free(sta->sae_data);
    sta->sae_data = data;
    reply_res = 0;
    /* confirm is sent in later stage when all the required processing for a sta is done*/
#else
    wpabuf_free(data);
#endif /* ESP_SUPPLICANT */

    return reply_res;
}


static int use_sae_anti_clogging(struct hostapd_data *hapd)
{
    struct sta_info *sta;
    unsigned int open = 0;

    if (hapd->conf->sae_anti_clogging_threshold == 0) {
        return 1;
    }

    for (sta = hapd->sta_list; sta; sta = sta->next) {
        bool pending;

#ifdef ESP_SUPPLICANT
        pending = sta->crypto_busy ||
                  (sta->sae &&
                   (sta->sae->state == SAE_COMMITTED ||
                    sta->sae->state == SAE_CONFIRMED));
#else
        pending = sta->sae &&
                  (sta->sae->state == SAE_COMMITTED ||
                   sta->sae->state == SAE_CONFIRMED);
#endif /* ESP_SUPPLICANT */
        if (pending) {
            open++;
        }
        if (open >= hapd->conf->sae_anti_clogging_threshold) {
            return 1;
        }
    }

    /* In addition to already existing open SAE sessions, check whether
     * there are enough pending commit messages in the processing queue to
     * potentially result in too many open sessions. */
    if (open + dl_list_len(&hapd->sae_commit_queue) >=
        hapd->conf->sae_anti_clogging_threshold) {
        return 1;
    }

    return 0;
}


static int sae_check_big_sync(struct hostapd_data *hapd, struct sta_info *sta)
{
    if (sta->sae->sync > hapd->conf->sae_sync) {
        sae_set_state(sta, SAE_NOTHING, "Sync > dot11RSNASAESync");
        sta->sae->sync = 0;
        return -1;
    }
    return 0;
}


#ifdef ESP_SUPPLICANT
bool sae_offload_drop_excess_confirmed_sync(struct hostapd_data *hapd,
                                            struct sta_info *sta)
{
    return hapd && sta && sta->sae &&
           sta->sae->state == SAE_CONFIRMED &&
           sae_check_big_sync(hapd, sta) != 0;
}


#endif /* ESP_SUPPLICANT */


void sae_accept_sta(struct hostapd_data *hapd, struct sta_info *sta)
{
    sta->flags |= WLAN_STA_AUTH;

    sta->auth_alg = WLAN_AUTH_SAE;
    sta->sae->peer_commit_scalar_accepted = sta->sae->peer_commit_scalar;
    sta->sae->peer_commit_scalar = NULL;
    sae_set_state(sta, SAE_ACCEPTED, "Accept Confirm");
    /*
     * ESP SoftAP notifies the Wi-Fi driver after Confirm verification. The
     * candidate must not evict a live association's PMKSA until that
     * notification succeeds (or rollback would destroy the old cache entry).
     * The offload completion path installs the PMKSA on successful notify.
     */
#if !defined(ESP_SUPPLICANT) || !defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    wpa_auth_pmksa_add_sae(hapd->wpa_auth, sta->addr,
                           sta->sae->pmk, sta->sae->pmk_len,
                           sta->sae->pmkid, false, sta->sae->akmp);
#endif
}


static void sae_update_commit_h2e_mode(struct hostapd_data *hapd,
                                       struct sta_info *sta,
                                       u16 status_code)
{
    if (!hapd || !hapd->conf || !sta || !sta->sae || !sta->sae->tmp) {
        return;
    }
    if (sta->sae->tmp->pw_id &&
            hapd->conf->sae_pwe != SAE_PWE_FORCE_HUNT_AND_PECK) {
        sta->sae->h2e = 1;
    } else {
        sta->sae->h2e = status_code == WLAN_STATUS_SAE_HASH_TO_ELEMENT;
    }
}


static int sae_sm_step(struct hostapd_data *hapd, struct sta_info *sta,
                       const u8 *bssid, u8 auth_transaction, u16 status_code,
                       int allow_reuse, bool prepared_by_worker,
                       bool processed_by_worker, int *sta_removed)
{
    int ret = WLAN_STATUS_SUCCESS;
    *sta_removed = 0;

    if (auth_transaction != 1 && auth_transaction != 2) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }

    wpa_printf(MSG_DEBUG, "SAE: Peer " MACSTR " state=%s auth_trans=%u",
               MAC2STR(sta->addr), sae_state_txt(sta->sae->state),
               auth_transaction);
    switch (sta->sae->state) {
    case SAE_NOTHING:
        if (auth_transaction == 1) {
            sae_update_commit_h2e_mode(hapd, sta, status_code);
            ret = auth_sae_send_commit(hapd, sta, bssid,
                                       !allow_reuse, status_code,
                                       prepared_by_worker);

            if (ret) {
                return ret;
            }

            sae_set_state(sta, SAE_COMMITTED, "Sent Commit");

            if (!processed_by_worker && sae_process_commit(sta->sae) < 0) {
                return WLAN_STATUS_UNSPECIFIED_FAILURE;
            }

            sta->sae->sync = 0;
        } else {
            wpa_printf(MSG_DEBUG, "SAE confirm before commit");
        }
        break;
    case SAE_COMMITTED:
        if (auth_transaction == 1) {
            if (!processed_by_worker && sae_process_commit(sta->sae) < 0) {
                return WLAN_STATUS_UNSPECIFIED_FAILURE;
            }

            ret = auth_sae_send_confirm(hapd, sta, bssid);
            if (ret) {
                return ret;
            }
            sae_set_state(sta, SAE_CONFIRMED, "Sent Confirm");
            sta->sae->sync = 0;
        } else {
            /*
             * For infrastructure BSS, send the postponed Confirm from
             * Nothing -> Confirmed transition that was reduced to
             * Nothing -> Committed above.
             */
            ret = auth_sae_send_confirm(hapd, sta, bssid);
            if (ret) {
                return ret;
            }

            sae_set_state(sta, SAE_CONFIRMED, "Sent Confirm");

            /*
             * Since this was triggered on Confirm RX, run another
             * step to get to Accepted without waiting for
             * additional events.
             */
            return sae_sm_step(hapd, sta, bssid, auth_transaction,
                               WLAN_STATUS_SUCCESS, 0, false, false,
                               sta_removed);
        }
        break;
    case SAE_CONFIRMED:
        if (auth_transaction == 1) {
            if (sae_check_big_sync(hapd, sta)) {
                return WLAN_STATUS_SUCCESS;
            }
            sta->sae->sync++;

            ret = auth_sae_send_commit(hapd, sta, bssid, 1,
                    status_code, prepared_by_worker);

            if (ret) {
                return ret;
            }

            if (!processed_by_worker && sae_process_commit(sta->sae) < 0) {
                return WLAN_STATUS_UNSPECIFIED_FAILURE;
            }

            ret = auth_sae_send_confirm(hapd, sta, bssid);
            if (ret) {
                return ret;
            }

        } else {
            sta->sae->send_confirm = 0xffff;
            sae_accept_sta(hapd, sta);
        }
        break;
    case SAE_ACCEPTED:
        if (auth_transaction == 1) {
            wpa_printf(MSG_DEBUG, "SAE: Start reauthentication");
            ret = auth_sae_send_commit(hapd, sta, bssid, 1,
                    status_code, prepared_by_worker);
            if (ret) {
                return ret;
            }
            sae_set_state(sta, SAE_COMMITTED, "Sent Commit");

            if (!processed_by_worker && sae_process_commit(sta->sae) < 0) {
                return WLAN_STATUS_UNSPECIFIED_FAILURE;
            }

            sta->sae->sync = 0;
        } else {
            if (sae_check_big_sync(hapd, sta)) {
                return WLAN_STATUS_SUCCESS;
            }
            sta->sae->sync++;

            ret = auth_sae_send_confirm(hapd, sta, bssid);
            sae_clear_temp_data(sta->sae);
            if (ret) {
                return ret;
            }
        }
        break;
    default:
        wpa_printf(MSG_ERROR, "SAE: invalid state %d",
                   sta->sae->state);
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    return WLAN_STATUS_SUCCESS;
}


static int sae_status_success(struct hostapd_data *hapd, u16 status_code)
{
    enum sae_pwe sae_pwe = hapd->conf->sae_pwe;

    return ((sae_pwe == SAE_PWE_HUNT_AND_PECK ||
         sae_pwe == SAE_PWE_FORCE_HUNT_AND_PECK) &&
        status_code == WLAN_STATUS_SUCCESS) ||
        (sae_pwe == SAE_PWE_HASH_TO_ELEMENT &&
         (status_code == WLAN_STATUS_SAE_HASH_TO_ELEMENT)) ||
        (sae_pwe == SAE_PWE_BOTH &&
         (status_code == WLAN_STATUS_SUCCESS ||
          status_code == WLAN_STATUS_SAE_HASH_TO_ELEMENT));
}


static int sae_is_group_enabled(struct hostapd_data *hapd, int group)
{
    int *groups = hapd->conf->sae_groups;
    int default_groups[] = ESP_SUPPORTED_GROUPS_INIT;
    int i;

    if (!groups) {
        groups = default_groups;
    }

    for (i = 0; groups[i] > 0; i++) {
        if (groups[i] == group)
            return 1;
    }

    return 0;
}


static int check_sae_rejected_groups(struct hostapd_data *hapd,
				     struct sae_data *sae)
{
    const struct wpabuf *groups;
    size_t i, count, len;
    const u8 *pos;

    if (!sae->tmp)
        return 0;
    groups = sae->tmp->peer_rejected_groups;
    if (!groups)
        return 0;

    pos = wpabuf_head(groups);
    len = wpabuf_len(groups);
    if (len & 1) {
        wpa_printf(MSG_DEBUG,
                  "SAE: Invalid length of the Rejected Groups element payload: %zu",
                  len);
        return 1;
    }

    count = len / 2;
    for (i = 0; i < count; i++) {
        int enabled;
        u16 group;

        group = WPA_GET_LE16(pos);
        pos += 2;
        enabled = sae_is_group_enabled(hapd, group);
        wpa_printf(MSG_DEBUG, "SAE: Rejected group %u is %s",
                  group, enabled ? "enabled" : "disabled");
        if (enabled)
            return 1;
    }

    return 0;
}


/* ESP SoftAP offload bridge; keep the SAE state machine local to this file. */
void esp_sae_set_state(struct sta_info *sta, int state, const char *reason)
{
    sae_set_state(sta, (enum sae_state) state, reason);
}

int esp_sae_status_success(struct hostapd_data *hapd, u16 status_code)
{
    return sae_status_success(hapd, status_code);
}

int esp_sae_use_anti_clogging(struct hostapd_data *hapd)
{
    return use_sae_anti_clogging(hapd);
}

int esp_sae_check_rejected_groups(struct hostapd_data *hapd,
                                  struct sae_data *sae)
{
    return check_sae_rejected_groups(hapd, sae);
}

int esp_sae_sm_step(struct hostapd_data *hapd, struct sta_info *sta,
                    const u8 *bssid, u8 auth_transaction, u16 status_code,
                    int allow_reuse, bool prepared_by_worker,
                    bool processed_by_worker, int *sta_removed)
{
    return sae_sm_step(hapd, sta, bssid, auth_transaction, status_code,
                       allow_reuse, prepared_by_worker, processed_by_worker,
                       sta_removed);
}


int handle_auth_sae(struct hostapd_data *hapd, struct sta_info *sta,
                    u8 *buf, size_t len, u8 *bssid,
                    u16 auth_transaction, u16 status)
{
    u16 resp = WLAN_STATUS_SUCCESS;
    int sta_removed = 0;

#ifdef ESP_SUPPLICANT
    if (auth_transaction == SAE_MSG_COMMIT) {
        /*
         * SoftAP Commits must enter through wpa3_hostap_handle_auth(), which
         * queues them for deferred peer-point validation and worker crypto.
         * Calling this Confirm-only entry point on a Commit would otherwise
         * bypass that validation and run expensive EC operations on Wi-Fi IPC.
         */
        wpa_printf(MSG_ERROR,
                   "SAE: rejected Commit on Confirm-only authentication path");
        wpa3_sae_send_auth_reply_tail(hapd, sta, buf, len, bssid,
                                 auth_transaction,
                                 WLAN_STATUS_UNSPECIFIED_FAILURE, NULL);
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
#endif /* ESP_SUPPLICANT */

    /* Confirm (transaction 2) and unexpected transactions are cheap and are
     * always handled inline on the Wi-Fi task. */
    if (!sta->sae) {
        wpa_printf(MSG_DEBUG, "SAE: Unexpected Status Code %u", status);
        wpa3_sae_send_auth_reply_tail(hapd, sta, buf, len, bssid, auth_transaction,
                                 WLAN_STATUS_UNSPECIFIED_FAILURE, NULL);
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }

    if (auth_transaction == 2) {
        const u8 *var;
        size_t var_len;
        u16 peer_send_confirm;

        if (status != WLAN_STATUS_SUCCESS) {
            return WLAN_STATUS_SUCCESS;
        }

        var = buf;
        var_len = len;
        if (var_len < 2) {
            resp = WLAN_STATUS_UNSPECIFIED_FAILURE;
            goto reply;
        }

        peer_send_confirm = WPA_GET_LE16(var);

        if (sta->sae->state == SAE_ACCEPTED &&
                (peer_send_confirm <= sta->sae->rc ||
                 peer_send_confirm == 0xffff)) {
            wpa_printf(MSG_DEBUG,
                       "SAE: Silently ignore unexpected Confirm from peer "
                       MACSTR " (peer-send-confirm=%u Rc=%u)",
                       MAC2STR(sta->addr), peer_send_confirm, sta->sae->rc);
            return 0;
        }

        if (sae_check_confirm(sta->sae, buf, len) < 0) {
            wifi_event_ap_wrong_password_t evt = {0};
            resp = WLAN_STATUS_CHALLENGE_FAIL;
            os_memcpy(evt.mac, bssid, ETH_ALEN);
            esp_event_post(WIFI_EVENT, WIFI_EVENT_AP_WRONG_PASSWORD, &evt,
                           sizeof(evt), 0);
            goto reply;
        }
        sta->sae->rc = peer_send_confirm;

        resp = sae_sm_step(hapd, sta, bssid, auth_transaction, status, 0,
                           false, false, &sta_removed);
    } else {
        wpa_printf(MSG_ERROR,
                   "unexpected SAE authentication transaction %u (status=%u )",
                   auth_transaction, status);
        if (status != WLAN_STATUS_SUCCESS) {
            return WLAN_STATUS_SUCCESS;
        }
        resp = WLAN_STATUS_UNKNOWN_AUTH_TRANSACTION;
    }

reply:
    if (!sta_removed) {
        wpa3_sae_send_auth_reply_tail(hapd, sta, buf, len, bssid, auth_transaction,
                                 resp, NULL);
    }
    return resp;
}


#endif /* ESP_SUPPLICANT && CONFIG_SAE && CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT */

u16 wpa_res_to_status_code(enum wpa_validate_result res)
{
    switch (res) {
    case WPA_IE_OK:
        return WLAN_STATUS_SUCCESS;
    case WPA_INVALID_IE:
        return WLAN_STATUS_INVALID_IE;
    case WPA_INVALID_GROUP:
        return WLAN_STATUS_GROUP_CIPHER_NOT_VALID;
    case WPA_INVALID_PAIRWISE:
        return WLAN_STATUS_PAIRWISE_CIPHER_NOT_VALID;
    case WPA_INVALID_AKMP:
        return WLAN_STATUS_AKMP_NOT_VALID;
    case WPA_NOT_ENABLED:
        return WLAN_STATUS_INVALID_IE;
    case WPA_ALLOC_FAIL:
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    case WPA_MGMT_FRAME_PROTECTION_VIOLATION:
        return WLAN_STATUS_ROBUST_MGMT_FRAME_POLICY_VIOLATION;
    case WPA_INVALID_MGMT_GROUP_CIPHER:
        return WLAN_STATUS_CIPHER_REJECTED_PER_POLICY;
    case WPA_INVALID_MDIE:
        return WLAN_STATUS_INVALID_MDIE;
    case WPA_INVALID_PROTO:
        return WLAN_STATUS_INVALID_IE;
    case WPA_INVALID_PMKID:
        return WLAN_STATUS_INVALID_PMKID;
    case WPA_DENIED_OTHER_REASON:
        return WLAN_STATUS_ASSOC_DENIED_UNSPEC;
    }
    return WLAN_STATUS_INVALID_IE;
}

#if defined(ESP_SUPPLICANT) && defined(CONFIG_OWE_SOFTAP)

int wpa_auth_pmksa_add2(struct wpa_authenticator *wpa_auth, const u8 *addr,
                        const u8 *pmk, size_t pmk_len, const u8 *pmkid,
                        int session_timeout, int akmp, const u8 *dpp_pkhash)
{
    if (!wpa_auth || wpa_auth->conf.disable_pmksa_caching)
        return -1;

    struct rsn_pmksa_cache_entry *entry;

    wpa_hexdump_key(MSG_DEBUG, "RSN: Cache PMK (3)", pmk, pmk_len);
    entry = pmksa_cache_auth_add(wpa_auth->pmksa, pmk, pmk_len, pmkid,
                             NULL, 0, wpa_auth->addr, addr, session_timeout,
                             NULL, akmp);
    if (!entry)
        return -1;

    return 0;
}


#endif /* ESP_SUPPLICANT && CONFIG_OWE_SOFTAP */
