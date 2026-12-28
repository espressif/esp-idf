/*
 * SPDX-FileCopyrightText: 2019-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "utils/includes.h"
#include "utils/common.h"
#include "utils/eloop.h"
#include "rsn_supp/wpa.h"
#include "rsn_supp/wpa_i.h"
#include "common/eapol_common.h"
#include "common/ieee802_11_defs.h"
#include "common/ieee802_11_common.h"
#include "rsn_supp/wpa_ie.h"
#include "ap/wpa_auth.h"
#include "ap/wpa_auth_i.h"
#include "ap/ap_config.h"
#include "ap/hostapd.h"
#include "esp_wpas_glue.h"
#include "esp_hostap.h"

#include "esp_system.h"
#include "crypto/crypto.h"
#include "crypto/sha1.h"
#include "crypto/aes_wrap.h"

#include "esp_wifi_driver.h"
#include "esp_private/wifi.h"
#include "esp_wpa3_i.h"
#include "esp_eap_client.h"
#include "esp_common_i.h"
#include "esp_owe_i.h"
#include "esp_roaming.h"

#include "esp_wps.h"
#include "esp_wps_i.h"
#include "eap_server/eap.h"
#include "eapol_auth/eapol_auth_sm.h"
#include "ap/ieee802_1x.h"
#include "ap/sta_info.h"
#include "wps/wps_defs.h"
#include "wps/wps.h"
#include "rsn_supp/pmksa_cache.h"

#ifdef CONFIG_DPP
#include "common/dpp.h"
#include "esp_dpp_i.h"
#endif

bool g_wpa_pmk_caching_disabled = 0;
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
/* Ethernet may use the OS services before Wi-Fi is initialized. */
const wifi_osi_funcs_t *wifi_funcs = WIFI_OSI_FUNCS_INITIALIZER();
#else
const wifi_osi_funcs_t *wifi_funcs;
#endif
struct wpa_funcs *wpa_cb;
bool g_wpa_config_changed;

void  wpa_install_key(enum wpa_alg alg, u8 *addr, int key_idx, int set_tx,
                      u8 *seq, size_t seq_len, u8 *key, size_t key_len, enum key_flag key_flag)
{
    esp_wifi_set_sta_key_internal(alg, addr, key_idx, set_tx, seq, seq_len, key, key_len, key_flag);
}

int  wpa_get_key(uint8_t *ifx, int *alg, u8 *addr, int *key_idx,
                 u8 *key, size_t key_len, enum key_flag key_flag)
{
    return esp_wifi_get_sta_key_internal(ifx, alg, addr, key_idx, key, key_len, key_flag);
}

/**
 * eapol_sm_notify_eap_success - Notification of external EAP success trigger
 * @sm: Pointer to EAPOL state machine allocated with eapol_sm_init()
 * @success: %TRUE = set success, %FALSE = clear success
 *
 * Notify the EAPOL state machine that external event has forced EAP state to
 * success (success = %TRUE). This can be cleared by setting success = %FALSE.
 *
 * This function is called to update EAP state when WPA-PSK key handshake has
 * been completed successfully since WPA-PSK does not use EAP state machine.
 */

/* fix buf for tx for now */
#define WPA_TX_MSG_BUFF_MAXLEN 200

void  wpa_sendto_wrapper(void *buffer, u16 len)
{
    esp_wifi_internal_tx(0, buffer, len);
}

void  wpa_deauthenticate(u8 reason_code)
{
    esp_wifi_deauthenticate_internal(reason_code);
}

int  wpa_config_profile(uint8_t *bssid)
{
    int ret = 0;

    if (esp_wifi_sta_prof_is_wpa_internal()) {
        wpa_set_profile(WPA_PROTO_WPA, esp_wifi_sta_get_prof_authmode_internal());
    } else if (esp_wifi_sta_prof_is_rsn_internal()) {
        wpa_set_profile(WPA_PROTO_RSN, esp_wifi_sta_get_prof_authmode_internal());
    } else if (esp_wifi_sta_prof_is_wapi_internal()) {
        wpa_set_profile(WPA_PROTO_WAPI, esp_wifi_sta_get_prof_authmode_internal());
    } else {
        ret = -1;
    }

    return ret;
}

