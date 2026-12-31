/*
 * SPDX-FileCopyrightText: 2019-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "utils/includes.h"

#include "utils/common.h"
#include "utils/eloop.h"
#include "crypto/sha1.h"
#include "common/ieee802_11_defs.h"
#include "common/ieee802_11_common.h"
#include "common/eapol_common.h"
#include "ap/wpa_auth.h"
#include "ap/ap_config.h"
#include "utils/wpa_debug.h"
#include "ap/hostapd.h"
#include "ap/wpa_auth_i.h"
#include "esp_wifi_driver.h"
#include "esp_wifi_types.h"
#include "esp_wpa3_i.h"
#include "esp_wps.h"
#include "esp_wps_i.h"

#include "rsn_supp/wpa.h"
#include "ap/sta_info.h"
#ifdef CONFIG_WPS_REGISTRAR
#include "ap/ieee802_1x.h"
#endif
#include "common/sae.h"
#include "ap/ieee802_11.h"
#define WIFI_PASSWORD_LEN_MAX 65

#ifdef CONFIG_OWE_SOFTAP
#include "crypto/crypto.h"
#include "ap/ieee802_11.h"
#include "esp_owe_i.h"
#endif

struct hostapd_data *global_hapd;

struct hostapd_data *hostapd_get_hapd_data(void)
{
    return global_hapd;
}
static bool authmode_has_wpa(uint8_t authmode)
{
    return (authmode == WIFI_AUTH_WPA_PSK || authmode == WIFI_AUTH_WPA_WPA2_PSK);
}

static bool authmode_has_rsn(uint8_t authmode)
{
    return (authmode == WIFI_AUTH_WPA2_PSK ||
            authmode == WIFI_AUTH_WPA_WPA2_PSK ||
            authmode == WIFI_AUTH_WPA3_PSK ||
            authmode == WIFI_AUTH_WPA2_WPA3_PSK ||
            authmode == WIFI_AUTH_OWE);
}

void *hostap_init(void)
{
    struct wifi_ssid *ssid;
    struct hostapd_data *hapd = NULL;
    struct wpa_auth_config *auth_conf;
    u16 spp_attrubute = 0;
    u16 pairwise_cipher;
    wifi_pmf_config_t pmf_cfg = {0};
    uint8_t authmode;
    uint8_t sae_ext = 0;
    ssid = esp_wifi_ap_get_prof_ap_ssid_internal();
    sae_ext = esp_wifi_ap_get_sae_ext_config_internal();

    hapd = (struct hostapd_data *)os_zalloc(sizeof(struct hostapd_data));

    if (hapd == NULL) {
        return NULL;
    }

    hapd->conf = (struct hostapd_bss_config *)os_zalloc(sizeof(struct hostapd_bss_config));

    if (hapd->conf == NULL) {
        os_free(hapd);
        return NULL;
    }

    auth_conf = (struct wpa_auth_config *)os_zalloc(sizeof(struct  wpa_auth_config));

    if (auth_conf == NULL) {
        goto fail;
    }

    hapd->conf->sae_pwe = esp_wifi_get_config_sae_pwe_h2e_internal(WIFI_IF_AP);
    auth_conf->wpa_group_rekey = esp_wifi_ap_get_gtk_rekeying_config_internal();
#define MIN_GTK_REKEYING_INTERVAL 60
    if (auth_conf->wpa_group_rekey && auth_conf->wpa_group_rekey < MIN_GTK_REKEYING_INTERVAL) {
        auth_conf->wpa_group_rekey = MIN_GTK_REKEYING_INTERVAL;
    }
#undef MIN_GTK_REKEYING_INTERVAL

    authmode = esp_wifi_ap_get_prof_authmode_internal();
    if (authmode_has_wpa(authmode)) {
        auth_conf->wpa |= WPA_PROTO_WPA;
    }
    if (authmode_has_rsn(authmode)) {
        auth_conf->wpa |= WPA_PROTO_RSN;
    }
    pairwise_cipher = esp_wifi_ap_get_prof_pairwise_cipher_internal();

#ifdef CONFIG_IEEE80211W
    if ((auth_conf->wpa & WPA_PROTO_RSN) == WPA_PROTO_RSN) {
        esp_wifi_get_pmf_config_internal(&pmf_cfg, WIFI_IF_AP);
        /* Use cipher as CCMP if pmf is enabled and TKIP is set */
        if (pmf_cfg.required && pairwise_cipher == WIFI_CIPHER_TYPE_TKIP) {
            pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
        }
    }
