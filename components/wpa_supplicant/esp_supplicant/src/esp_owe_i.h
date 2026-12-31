/*
 * SPDX-FileCopyrightText: 2020-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ESP_OWE_H
#define ESP_OWE_H

/* Group 19 parameters are shared by the station and SoftAP OWE roles. */
#define OWE_DH_GRP19   19
#define OWE_PRIME_LEN  32

#ifdef CONFIG_OWE_STA

#include "esp_wifi_driver.h"

#define OWE_PMK_LEN    32
#define OWE_PMKID_LEN  16

void owe_deinit(void);
void esp_wifi_register_owe_cb(struct wpa_funcs *wpa_cb);

#endif /* CONFIG_OWE_STA */

#ifdef CONFIG_OWE_SOFTAP

#include "ap/hostapd.h"
#include "esp_wpa3_i.h"

struct owe_ap_key;
struct owe_ap_key_state;
struct sta_info;
struct owe_crypto_job {
    struct crypto_job_hdr hdr;
    struct owe_ap_key *key;
    u8 peer_addr[ETH_ALEN];
    u8 peer_pubkey[OWE_PRIME_LEN];
    u8 pmk[OWE_PRIME_LEN];
    int result;
};

/* Wi-Fi-task lifecycle and worker-owned cryptographic operations. */
struct owe_ap_key_state *esp_owe_key_start(void);
void esp_owe_key_detach(struct owe_ap_key_state *state);
void esp_owe_key_stop(struct owe_ap_key_state *state);
bool esp_owe_worker_poll(struct owe_ap_key_state *state);
void esp_owe_key_publish(void);
int esp_owe_post_job(struct owe_crypto_job *job);
void esp_owe_job_run(struct owe_crypto_job *job);
void esp_owe_job_free(struct owe_crypto_job *job);
void esp_owe_job_complete(struct hostapd_data *hapd, struct owe_crypto_job *job,
                          bool run_handshake);
void esp_owe_sta_clear_exchange(struct sta_info *sta);

/*
 * OWE_DHIE_LEN: DH Parameter element length for group 19 (secp256r1).
 *
 * Wire format (IEEE 802.11 Extension element):
 *   byte 1     WLAN_EID_EXTENSION
 *   byte 2     length of remainder (extension ID + group + pubkey), typically 35
 *   byte 3     WLAN_EID_EXT_OWE_DH_PARAM (extension element ID)
 *   bytes 4–5  DH group ID (little-endian), e.g. IANA_SECP256R1 (19)
 *   bytes 6–37 DH public key (32 octets for this group/key representation)
 *
 * Total = 2 + 35 = 37 octets.
 */
#define OWE_DHIE_LEN 37
#define OWE_IE_INIT_LEN (257 + OWE_DHIE_LEN) /* RSNE + DH IE */
struct wpabuf *esp_owe_build_assoc_resp_dhie(struct hostapd_data *hapd, const u8 *bssid, int *owe_ie_len);

#endif /* CONFIG_OWE_SOFTAP */
#endif /* ESP_OWE_H  */