int wpa_config_bss(uint8_t *bssid)
{
    int ret = 0;
    struct wifi_ssid *ssid = esp_wifi_sta_get_prof_ssid_internal();
    u8 mac[6];

    esp_wifi_get_macaddr_internal(0, mac);
    ret = wpa_set_bss(mac, bssid, esp_wifi_sta_get_pairwise_cipher_internal(), esp_wifi_sta_get_group_cipher_internal(),
                      (char *)esp_wifi_sta_get_prof_password_internal(), ssid->ssid, ssid->len);
    return ret;
}

void  wpa_config_assoc_ie(u8 proto, u8 *assoc_buf, u32 assoc_wpa_ie_len)
{
    if (proto == BIT(0)) {
        esp_wifi_set_appie_internal(WIFI_APPIE_WPA, assoc_buf, assoc_wpa_ie_len, 1);
    } else {
        esp_wifi_set_appie_internal(WIFI_APPIE_RSN, assoc_buf, assoc_wpa_ie_len, 1);
    }
}

void  wpa_neg_complete(void)
{
    esp_wifi_auth_done_internal();
}

bool  wpa_attach(void)
{
    bool ret = true;
    ret = wpa_sm_init();
    if (ret) {
        ret = (esp_wifi_register_eapol_txdonecb_internal(eapol_txcb) == ESP_OK);
    }
    esp_set_scan_ie();
#if CONFIG_ESP_WIFI_ENABLE_ROAMING_APP
    roam_init_app();
#endif
    return ret;
}

uint8_t  *wpa_ap_get_wpa_ie(size_t *ie_len)
{
    struct hostapd_data *hapd;

    if (!ie_len) {
        return NULL;
    }
    *ie_len = 0;

    hapd = (struct hostapd_data *)esp_wifi_get_hostap_private_internal();
    if (!hapd || !hapd->wpa_auth || !hapd->wpa_auth->wpa_ie) {
        return NULL;
    }

    *ie_len = hapd->wpa_auth->wpa_ie_len;
    return hapd->wpa_auth->wpa_ie;
}

#ifdef CONFIG_WPS_REGISTRAR
/* EAPOL dispatch is per association, not per AP-wide WPS setting. */
static bool wpa_ap_sta_uses_wps(const struct sta_info *sta, int wps_type)
{
    /* The WPS type/status globals are shared with the STA enrollee path;
     * only an AP registrar session may route EAPOL to 802.1X. */
    return sta && sta->wps_ie && sta->eapol_sm && !sta->wpa_sm &&
           (wps_type == WPS_TYPE_PBC || wps_type == WPS_TYPE_PIN) &&
           wps_get_owner() == WPS_OWNER_REGISTRAR;
}

#endif

bool wpa_ap_rx_eapol(void *hapd_data, void *sm_data,
                     u8 *data, size_t data_len)
{
    struct hostapd_data *hapd = (struct hostapd_data *)hapd_data;
    struct sta_info *sta = NULL;
    struct sta_info *iter;
    if (!hapd || !sm_data) {
        wpa_printf(MSG_DEBUG, "hapd=%p sta=%p", hapd, sm_data);
        return false;
    }
    /*
     * sm_data is an opaque pointer handed back by the driver and may refer
     * to a STA that was already freed. Validate it by pointer identity
     * against the live list instead of dereferencing it (an address-based
     * ap_get_sta() lookup would need sta->addr). The list is bounded by
     * max_num_sta (<= WPA_AUTH_MAX_STA), EAPOL is low-rate, and sta_list is
     * only modified on the Wi-Fi task, so no lock is needed here.
     */
    for (iter = hapd->sta_list; iter; iter = iter->next) {
        if (iter == sm_data) {
            sta = iter;
            break;
        }
    }
    if (!sta) {
        wpa_printf(MSG_DEBUG, "stale AP station pointer for EAPOL");
        return false;
    }
#ifdef CONFIG_WPS_REGISTRAR
    int wps_type = esp_wifi_get_wps_type_internal();

    /*
     * WPS being globally enabled does not make every station a WPS peer.
     * Route only the station's accepted WPS exchange to 802.1X. A newly
     * accepted WPA/SAE station must use its own WPA key state machine.
     */
    if (wpa_ap_sta_uses_wps(sta, wps_type)) {
        ieee802_1x_receive(hapd, sta->addr, data, data_len);
        return true;
    }
#endif
#ifdef CONFIG_OWE_SOFTAP
    if (sta->owe_job && !sta->owe_pmk) {
        return false;
    }
#endif
    if (!sta->wpa_sm) {
        wpa_printf(MSG_DEBUG, "AP: no current WPA/WPS EAPOL state for " MACSTR,
                   MAC2STR(sta->addr));
        return false;
    }
    wpa_receive(hapd->wpa_auth, sta->wpa_sm, data, data_len);
    return true;
}