#endif /* CONFIG_IEEE80211W */
    if (esp_wifi_is_wpa3_compatible_mode_enabled(WIFI_IF_AP)) {
#ifdef CONFIG_WPA3_COMPAT
        auth_conf->rsn_override_omit_rsnxe = 1;
        hapd->conf->rsn_override_omit_rsnxe = 1;
        hapd->conf->rsn_override_key_mgmt = WPA_KEY_MGMT_SAE;
        hapd->conf->rsn_override_pairwise = WPA_CIPHER_CCMP;
        hapd->conf->rsn_override_mfp = MGMT_FRAME_PROTECTION_REQUIRED;
        auth_conf->rsn_override_key_mgmt = WPA_KEY_MGMT_SAE;
        auth_conf->rsn_override_pairwise = WPA_CIPHER_CCMP;
        auth_conf->rsn_override_mfp = MGMT_FRAME_PROTECTION_REQUIRED;
#else
        wpa_printf(MSG_ERROR, "ESP_WIFI_WPA3_COMPATIBLE_SUPPORT disabled, ignoring wpa3_compatible configuration");
#endif
    }
    /* TKIP is compulsory in WPA Mode */
    if (auth_conf->wpa == WPA_PROTO_WPA && pairwise_cipher == WIFI_CIPHER_TYPE_CCMP) {
        pairwise_cipher = WIFI_CIPHER_TYPE_TKIP_CCMP;
    }
    if (pairwise_cipher == WIFI_CIPHER_TYPE_TKIP) {
        auth_conf->wpa_group = WPA_CIPHER_TKIP;
        auth_conf->wpa_pairwise = WPA_CIPHER_TKIP;
        auth_conf->rsn_pairwise = WPA_CIPHER_TKIP;
    } else if (pairwise_cipher == WIFI_CIPHER_TYPE_CCMP) {
        auth_conf->wpa_group = WPA_CIPHER_CCMP;
        auth_conf->wpa_pairwise = WPA_CIPHER_CCMP;
        auth_conf->rsn_pairwise = WPA_CIPHER_CCMP;
    } else if (pairwise_cipher == WIFI_CIPHER_TYPE_GCMP256) {
        auth_conf->wpa_group = WPA_CIPHER_GCMP_256;
        auth_conf->wpa_pairwise = WPA_CIPHER_GCMP_256;
        auth_conf->rsn_pairwise = WPA_CIPHER_GCMP_256;
    } else if (pairwise_cipher == WIFI_CIPHER_TYPE_GCMP) {
        auth_conf->wpa_group = WPA_CIPHER_GCMP;
        auth_conf->wpa_pairwise = WPA_CIPHER_GCMP;
        auth_conf->rsn_pairwise = WPA_CIPHER_GCMP;
    } else {
        auth_conf->wpa_group = WPA_CIPHER_TKIP;
        auth_conf->wpa_pairwise = WPA_CIPHER_CCMP | WPA_CIPHER_TKIP;
        auth_conf->rsn_pairwise = WPA_CIPHER_CCMP | WPA_CIPHER_TKIP;
    }

    auth_conf->sae_pwe = hapd->conf->sae_pwe;
    auth_conf->wpa_key_mgmt = WPA_KEY_MGMT_PSK;
    auth_conf->eapol_version = EAPOL_VERSION;

    hapd->conf->sae_anti_clogging_threshold = SAE_ANTI_CLOGGING_THRESHOLD;
#ifdef CONFIG_IEEE80211W
    if (pmf_cfg.required && pmf_cfg.capable) {
        auth_conf->ieee80211w = MGMT_FRAME_PROTECTION_REQUIRED;
        auth_conf->wpa_key_mgmt = WPA_KEY_MGMT_PSK_SHA256;
        wpa_printf(MSG_DEBUG, "%s :pmf required", __func__);
    } else if (pmf_cfg.capable && !pmf_cfg.required) {
        auth_conf->ieee80211w = MGMT_FRAME_PROTECTION_OPTIONAL;
        auth_conf->wpa_key_mgmt = WPA_KEY_MGMT_PSK;
        wpa_printf(MSG_DEBUG, "%s : pmf optional", __func__);
    }
    if (auth_conf->ieee80211w != NO_MGMT_FRAME_PROTECTION) {
        switch (pairwise_cipher) {
        case WIFI_CIPHER_TYPE_CCMP:
            auth_conf->group_mgmt_cipher = WPA_CIPHER_AES_128_CMAC;
            break;
        case WIFI_CIPHER_TYPE_GCMP:
            auth_conf->group_mgmt_cipher = WPA_CIPHER_BIP_GMAC_128;
            break;
        case WIFI_CIPHER_TYPE_GCMP256:
            auth_conf->group_mgmt_cipher = WPA_CIPHER_BIP_GMAC_256;
            break;
        default:
            auth_conf->group_mgmt_cipher = WPA_CIPHER_AES_128_CMAC;
        }
    }
    if (authmode == WIFI_AUTH_WPA2_WPA3_PSK) {
        auth_conf->wpa_key_mgmt |= WPA_KEY_MGMT_SAE;
    }

    if (authmode == WIFI_AUTH_WPA3_PSK) {
        auth_conf->wpa_key_mgmt = WPA_KEY_MGMT_SAE;
    }
    if (authmode == WIFI_AUTH_WPA3_PSK && pairwise_cipher == WIFI_CIPHER_TYPE_GCMP256 && sae_ext) {
        auth_conf->wpa_key_mgmt = WPA_KEY_MGMT_SAE_EXT_KEY;
    }

