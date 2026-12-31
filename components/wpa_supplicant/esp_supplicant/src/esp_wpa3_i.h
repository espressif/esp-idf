/*
 * SPDX-FileCopyrightText: 2019-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef ESP_WPA3_H
#define ESP_WPA3_H

#include "sdkconfig.h"
#include "esp_wifi_driver.h"
#include <stdbool.h>
#include <stdint.h>

#define ESP_PRIMARY_SUPPORTED_GROUP 19
#define ESP_SUPPORTED_GROUPS_INIT { ESP_PRIMARY_SUPPORTED_GROUP, 0 }

static inline uint16_t esp_get_default_group(void)
{
    return ESP_PRIMARY_SUPPORTED_GROUP;
}

#ifdef CONFIG_WPA3_SAE

void esp_wifi_register_wpa3_cb(struct wpa_funcs *wpa_cb);
void esp_wpa3_free_sae_data(void);

#else /* CONFIG_WPA3_SAE */

static inline void esp_wifi_register_wpa3_cb(struct wpa_funcs *wpa_cb)
{
    wpa_cb->wpa3_build_sae_msg = NULL;
    wpa_cb->wpa3_parse_sae_msg = NULL;
}

static inline void esp_wpa3_free_sae_data(void)
{
}

#endif /* CONFIG_WPA3_SAE */

#if (defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)) || defined(CONFIG_OWE_SOFTAP)
enum SIG_WPA3_TASK {
    SIG_SAE_CRYPTO_JOB,
    SIG_OWE_CRYPTO_JOB,
    SIG_TASK_MAX
};

typedef struct {
    uint32_t id;
    uintptr_t data;
} wpa3_hostap_auth_event_t;

enum crypto_job_type {
    CRYPTO_JOB_SAE,
    CRYPTO_JOB_OWE
};

struct crypto_job_hdr {
    enum crypto_job_type type;
};

#define WPA3_HOSTAP_HANDLE_AUTH_TASK_STACK_SIZE  (6144)
#define WPA3_HOSTAP_HANDLE_AUTH_TASK_PRIORITY    (19)
#define WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH          (10)
#define WPA3_HOSTAP_SAE_DONE_QUEUE_DEPTH         WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH
int wpa3_hostap_auth_init(void *data);
bool wpa3_hostap_auth_deinit(void *data);
#endif

/* AP-side SAE definitions require SoftAP-SAE; CONFIG_SAE alone may be set
 * for PASN. The #else branch provides a no-op registration stub for
 * PASN-only (SoftAP-disabled) builds. */
#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
struct sae_data;
struct sae_pt;
/*
 * A self-contained unit of SAE public-key work handed to the SAE crypto worker
 * task. It carries a detached peer SAE context and job-owned copies of the
 * Commit body and password. The selected H2E PT is a read-only borrow from
 * hapd->conf; its ownership transfers to the retiring worker if teardown
 * cannot join it within the deadline. The worker never dereferences sta_info or
 * hostapd_data. The Wi-Fi task owns the job before it is queued and again once
 * it is returned on the done queue; the worker owns it in between.
 */
struct sae_crypto_job {
    struct crypto_job_hdr hdr;
    struct sae_data *sae;       /* detached sta->sae; owned by the job in flight */
    u8 peer_addr[ETH_ALEN];
    u8 own_addr[ETH_ALEN];
    u64 generation;             /* must match sta->crypto_gen on completion */
    u16 status;
    int allow_reuse;
    bool need_prepare;          /* run sae_prepare_commit[_pt] (PWE + own commit) */
    bool need_process;          /* run sae_process_commit (shared key derivation) */
    bool sta_created;           /* STA entry was created for this authentication attempt */
    bool use_pt;                /* H2E: use the precomputed PT */
    const struct sae_pt *pt;    /* read-only PT, retained through worker exit */
    const u8 *password;         /* points into the job-owned tail allocation */
    size_t password_len;
    /* Verified token inside msg[]; consumed only after worker EC validation. */
    size_t token_offset;
    size_t token_len;          /* zero when no token was presented */
    int result;                 /* 0 == OK, <0 == crypto failure */
    size_t len;                 /* length of msg[] */
    u8 msg[];                   /* original Commit body, for the Phase 3 reply tail */
};

/* Time from an accepted Commit to completing SAE authentication. */
#define WPA3_HOSTAP_SAE_PENDING_TIMEOUT_SEC       (10)

struct hostapd_data;
struct sta_info;
struct wpabuf;

void esp_sae_set_state(struct sta_info *sta, int state, const char *reason);
int esp_sae_status_success(struct hostapd_data *hapd, u16 status_code);
int esp_sae_use_anti_clogging(struct hostapd_data *hapd);
int esp_sae_check_rejected_groups(struct hostapd_data *hapd,
                                  struct sae_data *sae);
int esp_sae_sm_step(struct hostapd_data *hapd, struct sta_info *sta,
                    const u8 *bssid, u8 auth_transaction, u16 status_code,
                    int allow_reuse, bool prepared_by_worker,
                    bool processed_by_worker, int *sta_removed);
void wpa3_sae_send_auth_reply_tail(struct hostapd_data *hapd,
                                   struct sta_info *sta, u8 *buf, size_t len,
                                   u8 *bssid, u16 auth_transaction, u16 resp,
                                   struct wpabuf *data);

int sae_offload_get_pwe_params(struct hostapd_data *hapd, struct sta_info *sta,
                               u16 status, bool *use_pt,
                               const u8 **password, size_t *password_len,
                               const struct sae_pt **pt);
bool sae_offload_drop_excess_confirmed_sync(struct hostapd_data *hapd,
                                            struct sta_info *sta);
void wpa3_hostap_auth_cancel_pending_timeout(struct hostapd_data *hapd,
                                             struct sta_info *sta);

/* Retire superseded SAE state only after a non-SAE association commits. */
void wpa3_hostap_auth_retire_sae(struct hostapd_data *hapd,
                                 struct sta_info *sta);

void esp_wifi_register_wpa3_ap_cb(struct wpa_funcs *wpa_cb);

#else /* CONFIG_SAE && CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT */

static inline void esp_wifi_register_wpa3_ap_cb(struct wpa_funcs *wpa_cb)
{
    wpa_cb->wpa3_hostap_handle_auth = NULL;
}

#endif /* CONFIG_SAE && CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT */
#endif /* ESP_WPA3_H */