void wpa_ap_get_peer_spp_msg(void *sm_data, bool *spp_cap, bool *spp_req)
{
    struct sta_info *sta = sm_data;

    if (!spp_cap || !spp_req) {
        return;
    }
    *spp_cap = false;
    *spp_req = false;

    if (!sta || !sta->wpa_sm) {
        return;
    }

    *spp_cap = sta->wpa_sm->spp_sup.capable;
    *spp_req = sta->wpa_sm->spp_sup.require;
}

bool wpa_deattach(void)
{
    struct wpa_sm *sm = &gWpaSm;
#if CONFIG_ESP_WIFI_ENABLE_ROAMING_APP
    roam_deinit_app();
#endif
    esp_wpa3_free_sae_data();
#ifdef CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
    if (sm->wpa_sm_eap_disable) {
        sm->wpa_sm_eap_disable();
    }
#endif
    if (sm->wpa_sm_wps_disable) {
        sm->wpa_sm_wps_disable();
    }
    esp_wifi_register_eapol_txdonecb_internal(NULL);

    wpa_sm_deinit();
    return true;
}

#ifdef CONFIG_DPP
int dpp_connect(uint8_t *bssid, bool pdr_done)
{
    int res = 0;
    if (!pdr_done) {
        if (esp_wifi_sta_get_prof_authmode_internal() == WPA3_AUTH_DPP) {
            res = esp_dpp_start_net_intro_protocol(bssid);
        }
    } else {
        res = wpa_config_bss(bssid);
        if (res) {
            wpa_printf(MSG_DEBUG, "Rejecting bss, validation failed");
            return res;
        }
        res = esp_wifi_sta_connect_internal(bssid);
    }
    return res;
}
#endif

static void wpa_config_reload(void)
{
    struct wpa_sm *sm = &gWpaSm;
    wpa_sm_pmksa_cache_flush(sm, NULL);
}

int wpa_sta_connect(uint8_t *bssid)
{
    /* use this API to set AP specific IEs during connection */
    int ret = 0;
    ret = wpa_config_profile(bssid);

    if (g_wpa_config_changed) {
        wpa_config_reload();
        g_wpa_config_changed = false;
    }
    if (ret == 0) {
        ret = wpa_config_bss(bssid);
        if (ret) {
            wpa_printf(MSG_DEBUG, "Rejecting bss, validation failed");
            return ret;
        }
    } else if (esp_wifi_sta_get_prof_authmode_internal() == NONE_AUTH) {
        esp_set_assoc_ie((uint8_t *)bssid, NULL, 0, false);
    }

#ifdef CONFIG_DPP
    struct wpa_sm *sm = &gWpaSm;
    if (sm->key_mgmt == WPA_KEY_MGMT_DPP) {
        ret = dpp_connect(bssid, false);
    } else
#endif
    {
        ret = esp_wifi_sta_connect_internal(bssid);
    }
    return ret;
}

void wpa_config_done(void)
{
    esp_set_scan_ie();
}

static int wpa_parse_wpa_ie_to_public(const u8 *wpa_ie, size_t wpa_ie_len,
                                      wifi_wpa_ie_t *data,
                                      int (*parse_fn)(const u8 *, size_t,
                                                      struct wpa_ie_data *))
{
    struct wpa_ie_data ie = {0};
    int ret;