#endif /* CONFIG_IEEE80211W */
    esp_wifi_ap_set_group_mgmt_cipher_internal(cipher_type_map_supp_to_public(auth_conf->group_mgmt_cipher));

#ifdef CONFIG_OWE_SOFTAP
    if (authmode == WIFI_AUTH_OWE) {
        auth_conf->wpa_key_mgmt = WPA_KEY_MGMT_OWE;
    }
#endif /* CONFIG_OWE_SOFTAP */

    spp_attrubute = esp_wifi_get_spp_attrubute_internal(WIFI_IF_AP);
    auth_conf->spp_sup.capable = ((spp_attrubute & WPA_CAPABILITY_SPP_CAPABLE) ? SPP_AMSDU_CAP_ENABLE : SPP_AMSDU_CAP_DISABLE);
    auth_conf->spp_sup.require = ((spp_attrubute & WPA_CAPABILITY_SPP_REQUIRED) ? SPP_AMSDU_REQ_ENABLE : SPP_AMSDU_REQ_DISABLE);

    memcpy(hapd->conf->ssid.ssid, ssid->ssid, ssid->len);
    hapd->conf->ssid.ssid_len = ssid->len;
    hapd->conf->wpa_key_mgmt = auth_conf->wpa_key_mgmt;
    hapd->conf->ssid.wpa_passphrase = (char *)os_zalloc(WIFI_PASSWORD_LEN_MAX);
    if (hapd->conf->ssid.wpa_passphrase == NULL) {
        goto fail;
    }

    os_snprintf(hapd->conf->ssid.wpa_passphrase, WIFI_PASSWORD_LEN_MAX,
                "%s", esp_wifi_ap_get_prof_password_internal());
    hapd->conf->ssid.wpa_passphrase[WIFI_PASSWORD_LEN_MAX - 1] = '\0';
    int max_sta = esp_wifi_ap_get_max_sta_conn();
    if (max_sta <= 0 || max_sta > WPA_AUTH_MAX_STA) {
        wpa_printf(MSG_WARNING, "hostap_init: Invalid max_sta %d from driver, clamping to 10", max_sta);
        max_sta = 10;
    }
    hapd->conf->max_num_sta = max_sta;
    auth_conf->transition_disable = esp_wifi_ap_get_transition_disable_internal();

    if (authmode != WIFI_AUTH_WPA3_PSK &&
            authmode != WIFI_AUTH_WPA2_WPA3_PSK &&
            !esp_wifi_is_wpa3_compatible_mode_enabled(WIFI_IF_AP) &&
            auth_conf->transition_disable) {
        auth_conf->transition_disable = 0;
        wpa_printf(MSG_DEBUG, "overriding transition_disable config with 0 as authmode is not WPA3/WPA2-WPA3/compatible");
    }

#ifdef CONFIG_SAE
    auth_conf->sae_require_mfp = 1;
#endif /* CONFIG_SAE */

    hapd->conf->ap_max_inactivity = 5 * 60;
    if (hostapd_setup_wpa_psk(hapd->conf) < 0) {
        wpa_printf(MSG_ERROR, "hostap_init: failed to derive SAE PT or WPA PSK");
        goto fail;
    }

    if (esp_wifi_get_macaddr_internal(WIFI_IF_AP, hapd->own_addr) != 0) {
        wpa_printf(MSG_ERROR, "hostap_init: Failed to get MAC address");
        goto fail;
    }

    hapd->wpa_auth = wpa_init(hapd->own_addr, auth_conf, NULL);
    if (hapd->wpa_auth == NULL) {
        goto fail;
    }