    ret = parse_fn(wpa_ie, wpa_ie_len, &ie);
    data->proto = ie.proto;
    data->pairwise_cipher = cipher_type_map_supp_to_public(ie.pairwise_cipher);
    data->group_cipher = cipher_type_map_supp_to_public(ie.group_cipher);
    data->key_mgmt = ie.key_mgmt;
    data->capabilities = ie.capabilities;
    data->pmkid = ie.pmkid;
    data->mgmt_group_cipher = cipher_type_map_supp_to_public(ie.mgmt_group_cipher);
    data->rsnxe_capa = ie.rsnxe_capa;

    return ret;
}

int wpa_parse_wpa_ie_wrapper(const u8 *wpa_ie, size_t wpa_ie_len, wifi_wpa_ie_t *data)
{
    return wpa_parse_wpa_ie_to_public(wpa_ie, wpa_ie_len, data, wpa_parse_wpa_ie);
}

int wpa_parse_wpa_ie_scan_only_wrapper(const u8 *wpa_ie, size_t wpa_ie_len,
                                       wifi_wpa_ie_t *data)
{
    return wpa_parse_wpa_ie_to_public(wpa_ie, wpa_ie_len, data,
                                      wpa_parse_wpa_ie_scan_only);
}

static void wpa_sta_connected_cb(uint8_t *bssid)
{
    supplicant_sta_conn_handler(bssid);
}

static void wpa_sta_disconnected_cb(uint8_t reason_code)
{
    struct wpa_sm *sm = &gWpaSm;

    switch (reason_code) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_CLASS2_FRAME_FROM_NONAUTH_STA:
    case WIFI_REASON_CLASS3_FRAME_FROM_NONASSOC_STA:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_INVALID_PMKID:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_INVALID_MDE:
    case WIFI_REASON_INVALID_FTE:
        wpa_sta_clear_curr_pmksa();
        wpa_sm_notify_disassoc(sm);
#if defined(CONFIG_IEEE80211R)
        /* clear all ft auth related IEs so that next will be open auth */
        wpa_sta_clear_ft_auth_ie();
#endif
        break;
    default:
        if (g_wpa_pmk_caching_disabled) {
            wpa_sta_clear_curr_pmksa();
        }
        break;
    }

    sm->rx_replay_counter_set = 0;  //init state not intall replay counter value
    memset(sm->rx_replay_counter, 0, WPA_REPLAY_COUNTER_LEN);
    sm->wpa_ptk_rekey = 0;
    pmksa_cache_clear_current(sm);
    sm->sae_pk = false;
    sm->eapol1_count = 0;

    struct wps_sm_funcs *wps_sm_cb = wps_get_wps_sm_cb();
    if (wps_sm_cb && wps_sm_cb->wps_sm_notify_deauth) {
        wps_sm_cb->wps_sm_notify_deauth();
    }
#ifdef CONFIG_OWE_STA
    owe_deinit();
#endif /* CONFIG_OWE_STA */

    esp_wpa3_free_sae_data();
    supplicant_sta_disconn_handler(reason_code);
}

#ifdef CONFIG_ESP_WIFI_SOFTAP_SUPPORT

#ifdef CONFIG_WPS_REGISTRAR
static int check_n_add_wps_sta(struct hostapd_data *hapd, struct sta_info *sta_info, const u8 *ies, u8 ies_len, bool *pmf_enable, int subtype)
{
    struct wpabuf *wps_ie;
    int wps_type = esp_wifi_get_wps_type_internal();

    /* Condition for this, WPS is running and WPS IEs are part of assoc req */
    if ((wps_type == WPS_TYPE_DISABLE) || (wps_get_owner() != WPS_OWNER_REGISTRAR)) {
        return 0; /* No new WPS association. */
    }

    wps_ie = ieee802_11_vendor_ie_concat(ies, ies_len, WPS_DEV_OUI_WFA);
    if (!wps_ie) {
        return 0; /* No new WPS association. */
    }

    if (wps_type == WPS_TYPE_PBC) {
        if (esp_wps_registrar_check_pbc_overlap(hapd->wps)) {
            wpa_printf(MSG_DEBUG, "WPS: PBC session overlap detected");
            wpabuf_free(wps_ie);
            return -1;
        }
    }

    if (sta_info->wpa_sm) {
        wpa_auth_sta_deinit(sta_info->wpa_sm);
        sta_info->wpa_sm = NULL;
    }
    ieee802_1x_free_station(hapd, sta_info);
    wpabuf_free(sta_info->wps_ie);
    sta_info->wps_ie = wps_ie;
    sta_info->eapol_sm = ieee802_1x_alloc_eapol_sm(hapd, sta_info);
    if (!sta_info->eapol_sm) {
        wpa_printf(MSG_ERROR, "WPS: cannot allocate EAPOL state machine");
        wpabuf_free(sta_info->wps_ie);
        sta_info->wps_ie = NULL;
        return -1;
    }

    if (esp_send_assoc_resp(hapd, sta_info->addr, WLAN_STATUS_SUCCESS,
                            true, subtype) != WLAN_STATUS_SUCCESS) {
        ieee802_1x_free_station(hapd, sta_info);
        wpabuf_free(sta_info->wps_ie);
        sta_info->wps_ie = NULL;
        return -1;
    }
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    /* The WPS candidate is committed: discard obsolete SAE credentials,
     * including queued/detached crypto, only after successful association. */
    wpa3_hostap_auth_retire_sae(hapd, sta_info);
#endif
    return 1; /* A WPS Association Response was actually sent. */
}
#endif

#ifdef CONFIG_SAE
/* Same RSNXE decision as the normal (Re)Association Response path */
static bool hostap_omit_rsnxe(struct hostapd_data *hapd, const u8 *rsnxe)
{
#ifdef CONFIG_WPA3_COMPAT
    if (hapd && hapd->conf && hapd->conf->rsn_override_omit_rsnxe) {
        return true;
    }
#endif
    return !rsnxe;
}
#endif /* CONFIG_SAE */

/*
 * The driver bounds-checks the complete optional RSN Selection and OWE DH IEs
 * before calling wpa_ap_join(). Their backing buffers remain valid until return.
 * For RSN Selection, at least 2 + rsn_selection_ie[1] bytes are readable.
 * owe_dh_len is the Extension IE Length field, so owe_dhie has at least
 * 2 + owe_dh_len readable bytes. The supplicant validates the IE semantics.
 */