#if (defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)) || defined(CONFIG_OWE_SOFTAP)
    bool crypto_required = false;
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    crypto_required = authmode == WIFI_AUTH_WPA3_PSK ||
                      authmode == WIFI_AUTH_WPA2_WPA3_PSK ||
                      esp_wifi_is_wpa3_compatible_mode_enabled(WIFI_IF_AP);
#endif
#ifdef CONFIG_OWE_SOFTAP
    crypto_required = crypto_required ||
                      (hapd->conf->wpa_key_mgmt & WPA_KEY_MGMT_OWE);
#endif
    if (crypto_required) {
        if (wpa3_hostap_auth_init(hapd) != 0) {
            goto fail;
        }
    }
#endif

    esp_wifi_set_appie_internal(WIFI_APPIE_WPA, hapd->wpa_auth->wpa_ie, (uint16_t)hapd->wpa_auth->wpa_ie_len, 0);
    os_free(auth_conf);
    auth_conf = NULL;
    global_hapd = hapd;

    return (void *)hapd;
fail:
    if (hapd->wpa_auth) {
        wpa_deinit(hapd->wpa_auth);
        hapd->wpa_auth = NULL;
    }

    if (hapd->conf->ssid.wpa_passphrase != NULL) {
        forced_memzero(hapd->conf->ssid.wpa_passphrase, WIFI_PASSWORD_LEN_MAX);
        os_free(hapd->conf->ssid.wpa_passphrase);
    }
    if (auth_conf != NULL) {
        os_free(auth_conf);
    }
    hostapd_config_free_bss(hapd->conf);
    os_free(hapd);
    hapd = NULL;
    return NULL;
}

void hostapd_cleanup(struct hostapd_data *hapd)
{
    if (hapd == NULL) {
        return;
    }
    /* Detached crypto jobs are owned by the worker, not the STA list. */
    hostapd_free_stas(hapd);

    if (hapd->wpa_auth) {
        wpa_deinit(hapd->wpa_auth);
        hapd->wpa_auth = NULL;
    }

    if (hapd->conf) {
        forced_memzero(hapd->conf->ssid.wpa_passphrase, WIFI_PASSWORD_LEN_MAX);
        os_free(hapd->conf->ssid.wpa_passphrase);
        hostapd_config_free_bss(hapd->conf);
        hapd->conf = NULL;
    }

    os_free(hapd);
    global_hapd = NULL;

}

bool hostap_deinit(void *data)
{
    struct hostapd_data *hapd = (struct hostapd_data *)data;

    if (hapd == NULL) {
        return true;
    }

#if (defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)) || defined(CONFIG_OWE_SOFTAP)
    /* Detach the crypto worker before destroying the hostap instance. */
    if (!wpa3_hostap_auth_deinit(hapd)) {
        wpa_printf(MSG_ERROR, "hostap_deinit: failed to detach SAE/OWE crypto worker");
        return false;
    }
#endif /* CONFIG_SAE && CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT */

    /* Worker cleanup no longer depends on the hostap lifetime. */
    esp_wifi_unset_appie_internal(WIFI_APPIE_WPA);
    esp_wifi_unset_appie_internal(WIFI_APPIE_ASSOC_RESP);

#ifdef CONFIG_WPS_REGISTRAR
    wifi_ap_wps_disable_internal();
#endif

    hostapd_cleanup(hapd);

    return true;
}

int esp_wifi_build_rsnxe(struct hostapd_data *hapd, u8 *eid, size_t len)
{
    u8 *pos = eid;
    u16 capab = 0;
    size_t flen;

    if (!hapd || !hapd->conf || !hapd->wpa_auth || !eid) {
        return 0;
    }

    if (!(hapd->wpa_auth->conf.wpa & WPA_PROTO_RSN)) {
        return 0;
    }

    if (wpa_key_mgmt_sae(hapd->wpa_auth->conf.wpa_key_mgmt) &&
            (hapd->conf->sae_pwe == SAE_PWE_HASH_TO_ELEMENT
             || hapd->conf->sae_pwe == SAE_PWE_BOTH)) {
        capab |= BIT(WLAN_RSNX_CAPAB_SAE_H2E);
    }

    flen = 1;
    if (len < 2 + flen || !capab) {
        return 0; /* no supported extended RSN capabilities */
    }
    capab |= flen - 1; /* bit 0-3 = Field length (n - 1) */

    *pos++ = WLAN_EID_RSNX;
    *pos++ = flen;
    *pos++ = capab & 0x00ff;

    return pos - eid;
}