static bool hostap_sta_join(wpa_station_join_param_t *join)
{
    struct sta_info *sta_info = NULL;
    struct hostapd_data *hapd = hostapd_get_hapd_data();
    uint8_t reason = WLAN_REASON_PREV_AUTH_NOT_VALID;
    bool sta_created = false;

    if (!join || !join->sm || !join->bssid || !join->wpa_ie ||
            !join->pmf_enable || !join->pairwise_cipher ||
            (join->rsnxe_len && !join->rsnxe) ||
            (join->owe_dh_len && !join->owe_dhie)) {
        return false;
    }

    void **sta = join->sm;
    u8 *bssid = join->bssid;
    u8 *wpa_ie = join->wpa_ie;
    u8 *rsnxe = join->rsnxe;
    bool *pmf_enable = join->pmf_enable;
    uint8_t *pairwise_cipher = join->pairwise_cipher;
    uint8_t *rsn_selection_ie = join->rsn_selection_ie;
    uint8_t *owe_dhie = join->owe_dhie;
    int subtype = join->subtype;
    u16 rsnxe_len = join->rsnxe_len;
    u8 wpa_ie_len = join->wpa_ie_len;
    u8 owe_dh_len = join->owe_dh_len;

    if (!hapd) {
        goto fail;
    }

    if (*sta) {
        struct sta_info *old_sta = *sta;
        /*
         * Do not dereference an opaque driver station pointer until the
         * Wi-Fi-task-owned table confirms it is still the current entry.
         */
        if (ap_get_sta(hapd, bssid) != old_sta) {
            wpa_printf(MSG_ERROR, "AP: stale driver station pointer on join");
            return false;
        }
#ifdef CONFIG_SAE
        if (old_sta->crypto_busy || old_sta->sae_accepted) {
            wpa_printf(MSG_INFO, "Reject assoc request while SAE reauthentication is pending for station " MACSTR, MAC2STR(bssid));
            (void) esp_send_assoc_resp(hapd, bssid,
                                       WLAN_STATUS_ASSOC_REJECTED_TEMPORARILY,
                                       hostap_omit_rsnxe(hapd, rsnxe), subtype);
            return false;
        }
#endif /* CONFIG_SAE */
        sta_info = old_sta;
        goto process_existing_sta;
    }

    sta_info = ap_get_sta(hapd, bssid);
    if (!sta_info) {
        sta_info = ap_sta_add(hapd, bssid);
        if (!sta_info) {
            wpa_printf(MSG_ERROR, "failed to add station " MACSTR, MAC2STR(bssid));
            goto fail;
        }
        sta_created = true;
    }
#ifdef CONFIG_SAE
    if (sta_info->crypto_busy || sta_info->sae_accepted) {
        wpa_printf(MSG_INFO, "Reject assoc request while SAE reauthentication is pending for station "MACSTR, MAC2STR(bssid));
        if (esp_send_assoc_resp(hapd, bssid, WLAN_STATUS_ASSOC_REJECTED_TEMPORARILY, hostap_omit_rsnxe(hapd, rsnxe), subtype) != WLAN_STATUS_SUCCESS) {
            goto fail;
        }
        return false;
    }
#endif /* CONFIG_SAE */

process_existing_sta:
    ; /* Label must precede a statement in C11, not a declaration. */

#ifdef CONFIG_WPS_REGISTRAR
    int wps_res = check_n_add_wps_sta(hapd, sta_info, wpa_ie,
                                      wpa_ie_len, pmf_enable, subtype);
    if (wps_res < 0) {
        goto fail;
    }
    if (wps_res > 0) {
        goto done;
    }
#endif

    struct hostap_assoc_sta_req assoc_req = {
        .wpa_ie = wpa_ie,
        .wpa_ie_len = wpa_ie_len,
        .rsnxe = rsnxe,
        .rsnxe_len = rsnxe_len,
        .subtype = subtype,
        .rsn_selection_ie = rsn_selection_ie,
        .owe_dh = owe_dhie,
        .owe_ie_len = owe_dh_len,
    };
    if (hostap_new_assoc_sta(sta_info, bssid, &assoc_req, pmf_enable,
                             pairwise_cipher, &reason)) {
        goto done;
    } else {
        goto fail;
    }
done:
    *sta = sta_info;
    return true;

fail:
    /*
     * Do not retain a station-table entry that was allocated solely for an
     * Association Request which failed before it could be published back to
     * the driver. Driver-owned entries follow the normal removal path.
     */
    if (sta_created && sta_info) {
        ap_free_sta(hapd, sta_info);
        sta_info = NULL;
    }
    esp_wifi_ap_deauth_internal(bssid, reason);
    return false;
}

#endif