u16 esp_send_assoc_resp(struct hostapd_data *hapd, const u8 *addr,
                        u16 status_code, bool omit_rsnxe, int subtype)
{
#define ASSOC_RESP_LENGTH 20
    u8 buf[ASSOC_RESP_LENGTH];
    wifi_mgmt_frm_req_t *reply = NULL;
    int send_len = 0;
    bool owe_resp = false;
    int res = WLAN_STATUS_SUCCESS;

    if (!hapd || !hapd->conf || !hapd->wpa_auth || !addr) {
        wpa_printf(MSG_ERROR, "%s: invalid association response arguments",
                   __func__);
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }

#ifdef CONFIG_OWE_SOFTAP
    owe_resp = (status_code == WLAN_STATUS_SUCCESS) &&
               (hapd->conf->wpa_key_mgmt & WPA_KEY_MGMT_OWE) &&
               esp_wifi_ap_get_owe_config_internal();
#endif

    if (!omit_rsnxe && !owe_resp) {
        send_len = esp_wifi_build_rsnxe(hapd, buf, ASSOC_RESP_LENGTH);
    }

    if (!owe_resp &&
            esp_wifi_set_appie_internal(WIFI_APPIE_ASSOC_RESP, buf,
                                        send_len, 0) != 0) {
        wpa_printf(MSG_ERROR, "%s: failed to install association response IEs",
                   __func__);
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
#ifdef CONFIG_OWE_SOFTAP
    if (owe_resp) {
        int owe_ie_len = 0;
        struct wpabuf *owe_ie =
            esp_owe_build_assoc_resp_dhie(hapd, addr, &owe_ie_len);

        /*
         * The builder is authoritative for both OWE response forms:
         * fresh key exchange -> RSNE + DH Parameter element;
         * PMKSA reuse       -> RSNE carrying the selected PMKID only.
         */
        if (owe_ie_len <= 0 || !owe_ie) {
            wpa_printf(MSG_ERROR, "%s: failed to build OWE association response IEs",
                       __func__);
            wpabuf_free(owe_ie);
            return WLAN_STATUS_UNSPECIFIED_FAILURE;
        }
        if (esp_wifi_set_appie_internal(WIFI_APPIE_ASSOC_RESP,
                                        (uint8_t *)wpabuf_head(owe_ie),
                                        owe_ie_len, 0) != 0) {
            wpa_printf(MSG_ERROR,
                       "%s: failed to install OWE association response IEs",
                       __func__);
            wpabuf_free(owe_ie);
            return WLAN_STATUS_UNSPECIFIED_FAILURE;
        }
        wpabuf_free(owe_ie);
    }
#endif /* CONFIG_OWE_SOFTAP */

    reply = os_zalloc(sizeof(wifi_mgmt_frm_req_t) + sizeof(uint16_t));
    if (!reply) {
        wpa_printf(MSG_ERROR, "failed to allocate memory for assoc response");
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    reply->ifx = WIFI_IF_AP;
    reply->subtype = subtype;
    os_memcpy(reply->da, addr, ETH_ALEN);
    reply->data_len = sizeof(uint16_t);

    ((uint16_t *)reply->data)[0] = status_code;
    if (esp_wifi_send_mgmt_frm_internal(reply) != 0) {
        res = WLAN_STATUS_UNSPECIFIED_FAILURE;
        wpa_printf(MSG_INFO, "esp_send_assoc_resp_failed: send failed");
    }
#undef ASSOC_RESP_LENGTH
    os_free(reply);
    return res;
}

uint8_t wpa_status_to_reason_code(int status)
{
    switch (status) {
    case WLAN_STATUS_INVALID_IE:
        return WLAN_REASON_INVALID_IE;
    case WLAN_STATUS_GROUP_CIPHER_NOT_VALID:
        return WLAN_REASON_GROUP_CIPHER_NOT_VALID;
    case WLAN_STATUS_PAIRWISE_CIPHER_NOT_VALID:
        return WLAN_REASON_PAIRWISE_CIPHER_NOT_VALID;
    case WLAN_STATUS_AKMP_NOT_VALID:
        return WLAN_REASON_AKMP_NOT_VALID;
    case WLAN_STATUS_CIPHER_REJECTED_PER_POLICY:
        return WLAN_REASON_CIPHER_SUITE_REJECTED;
    case WLAN_STATUS_INVALID_PMKID:
        return WLAN_REASON_INVALID_PMKID;
    case WLAN_STATUS_INVALID_MDIE:
        return WLAN_REASON_INVALID_MDE;
    default:
        return WLAN_REASON_UNSPECIFIED;
    }
}

bool hostap_new_assoc_sta(struct sta_info *sta, uint8_t *bssid,
                          const struct hostap_assoc_sta_req *assoc_req,
                          bool *pmf_enable, u8 *pairwise_cipher, u8 *reason)
{
    struct hostapd_data *hapd = (struct hostapd_data*)esp_wifi_get_hostap_private_internal();
    enum wpa_validate_result res = WPA_IE_OK;
    int status = WLAN_STATUS_SUCCESS;
    bool omit_rsnxe = false;
#ifdef CONFIG_OWE_SOFTAP
    bool had_wpa_sm = sta && sta->wpa_sm;
    bool owe_started = false;
#endif

#ifdef CONFIG_WPA3_COMPAT
    uint8_t rsn_selection_variant_len = 0;
    uint8_t *rsn_selection_variant_ie = NULL;
#endif

    if (!hapd || !hapd->conf || !hapd->wpa_auth || !sta || !bssid ||
            !assoc_req || !assoc_req->wpa_ie || !pmf_enable ||
            !pairwise_cipher || !reason ||
            (assoc_req->rsnxe_len && !assoc_req->rsnxe)) {
        return false;
    }
    /* rsnxe_len covers the whole element, including the 2-octet header */
    if (assoc_req->rsnxe_len &&
            (assoc_req->rsnxe_len < 2 ||
             assoc_req->rsnxe[1] + 2 != assoc_req->rsnxe_len)) {
        wpa_printf(MSG_ERROR, "Invalid RSNXE length %u",
                   assoc_req->rsnxe_len);
        return false;
    }
    if (hapd->wpa_auth->conf.wpa) {
        if (sta->wpa_sm) {
            wpa_auth_sta_deinit(sta->wpa_sm);
            sta->wpa_sm = NULL;
        }
        sta->wpa_sm = wpa_auth_sta_init(hapd->wpa_auth, bssid);
        if (!sta->wpa_sm) {
            wpa_printf(MSG_ERROR, "WPA: unable to allocate state machine");
            status = WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
            goto send_resp;
        }

#ifdef CONFIG_WPA3_COMPAT
#define RSN_SELECTION_IE_OUI_LEN 4
#define RSN_SELECTION_IE_VARIANT_LEN 1
        if (assoc_req->rsn_selection_ie) {
            /*
             * The Wi-Fi driver validates the complete IE bounds before
             * exposing this pointer. Still validate the IE semantics here
             * before handing the variant to the WPA state machine.
             */
            if (assoc_req->rsn_selection_ie[0] !=
                    WLAN_EID_VENDOR_SPECIFIC ||
                    assoc_req->rsn_selection_ie[1] !=
                    RSN_SELECTION_IE_OUI_LEN +
                    RSN_SELECTION_IE_VARIANT_LEN ||
                    WPA_GET_BE32(&assoc_req->rsn_selection_ie[2]) !=
                    RSN_SELECTION_IE_VENDOR_TYPE) {
                wpa_printf(MSG_ERROR, "Invalid RSN Selection IE");
                status = WLAN_STATUS_INVALID_IE;
                goto send_resp;
            }
            rsn_selection_variant_len = RSN_SELECTION_IE_VARIANT_LEN;
            rsn_selection_variant_ie =
                &assoc_req->rsn_selection_ie[RSN_SELECTION_IE_OUI_LEN + 2];
        }

        wpa_auth_set_rsn_selection(sta->wpa_sm, rsn_selection_variant_ie,
                                   rsn_selection_variant_len);
#endif

        res = wpa_validate_wpa_ie(hapd->wpa_auth, sta->wpa_sm, assoc_req->wpa_ie,
                                  assoc_req->wpa_ie_len, assoc_req->rsnxe, assoc_req->rsnxe_len);
#ifdef CONFIG_SAE
        if (wpa_auth_uses_sae(sta->wpa_sm) && sta->sae &&
                sta->sae->state == SAE_ACCEPTED) {
            sta->wpa_sm->pmk_len = sta->sae->pmk_len;
            wpa_auth_add_sae_pmkid(sta->wpa_sm, sta->sae->pmkid);
        }
#endif /* CONFIG_SAE */

        status = wpa_res_to_status_code(res);

#ifdef CONFIG_SAE
        /*
         * Match hostapd's downgrade protection for sae_pwe=both: a STA
         * that advertises H2E support in RSNXE must not complete an SAE
         * association using Hunt-and-Peck.
         */
        if (status == WLAN_STATUS_SUCCESS &&
                hapd->conf->sae_pwe == SAE_PWE_BOTH &&
                sta->auth_alg == WLAN_AUTH_SAE &&
                sta->sae && !sta->sae->h2e &&
                assoc_req->rsnxe &&
                ieee802_11_rsnx_capab(assoc_req->rsnxe,
                                      WLAN_RSNX_CAPAB_SAE_H2E)) {
#ifdef CONFIG_WPA3_COMPAT
            /*
             * RSNXE is omitted from the Beacon in compatible mode and H2E
             * is advertised only in the RSNXE Override element. A STA that
             * does not parse the override uses Hunt-and-Peck while still
             * advertising H2E in its own RSNXE. Do not reject it.
             */
            if (hapd->conf->rsn_override_omit_rsnxe) {
                wpa_printf(MSG_INFO,
                           "SAE: " MACSTR
                           " indicates H2E support but authenticated without H2E - accepting in WPA3 compatible mode",
                           MAC2STR(sta->addr));
            } else
#endif /* CONFIG_WPA3_COMPAT */
            {
                wpa_printf(MSG_INFO,
                           "SAE: " MACSTR
                           " indicates H2E support but authenticated without H2E",
                           MAC2STR(sta->addr));
                status = WLAN_STATUS_UNSPECIFIED_FAILURE;
            }
        }
#endif /* CONFIG_SAE */

#ifdef CONFIG_OWE_SOFTAP
        uint8_t owe_enabled = esp_wifi_ap_get_owe_config_internal();
        if (status == WLAN_STATUS_SUCCESS &&
                (hapd->conf->wpa_key_mgmt & WPA_KEY_MGMT_OWE) &&
                sta->wpa_sm->wpa_key_mgmt == WPA_KEY_MGMT_OWE &&
                owe_enabled) {
            bool exact_owe_retry =
                had_wpa_sm && assoc_req->owe_dh &&
                assoc_req->owe_ie_len == OWE_DHIE_LEN - 2 &&
                sta->owe_peer_dh_len == OWE_DHIE_LEN &&
                sta->owe_pubkey && (sta->owe_job || sta->owe_pmk) &&
                os_memcmp(sta->owe_peer_dh, assoc_req->owe_dh,
                          OWE_DHIE_LEN) == 0;
            if (!exact_owe_retry) {
                esp_owe_sta_clear_exchange(sta);
            }
            owe_started = true;
            if ((!assoc_req->owe_dh || !assoc_req->owe_ie_len) &&
                    !wpa_auth_sta_get_pmksa(sta->wpa_sm)) {
                wpa_printf(MSG_ERROR,
                           "OWE: Association request missing DH Parameter element and PMKSA");
                status = WLAN_STATUS_AKMP_NOT_VALID;
            } else {
                status = owe_process_assoc_req(hapd, sta, assoc_req->owe_dh,
                                               assoc_req->owe_ie_len);
                if (status != WLAN_STATUS_SUCCESS) {
                    wpa_printf(MSG_ERROR,
                               "OWE: Failed to process assoc req status %d",
                               status);
                }
            }
        }
#endif /* CONFIG_OWE_SOFTAP */

send_resp:
        if (!assoc_req->rsnxe) {
            omit_rsnxe = true;
        }

#ifdef CONFIG_WPA3_COMPAT
        if (hapd->conf->rsn_override_omit_rsnxe) {
            omit_rsnxe = true;
        }
#endif

        if (esp_send_assoc_resp(hapd, bssid, status, omit_rsnxe, assoc_req->subtype) != WLAN_STATUS_SUCCESS) {
            status = WLAN_STATUS_AP_UNABLE_TO_HANDLE_NEW_STA;
        }

        if (status != WLAN_STATUS_SUCCESS) {
            *reason = wpa_status_to_reason_code(status);
            goto reject_assoc;
        }

        //Check whether AP uses Management Frame Protection for this connection
        *pmf_enable = wpa_auth_uses_mfp(sta->wpa_sm);
        *pairwise_cipher = GET_BIT_POSITION(sta->wpa_sm->pairwise);

        int assoc_res = 0;
#ifdef CONFIG_OWE_SOFTAP
        if (!owe_started && sta->owe_job) {
            esp_owe_sta_clear_exchange(sta);
        }
        if (!sta->owe_job)
#endif
        {
            assoc_res = wpa_auth_sta_associated(hapd->wpa_auth, sta->wpa_sm);
        }
        if (assoc_res != 0) {
            /*
             * A positive return means wpa_sm_step() completed a deferred
             * deinitialization and freed the candidate state machine.
             */
            if (assoc_res > 0) {
                sta->wpa_sm = NULL;
            }
            *reason = WLAN_REASON_UNSPECIFIED;
            goto reject_assoc;
        }
    }

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
    if (sta->wpa_sm && !wpa_auth_uses_sae(sta->wpa_sm)) {
        wpa3_hostap_auth_retire_sae(hapd, sta);
    }
#endif
#ifdef CONFIG_OWE_SOFTAP
    if (owe_started) {
        if (!sta->owe_pmksa_reused && sta->owe_pmk &&
                sta->wpa_sm && sta->wpa_sm->pmkid_set) {
            /*
             * New association is now committed. Cache the fresh PMK
             * opportunistically; cache allocation failure must not break
             * the active four-way handshake.
             */
            if (wpa_auth_pmksa_add2(hapd->wpa_auth, sta->addr,
                                    sta->owe_pmk, sta->owe_pmk_len,
                                    sta->wpa_sm->pmkid, 0,
                                    WPA_KEY_MGMT_OWE, NULL) < 0) {
                wpa_printf(MSG_WARNING,
                           "OWE: failed to cache accepted PMK");
            }
        }
        if (!sta->owe_pmksa_reused && assoc_req->owe_dh &&
                assoc_req->owe_ie_len == OWE_DHIE_LEN - 2) {
            os_memcpy(sta->owe_peer_dh, assoc_req->owe_dh,
                      OWE_DHIE_LEN);
            sta->owe_peer_dh_len = OWE_DHIE_LEN;
        } else {
            forced_memzero(sta->owe_peer_dh, sizeof(sta->owe_peer_dh));
            sta->owe_peer_dh_len = 0;
        }
    }
#endif
#ifdef CONFIG_WPS_REGISTRAR
    /* A successful WPA/SAE association retires the previous WPS exchange. */
    if (sta->wps_ie) {
        ieee802_1x_free_station(hapd, sta);
        wpabuf_free(sta->wps_ie);
        sta->wps_ie = NULL;
        sta->flags &= ~(WLAN_STA_WPS | WLAN_STA_MAYBE_WPS);
    }
#endif
    return true;

reject_assoc:
    if (sta->wpa_sm) {
        wpa_auth_sta_deinit(sta->wpa_sm);
        sta->wpa_sm = NULL;
    }
#ifdef CONFIG_OWE_SOFTAP
    if (owe_started || sta->owe_job) {
        esp_owe_sta_clear_exchange(sta);
    }
#endif
    return false;
}

#ifdef CONFIG_WPS_REGISTRAR
static void ap_free_sta_timeout(void *ctx, void *data)
{
    struct hostapd_data *hapd = (struct hostapd_data *)ctx;
    u8 *addr = (u8 *)data;
    struct sta_info *sta;

    sta = ap_get_sta(hapd, addr);
    if (sta) {
        ap_free_sta(hapd, sta);
    }
    os_free(addr);
}
#endif

/*
 * Runs on the Wi-Fi task. If an SAE crypto job is in flight for this STA,
 * the detached SAE context is owned by the job, not by sta,
 * so freeing the STA now is safe: the crypto completion handler re-looks up by
 * MAC, finds it gone, and frees the orphaned context itself.
 */
bool wpa_ap_remove(u8 *bssid)
{
    struct hostapd_data *hapd = hostapd_get_hapd_data();
    struct sta_info *sta;
    if (!hapd) {
        return false;
    }
    sta = ap_get_sta(hapd, bssid);
    if (!sta) {
        return false;
    }
#ifdef CONFIG_WPS_REGISTRAR
    if (wps_get_status() == WPS_STATUS_PENDING && wps_get_owner() == WPS_OWNER_REGISTRAR) {
        u8 *addr = os_malloc(ETH_ALEN);
        if (!addr) {
            return false;
        }
        os_memcpy(addr, bssid, ETH_ALEN);
        if (eloop_register_timeout(0, 10000, ap_free_sta_timeout, hapd, addr) != 0) {
            os_free(addr);
            return false;
        }
        return true;
    }
#endif /* CONFIG_WPS_REGISTRAR */
    ap_free_sta(hapd, sta);
    return true;
}