int esp_supplicant_init(void)
{
    int ret = ESP_OK;

    wifi_funcs = WIFI_OSI_FUNCS_INITIALIZER();
    if (!wifi_funcs) {
        return ESP_ERR_NOT_FOUND;
    }
    wpa_cb = (struct wpa_funcs *)os_zalloc(sizeof(struct wpa_funcs));
    if (!wpa_cb) {
        return ESP_ERR_NO_MEM;
    }

    /*
     * The driver invokes all registered wpa_cb callbacks synchronously on
     * the Wi-Fi task, which owns AP station and WPA/SAE state. Callback
     * buffers are borrowed and valid through return. Before wpa_ap_deinit(),
     * the driver quiesces other AP callbacks and stops using the borrowed
     * WPA IE from wpa_ap_get_wpa_ie().
     */
    wpa_cb->wpa_sta_init       = wpa_attach;
    wpa_cb->wpa_sta_deinit     = wpa_deattach;
    wpa_cb->wpa_sta_rx_eapol   = wpa_sm_rx_eapol;
    wpa_cb->wpa_sta_connect    = wpa_sta_connect;
    wpa_cb->wpa_sta_connected_cb    = wpa_sta_connected_cb;
    wpa_cb->wpa_sta_disconnected_cb = wpa_sta_disconnected_cb;
    wpa_cb->wpa_sta_in_4way_handshake = wpa_sta_in_4way_handshake;

#ifdef CONFIG_ESP_WIFI_SOFTAP_SUPPORT
    wpa_cb->wpa_ap_join       = hostap_sta_join;
    wpa_cb->wpa_ap_remove     = wpa_ap_remove;
    wpa_cb->wpa_ap_get_wpa_ie = wpa_ap_get_wpa_ie;
    wpa_cb->wpa_ap_rx_eapol   = wpa_ap_rx_eapol;
    wpa_cb->wpa_ap_get_peer_spp_msg  = wpa_ap_get_peer_spp_msg;
    wpa_cb->wpa_ap_init       = hostap_init;
    wpa_cb->wpa_ap_deinit     = hostap_deinit;
#endif

    wpa_cb->wpa_config_parse_string  = wpa_config_parse_string;
    wpa_cb->wpa_parse_wpa_ie  = wpa_parse_wpa_ie_wrapper;
    wpa_cb->wpa_parse_wpa_ie_scan_only = wpa_parse_wpa_ie_scan_only_wrapper;
    wpa_cb->wpa_config_bss = NULL;//wpa_config_bss;
    wpa_cb->wpa_michael_mic_failure = wpa_michael_mic_failure;
    wpa_cb->wpa_config_done = wpa_config_done;
    wpa_cb->wpa_sta_clear_curr_pmksa = wpa_sta_clear_curr_pmksa;
    wpa_cb->wpa_config_reload = wpa_config_reload;

#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    /* Joining a loop that Ethernet already runs can fail. Do it before any
     * callback table is published; the eloop_init() below is then a no-op. */
    if (eloop_init() < 0) {
        wpa_printf(MSG_ERROR, "Failed to initialize shared supplicant eloop");
        os_free(wpa_cb);
        wpa_cb = NULL;
        return ESP_ERR_NO_MEM;
    }
#endif

    esp_wifi_register_wpa3_ap_cb(wpa_cb);
    esp_wifi_register_wpa3_cb(wpa_cb);
#ifdef CONFIG_OWE_STA
    esp_wifi_register_owe_cb(wpa_cb);
#endif /* CONFIG_OWE_STA */

    eloop_init();
    ret = esp_supplicant_common_init(wpa_cb);

    if (ret != 0) {
        /* esp_wifi_init() propagates this error to wifi_deinit_internal() which calls
         * esp_supplicant_deinit(); that path runs eloop_destroy() for eloop cleanup.
         */
        os_free(wpa_cb);
        wpa_cb = NULL;
        return ret;
    }

    esp_wifi_register_wpa_cb_internal(wpa_cb);

#if CONFIG_ESP_WIFI_WAPI_PSK
    ret =  esp_wifi_internal_wapi_init();
#endif

    return ret;
}

int esp_supplicant_deinit(void)
{
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    int ret;
#endif

    esp_supplicant_common_deinit();
    esp_supplicant_unset_all_appie();
#if !CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    eloop_destroy();
#endif
    /* wpa_cb is freed by esp_wifi_unregister_wpa_cb_internal() */
    wpa_cb = NULL;
#if CONFIG_ESP_WIFI_WAPI_PSK
    esp_wifi_internal_wapi_deinit();
#endif
#if CONFIG_ESP_SUPPLICANT_SHARED_ELOOP
    /* Stop Wi-Fi callbacks before dropping the Wi-Fi eloop owner. If Ethernet
     * keeps the loop alive, a late Wi-Fi callback must not queue work that
     * would then run on the Ethernet fallback task. */
    ret = esp_wifi_unregister_wpa_cb_internal();
    eloop_destroy();
    return ret;
#else
    return esp_wifi_unregister_wpa_cb_internal();
#endif
}

esp_err_t esp_supplicant_disable_pmk_caching(bool disable)
{
    g_wpa_pmk_caching_disabled = disable;
    return ESP_OK;
}
