/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "sdkconfig.h"

#if defined(CONFIG_ESP_WIFI_SOFTAP_SUPPORT) && \
    (defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT) || defined(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP))
#include <stdatomic.h>
#include "utils/includes.h"
#include "utils/common.h"
#include "utils/eloop.h"
#include "crypto/crypto.h"
#include "crypto/sha256.h"
#include "common/wpa_common.h"
#include "common/sae.h"
#include "common/ieee802_11_defs.h"
#include "ap/hostapd.h"
#include "ap/sta_info.h"
#include "ap/wpa_auth.h"
#include "ap/wpa_auth_i.h"
#include "esp_wifi_driver.h"
#include "esp_owe_i.h"
#include "esp_wpa3_i.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
/* The supplicant fault-injection macro is not used by this test file. */
#ifdef TEST_FAIL
#undef TEST_FAIL
#endif
#include "unity.h"
#include "test_wpa_supplicant_common.h"

extern struct wpa_funcs *wpa_cb;

#if defined(CONFIG_OWE_SOFTAP) || (defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT) && defined(CONFIG_ESP_WIFI_ENABLE_SAE_H2E))
/* One-shot linker-wrapper stalls, with a deadline even if the test aborts.
 * The actual production primitive still runs after the test releases it. */
struct crypto_stall {
    atomic_bool armed;
    atomic_bool release;
    atomic_bool entered;
    atomic_bool freed;
    atomic_uintptr_t object;
};

static void arm_stall(struct crypto_stall *stall)
{
    atomic_store(&stall->release, false);
    atomic_store(&stall->entered, false);
    atomic_store(&stall->freed, false);
    atomic_store(&stall->object, 0);
    atomic_store(&stall->armed, true);
}

static void stall_once(struct crypto_stall *stall, const void *object)
{
    if (!atomic_exchange(&stall->armed, false)) {
        return;
    }
    atomic_store(&stall->object, (uintptr_t)object);
    atomic_store(&stall->entered, true);
    const int64_t deadline = esp_timer_get_time() + 20000000;
    while (!atomic_load(&stall->release) && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }
}

static bool wait_stall_flag(atomic_bool *flag)
{
    const int64_t deadline = esp_timer_get_time() + 8000000;
    while (!atomic_load(flag) && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20) + 1);
    }
    return atomic_load(flag);
}
#endif

#ifdef CONFIG_OWE_SOFTAP
static struct crypto_stall owe_stall;
struct wpabuf *__real_crypto_ecdh_set_peerkey(struct crypto_ecdh *ecdh, int inc_y,
                                              const u8 *key, size_t len);
struct wpabuf *__wrap_crypto_ecdh_set_peerkey(struct crypto_ecdh *ecdh, int inc_y,
                                              const u8 *key, size_t len)
{
    stall_once(&owe_stall, ecdh);
    return __real_crypto_ecdh_set_peerkey(ecdh, inc_y, key, len);
}

void __real_crypto_ecdh_deinit(struct crypto_ecdh *ecdh);
void __wrap_crypto_ecdh_deinit(struct crypto_ecdh *ecdh)
{
    bool held = ecdh && atomic_load(&owe_stall.object) == (uintptr_t)ecdh;
    __real_crypto_ecdh_deinit(ecdh);
    if (held) {
        atomic_store(&owe_stall.object, 0);
        atomic_store(&owe_stall.freed, true);
    }
}
#endif

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT) && defined(CONFIG_ESP_WIFI_ENABLE_SAE_H2E)
static struct crypto_stall sae_stall;
int __real_sae_prepare_commit_pt(struct sae_data *sae, const struct sae_pt *pt,
                                 const u8 *addr1, const u8 *addr2,
                                 int *rejected_groups, const struct sae_pk *pk);
int __wrap_sae_prepare_commit_pt(struct sae_data *sae, const struct sae_pt *pt,
                                 const u8 *addr1, const u8 *addr2,
                                 int *rejected_groups, const struct sae_pk *pk)
{
    stall_once(&sae_stall, pt);
    return __real_sae_prepare_commit_pt(sae, pt, addr1, addr2, rejected_groups, pk);
}

void __real_sae_deinit_pt(struct sae_pt *pt);
void __wrap_sae_deinit_pt(struct sae_pt *pt)
{
    bool held = pt && atomic_load(&sae_stall.object) == (uintptr_t)pt;
    __real_sae_deinit_pt(pt);
    if (held) {
        atomic_store(&sae_stall.object, 0);
        atomic_store(&sae_stall.freed, true);
    }
}

/* Counts the SAE contexts released outside sae.c, i.e. by a job or a STA. */
static atomic_uint sae_contexts_freed;
void __real_sae_clear_data(struct sae_data *sae);
void __wrap_sae_clear_data(struct sae_data *sae)
{
    __real_sae_clear_data(sae);
    atomic_fetch_add(&sae_contexts_freed, 1);
}

/* Fail the worker's completion kicks, as a full Wi-Fi IPC queue would. */
static const char sae_worker_name[configMAX_TASK_NAME_LEN] = "esp_sae_crypto_";
static atomic_bool fail_worker_ipc;
static atomic_uint failed_worker_ipcs;
int __real_esp_wifi_ipc_internal(wifi_ipc_config_t *cfg, bool sync);
int __wrap_esp_wifi_ipc_internal(wifi_ipc_config_t *cfg, bool sync)
{
    if (atomic_load(&fail_worker_ipc) &&
            os_strcmp(pcTaskGetName(NULL), sae_worker_name) == 0) {
        atomic_fetch_add(&failed_worker_ipcs, 1);
        return -1;
    }
    return __real_esp_wifi_ipc_internal(cfg, sync);
}
#endif

static atomic_bool capture_frames;
static const u8 test_prefix[] = {0x02, 0, 0, 0x53, 0x41};
static const u8 peer_addrs[3][ETH_ALEN] = {
    {0x02, 0, 0, 0x53, 0x41, 1},
    {0x02, 0, 0, 0x53, 0x41, 2},
    {0x02, 0, 0, 0x53, 0x41, 3},
};
static bool ap_running;
static atomic_uint assoc_status[3];

static bool is_test_peer(const u8 *mac)
{
    return mac && atomic_load_explicit(&capture_frames, memory_order_acquire) &&
           os_memcmp(mac, test_prefix, sizeof(test_prefix)) == 0;
}

esp_err_t __real_esp_wifi_send_mgmt_frm_internal(const wifi_mgmt_frm_req_t *req);
esp_err_t __wrap_esp_wifi_send_mgmt_frm_internal(const wifi_mgmt_frm_req_t *req)
{
    if (req && is_test_peer(req->da)) {
        if (req->data_len == sizeof(u16) && req->da[5] >= 1 && req->da[5] <= 3) {
            atomic_store(&assoc_status[req->da[5] - 1], WPA_GET_LE16(req->data));
        }
        return ESP_OK;
    }
    return __real_esp_wifi_send_mgmt_frm_internal(req);
}

bool __real_esp_wifi_ap_notify_node_sae_auth_done(uint8_t *mac);
bool __wrap_esp_wifi_ap_notify_node_sae_auth_done(uint8_t *mac)
{
    /* Synthetic peers have no corresponding hardware driver node. */
    return is_test_peer(mac) || __real_esp_wifi_ap_notify_node_sae_auth_done(mac);
}

/* Capture the real response IEs on the Wi-Fi task. Never alter what is
 * submitted to the driver. */
#ifdef CONFIG_OWE_SOFTAP
static u8 response_public_key[OWE_PRIME_LEN];
static int response_dh_status;
#endif

int __real_esp_wifi_set_appie_internal(uint8_t type, uint8_t *ie,
                                       uint16_t len, uint8_t flag);
int __wrap_esp_wifi_set_appie_internal(uint8_t type, uint8_t *ie,
                                       uint16_t len, uint8_t flag)
{
#ifdef CONFIG_OWE_SOFTAP
    if (type == WIFI_APPIE_ASSOC_RESP && atomic_load(&capture_frames)) {
        size_t pos = 0;
        response_dh_status = 0;
        while (ie && pos < len) {
            if (len - pos < 2 || ie[pos + 1] > len - pos - 2) {
                response_dh_status = -1;
                break;
            }
            if (ie[pos] == WLAN_EID_EXTENSION && ie[pos + 1] > 0 &&
                    ie[pos + 2] == WLAN_EID_EXT_OWE_DH_PARAM) {
                if (response_dh_status != 0 ||
                        ie[pos + 1] != OWE_DHIE_LEN - 2 ||
                        WPA_GET_LE16(ie + pos + 3) != OWE_DH_GRP19) {
                    response_dh_status = -1;
                    break;
                }
                os_memcpy(response_public_key, ie + pos + 5, OWE_PRIME_LEN);
                response_dh_status = 1;
            }
            pos += 2 + ie[pos + 1];
        }
    }
#endif
    return __real_esp_wifi_set_appie_internal(type, ie, len, flag);
}

/* These synthetic peers do not send message 2 of the four-way handshake.
 * Run the actual authenticator transition but cancel its retransmission
 * timer for test peers, so the rotation test can retain the association.
 * Real stations still take the unmodified handshake and timer paths. */
void resend_eapol_handle(void *data, void *user_ctx);
int __real_wpa_auth_sta_associated(struct wpa_authenticator *auth,
                                   struct wpa_state_machine *sm);
int __wrap_wpa_auth_sta_associated(struct wpa_authenticator *auth,
                                   struct wpa_state_machine *sm)
{
    bool synthetic = sm && is_test_peer(sm->addr);
    uintptr_t index = synthetic ? sm->index : 0;
    int ret = __real_wpa_auth_sta_associated(auth, sm);
    if (ret == 0 && synthetic) {
        eloop_cancel_timeout(resend_eapol_handle, (void *)index, NULL);
    }
    return ret;
}

static void ap_started(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void) base;
    (void) id;
    (void) data;
    xEventGroupSetBits((EventGroupHandle_t)arg, BIT0);
}

/* Allow the idle task to reclaim a self-deleted crypto task. */
static void stop_ap(void)
{
    atomic_store(&capture_frames, false);
    TEST_ASSERT_EQUAL(ESP_OK, esp_wifi_stop());
    TEST_ASSERT_EQUAL(ESP_OK, esp_wifi_deinit());
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_delete_default());
    ap_running = false;
    vTaskDelay(pdMS_TO_TICKS(100) + 1);
}

static struct hostapd_data *start_ap(wifi_auth_mode_t mode)
{
    if (ap_running) {
        stop_ap();
    }
    /* These tests exercise Layer 2 callbacks, not an IP interface. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    TEST_ASSERT_EQUAL(ESP_OK, esp_wifi_init(&init));
    wifi_config_t cfg = {
        .ap = {
            .ssid = "SOFTAP_CRYPTO_TEST",
            .password = "12345678",
            .channel = 1,
            .authmode = mode,
            .max_connection = 4,
            .sae_pwe_h2e = WPA3_SAE_PWE_BOTH,
        },
    };
    if (mode == WIFI_AUTH_OWE) {
        cfg.ap.password[0] = 0;
    }
    EventGroupHandle_t started = xEventGroupCreate();
    TEST_ASSERT_NOT_NULL(started);
    esp_event_handler_instance_t handler;
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_AP_START,
                                                                  ap_started, started, &handler));
    TEST_ASSERT_EQUAL(ESP_OK, esp_wifi_set_mode(WIFI_MODE_AP));
    TEST_ASSERT_EQUAL(ESP_OK, esp_wifi_set_config(WIFI_IF_AP, &cfg));
    TEST_ASSERT_EQUAL(ESP_OK, esp_wifi_start());
    EventBits_t bits = xEventGroupWaitBits(started, BIT0, pdTRUE, pdTRUE,
                                           pdMS_TO_TICKS(10000));
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_AP_START, handler));
    vEventGroupDelete(started);
    TEST_ASSERT_TRUE(bits & BIT0);
    ap_running = true;
    atomic_store(&capture_frames, true);
    return esp_wifi_get_hostap_private_internal();
}

static int softap_callback_defaults(void *ctx, void *arg)
{
    (void) ctx;
    (void) arg;
    bool capable = true;
    bool required = true;
    wpa_station_join_param_t invalid_join = {0};

    if (!wpa_cb || wpa_cb->wpa_ap_get_wpa_ie(NULL) != NULL) {
        return ESP_FAIL;
    }
    wpa_cb->wpa_ap_get_peer_spp_msg(NULL, &capable, &required);
    if (capable || required) {
        return ESP_FAIL;
    }
    if (wpa_cb->wpa_ap_join(&invalid_join)) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

TEST_CASE("SoftAP callbacks validate arguments and initialize outputs", "[wpa3_softap]")
{
    set_leak_threshold(4000);
    TEST_ASSERT_NOT_NULL(start_ap(WIFI_AUTH_WPA2_PSK));
    int ret = eloop_register_timeout_blocking(softap_callback_defaults, NULL, NULL);
    stop_ap();
    TEST_ASSERT_EQUAL(ESP_OK, ret);
}

#if defined(CONFIG_SAE) && defined(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT)
enum sae_test_op { SAE_SEND, SAE_READ, SAE_PENDING, SAE_REMOVE };
struct sae_test_call {
    struct hostapd_data *hapd;
    u8 mac[ETH_ALEN];
    enum sae_test_op op;
    struct wpabuf *frame;
    unsigned int transaction;
    u16 auth_status;
    bool accepted;
    u8 pmk[SAE_PMK_LEN_MAX];
    size_t pmk_len;
};

static int sae_test_wifi(void *ctx, void *arg)
{
    (void) ctx;
    struct sae_test_call *call = arg;
    if (call->op == SAE_SEND) {
        return wpa_cb->wpa3_hostap_handle_auth((u8 *)wpabuf_head(call->frame),
                                               wpabuf_len(call->frame),
                                               call->transaction, call->auth_status,
                                               call->mac);
    }
    if (call->op == SAE_REMOVE) {
        return wpa_cb->wpa_ap_remove(call->mac) &&
               !ap_get_sta(call->hapd, call->mac) ? ESP_OK : ESP_FAIL;
    }
    struct sta_info *sta = ap_get_sta(call->hapd, call->mac);
    if (call->op == SAE_PENDING) {
        /* The job has been posted and owns the detached SAE context. */
        return sta && sta->crypto_busy && !sta->sae ? ESP_OK : ESP_ERR_NOT_FINISHED;
    }
    if (!sta || !sta->sae || sta->crypto_busy) {
        return ESP_ERR_NOT_FINISHED;
    }
    if (sta->sae->state == SAE_COMMITTED && call->frame) {
        return sae_write_commit(sta->sae, call->frame, NULL, NULL);
    }
    if (sta->sae->state == SAE_ACCEPTED && !call->frame &&
            sta->sae->pmk_len <= sizeof(call->pmk)) {
        call->accepted = true;
        call->pmk_len = sta->sae->pmk_len;
        os_memcpy(call->pmk, sta->sae->pmk, call->pmk_len);
        return ESP_OK;
    }
    return ESP_ERR_NOT_FINISHED;
}

static int sae_call(struct sae_test_call *call)
{
    return eloop_register_timeout_blocking(sae_test_wifi, NULL, call);
}

static int wait_sae(struct sae_test_call *call)
{
    int ret;
    for (int i = 0; i < 200; ++i) {
        ret = sae_call(call);
        if (ret != ESP_ERR_NOT_FINISHED) {
            return ret;
        }
        vTaskDelay(pdMS_TO_TICKS(20) + 1);
    }
    return ESP_ERR_TIMEOUT;
}

/* Complete an exchange whose peer Commit has already been submitted. */
static void sae_finish_exchange(struct sae_test_call *call, struct sae_data *peer, int h2e)
{
    int groups[] = {IANA_SECP256R1, 0};
    struct wpabuf *reply = wpabuf_alloc(SAE_COMMIT_MAX_LEN);
    TEST_ASSERT_NOT_NULL(reply);
    call->op = SAE_READ;
    call->frame = reply;
    TEST_ASSERT_EQUAL(ESP_OK, wait_sae(call));
    const u8 *token = NULL;
    size_t token_len = 0;
    TEST_ASSERT_EQUAL(WLAN_STATUS_SUCCESS,
                      sae_parse_commit(peer, wpabuf_head(reply), wpabuf_len(reply),
                                       &token, &token_len, groups, h2e));
    wpabuf_free(reply);
    TEST_ASSERT_EQUAL(0, sae_process_commit(peer));
    struct wpabuf *confirm = wpabuf_alloc(SAE_CONFIRM_MAX_LEN);
    TEST_ASSERT_NOT_NULL(confirm);
    TEST_ASSERT_EQUAL(0, sae_write_confirm(peer, confirm));
    call->op = SAE_SEND;
    call->frame = confirm;
    call->transaction = SAE_MSG_CONFIRM;
    call->auth_status = WLAN_STATUS_SUCCESS;
    TEST_ASSERT_EQUAL(ESP_OK, sae_call(call));
    wpabuf_free(confirm);
    call->op = SAE_READ;
    call->frame = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, wait_sae(call));
    TEST_ASSERT_TRUE(call->accepted);
    TEST_ASSERT_EQUAL(peer->pmk_len, call->pmk_len);
    TEST_ASSERT_EQUAL_MEMORY(peer->pmk, call->pmk, call->pmk_len);
    forced_memzero(call->pmk, sizeof(call->pmk));
}

TEST_CASE("SoftAP SAE completes a two-peer authentication burst", "[wpa3_sae]")
{
    set_leak_threshold(4000);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_WPA3_PSK);
    TEST_ASSERT_NOT_NULL(hapd);
    struct sae_data peers[2] = {0};
    struct sae_test_call calls[2] = {0};

    for (int i = 0; i < 2; ++i) {
        struct wpabuf *commit = wpabuf_alloc(SAE_COMMIT_MAX_LEN);
        TEST_ASSERT_NOT_NULL(commit);
        TEST_ASSERT_EQUAL(0, sae_set_group(&peers[i], IANA_SECP256R1));
        TEST_ASSERT_EQUAL(0, sae_prepare_commit(peer_addrs[i], hapd->own_addr,
                                                (const u8 *)"12345678", 8, &peers[i]));
        TEST_ASSERT_EQUAL(0, sae_write_commit(&peers[i], commit, NULL, NULL));
        calls[i].hapd = hapd;
        os_memcpy(calls[i].mac, peer_addrs[i], ETH_ALEN);
        calls[i].op = SAE_SEND;
        calls[i].transaction = SAE_MSG_COMMIT;
        calls[i].frame = commit;
    }
    /* Prepare both commits before dispatching either. */
    for (int i = 0; i < 2; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, sae_call(&calls[i]));
        wpabuf_free(calls[i].frame);
        calls[i].frame = NULL;
    }
    for (int i = 0; i < 2; ++i) {
        sae_finish_exchange(&calls[i], &peers[i], 0);
        sae_clear_data(&peers[i]);
    }
    stop_ap();
}
#if defined(CONFIG_ESP_WIFI_ENABLE_SAE_H2E)
static struct sae_pt *sae_test_pt(void)
{
    int groups[] = {IANA_SECP256R1, 0};
    const char *ssid = "SOFTAP_CRYPTO_TEST";
    const char *password = "12345678";
    struct sae_pt *pt = sae_derive_pt(groups, (const u8 *)ssid, os_strlen(ssid),
                                      (const u8 *)password, os_strlen(password), NULL);
    TEST_ASSERT_NOT_NULL(pt);
    return pt;
}

/* The wrapped primitive also prepares the peer's own Commit, so a stall for
 * the worker can only be armed once that is done. */
static void sae_send_h2e_commit(struct sae_test_call *call, struct hostapd_data *hapd,
                                int index, struct sae_data *peer,
                                const struct sae_pt *pt, bool stall_worker)
{
    TEST_ASSERT_EQUAL(0, sae_set_group(peer, IANA_SECP256R1));
    TEST_ASSERT_EQUAL(0, sae_prepare_commit_pt(peer, pt, peer_addrs[index],
                                               hapd->own_addr, NULL, NULL));
    struct wpabuf *commit = wpabuf_alloc(SAE_COMMIT_MAX_LEN);
    TEST_ASSERT_NOT_NULL(commit);
    TEST_ASSERT_EQUAL(0, sae_write_commit(peer, commit, NULL, NULL));
    *call = (struct sae_test_call) {
        .hapd = hapd,
        .op = SAE_SEND,
        .frame = commit,
        .transaction = SAE_MSG_COMMIT,
        .auth_status = WLAN_STATUS_SAE_HASH_TO_ELEMENT,
    };
    os_memcpy(call->mac, peer_addrs[index], ETH_ALEN);
    if (stall_worker) {
        arm_stall(&sae_stall);
    }
    int ret = sae_call(call);
    wpabuf_free(commit);
    call->frame = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, ret);
}

TEST_CASE("SoftAP SAE discards the result of a removed station", "[wpa3_sae]")
{
    set_leak_threshold(4000);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_WPA3_PSK);
    TEST_ASSERT_NOT_NULL(hapd);
    struct sae_pt *pt = sae_test_pt();
    struct sae_data old_peer = {0}, new_peer = {0};
    struct sae_test_call call;

    sae_send_h2e_commit(&call, hapd, 0, &old_peer, pt, true);
    TEST_ASSERT_TRUE(wait_stall_flag(&sae_stall.entered));

    call.op = SAE_REMOVE;
    TEST_ASSERT_EQUAL(ESP_OK, sae_call(&call));

    /* The same address returns with a new Commit before the old job ends. */
    sae_send_h2e_commit(&call, hapd, 0, &new_peer, pt, false);
    call.op = SAE_PENDING;
    TEST_ASSERT_EQUAL(ESP_OK, wait_sae(&call));
    atomic_store(&sae_contexts_freed, 0);
    atomic_store(&sae_stall.release, true);

    /* Accepting the new exchange needs the new job's context; the old one
     * must have been released exactly once by then. */
    sae_finish_exchange(&call, &new_peer, 1);
    TEST_ASSERT_EQUAL(1, atomic_load(&sae_contexts_freed));

    sae_clear_data(&old_peer);
    sae_clear_data(&new_peer);
    sae_deinit_pt(pt);
    stop_ap();
}

TEST_CASE("SoftAP SAE releases running and queued jobs after restart", "[wpa3_sae]")
{
    set_leak_threshold(4000);
    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_WPA3_PSK);
    TEST_ASSERT_NOT_NULL(hapd);
    struct sae_pt *pt = sae_test_pt();
    struct sae_data running = {0}, queued = {0}, returning = {0};
    struct sae_test_call call;

    sae_send_h2e_commit(&call, hapd, 0, &running, pt, true);
    TEST_ASSERT_TRUE(wait_stall_flag(&sae_stall.entered));
    sae_send_h2e_commit(&call, hapd, 1, &queued, pt, false);
    call.op = SAE_PENDING;
    TEST_ASSERT_EQUAL(ESP_OK, wait_sae(&call));

    /* The worker is stalled, so the stop path times out waiting for it and
     * leaves it the PT and both jobs. */
    stop_ap();
    hapd = start_ap(WIFI_AUTH_WPA3_PSK);
    bool retained = !atomic_load(&sae_stall.freed);
    atomic_store(&sae_contexts_freed, 0);
    atomic_store(&sae_stall.release, true);
    TEST_ASSERT_NOT_NULL(hapd);
    TEST_ASSERT_TRUE(retained);
    TEST_ASSERT_TRUE(wait_stall_flag(&sae_stall.freed));
    TEST_ASSERT_EQUAL(2, atomic_load(&sae_contexts_freed));

    /* The new worker serves the same address, untouched by the old job. */
    sae_send_h2e_commit(&call, hapd, 0, &returning, pt, false);
    sae_finish_exchange(&call, &returning, 1);

    sae_clear_data(&running);
    sae_clear_data(&queued);
    sae_clear_data(&returning);
    sae_deinit_pt(pt);
    stop_ap();
    /* PT deinit precedes worker/task deletion. Require heap recovery within
     * the deadline, not just the PT destruction callback. */
    const int64_t deadline = esp_timer_get_time() + 5000000;
    while (heap_caps_get_free_size(MALLOC_CAP_8BIT) + 4000 < before &&
            esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20) + 1);
    }
    TEST_ASSERT_TRUE(heap_caps_get_free_size(MALLOC_CAP_8BIT) + 4000 >= before);
}

TEST_CASE("SoftAP SAE worker exits with a full completion queue", "[wpa3_sae]")
{
    set_leak_threshold(4000);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_WPA3_PSK);
    TEST_ASSERT_NOT_NULL(hapd);
    struct sae_pt *pt = sae_test_pt();
    struct sae_data peer = {0};
    struct sae_test_call call;

    /* No completion reaches the Wi-Fi task, so finished jobs pile up. */
    atomic_store(&fail_worker_ipc, true);
    for (int i = 0; i < WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH; ++i) {
        sae_send_h2e_commit(&call, hapd, 0, &peer, pt, false);
        call.op = SAE_PENDING;
        TEST_ASSERT_EQUAL(ESP_OK, wait_sae(&call));
        call.op = SAE_REMOVE;
        TEST_ASSERT_EQUAL(ESP_OK, sae_call(&call));
        sae_clear_data(&peer);
    }
    /* With every slot taken, the next Commit has to wait: no job is posted. */
    sae_send_h2e_commit(&call, hapd, 0, &peer, pt, false);
    vTaskDelay(pdMS_TO_TICKS(500));
    call.op = SAE_PENDING;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FINISHED, sae_call(&call));
    TEST_ASSERT_NOT_NULL(xTaskGetHandle(sae_worker_name));

    /* One kick per finished job, then only idle retries: past this count the
     * worker has delivered all jobs and is polling again. */
    atomic_store(&failed_worker_ipcs, 0);
    const int64_t idle_deadline = esp_timer_get_time() + 8000000;
    while (atomic_load(&failed_worker_ipcs) < WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH + 2 &&
            esp_timer_get_time() < idle_deadline) {
        vTaskDelay(pdMS_TO_TICKS(20) + 1);
    }
    unsigned int kicks = atomic_load(&failed_worker_ipcs);

    atomic_store(&sae_contexts_freed, 0);
    stop_ap();
    unsigned int freed = atomic_load(&sae_contexts_freed);
    TaskHandle_t worker = xTaskGetHandle(sae_worker_name);
    atomic_store(&fail_worker_ipc, false);
    TEST_ASSERT_GREATER_OR_EQUAL(WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH + 2, kicks);
    TEST_ASSERT_NULL(worker);
    TEST_ASSERT_EQUAL(WPA3_HOSTAP_SAE_JOB_QUEUE_DEPTH, freed);

    sae_clear_data(&peer);
    sae_deinit_pt(pt);
}
#endif

#endif

#ifdef CONFIG_OWE_SOFTAP
enum owe_test_op { OWE_JOIN, OWE_READ, OWE_REMOVE };

struct owe_test_call {
    struct hostapd_data *hapd;
    enum owe_test_op op;
    u8 mac[ETH_ALEN];
    u8 dh[OWE_DHIE_LEN];
    struct crypto_ecdh *peer;
    void *sm;
    bool pmf;
    u8 pairwise;
    bool joined;
    bool cached;
    bool has_pmk;
    bool started;
    bool use_cache;
    int response_dh;
    u8 ap_pub[OWE_PRIME_LEN];
    u8 pmk[PMK_LEN];
    u8 pmkid[PMKID_LEN];
};

static int owe_test_wifi(void *ctx, void *arg)
{
    (void)ctx;
    struct owe_test_call *call = arg;
    if (call->op == OWE_REMOVE) {
        call->sm = NULL;
        return wpa_cb->wpa_ap_remove(call->mac) &&
               !ap_get_sta(call->hapd, call->mac) ? ESP_OK : ESP_FAIL;
    }
    if (call->op == OWE_JOIN) {
        struct wpa_authenticator *auth = call->hapd->wpa_auth;
        u8 rsne[256] = {0};
        size_t rsne_len = auth->wpa_ie_len;
        if (!auth->wpa_ie || rsne_len > sizeof(rsne) - 20) {
            return ESP_FAIL;
        }
        os_memcpy(rsne, auth->wpa_ie, rsne_len);
        if (call->use_cache && wpa_insert_pmkid(rsne, &rsne_len, call->pmkid) < 0) {
            return ESP_FAIL;
        }
        wpa_station_join_param_t join = {
            .sm = &call->sm,
            .bssid = call->mac,
            .wpa_ie = rsne,
            .wpa_ie_len = rsne_len,
            .pmf_enable = &call->pmf,
            .pairwise_cipher = &call->pairwise,
            .owe_dhie = call->dh,
            .owe_dh_len = OWE_DHIE_LEN - 2,
            .subtype = WLAN_FC_STYPE_ASSOC_RESP,
        };
        response_dh_status = -1;
        call->has_pmk = false;
        call->started = false;
        call->cached = false;
        call->joined = wpa_cb->wpa_ap_join(&join);
        call->response_dh = response_dh_status;
        if (response_dh_status == 1) {
            os_memcpy(call->ap_pub, response_public_key, sizeof(call->ap_pub));
        }
        return ESP_OK;
    }

    struct sta_info *sta = ap_get_sta(call->hapd, call->mac);
    if (!sta || !sta->wpa_sm) {
        return ESP_FAIL;
    }
    if (sta->owe_job) {
        return ESP_ERR_NOT_FINISHED;
    }
    call->cached = sta->owe_pmksa_reused;
    call->started = sta->wpa_sm->started;
    if (sta->owe_pmk && sta->owe_pmk_len == sizeof(call->pmk)) {
        call->has_pmk = true;
        os_memcpy(call->pmk, sta->owe_pmk, sizeof(call->pmk));
    }
    os_memcpy(call->pmkid, sta->wpa_sm->pmkid, sizeof(call->pmkid));
    return ESP_OK;
}

static void owe_init_peer(struct owe_test_call *call, struct hostapd_data *hapd,
                          int index)
{
    os_memset(call, 0, sizeof(*call));
    call->hapd = hapd;
    os_memcpy(call->mac, peer_addrs[index], ETH_ALEN);
    call->peer = crypto_ecdh_init(OWE_DH_GRP19);
    TEST_ASSERT_NOT_NULL(call->peer);
    struct wpabuf *pub = crypto_ecdh_get_pubkey(call->peer, 0);
    pub = wpabuf_zeropad(pub, OWE_PRIME_LEN);
    TEST_ASSERT_NOT_NULL(pub);
    TEST_ASSERT_EQUAL(OWE_PRIME_LEN, wpabuf_len(pub));
    call->dh[0] = WLAN_EID_EXTENSION;
    call->dh[1] = OWE_DHIE_LEN - 2;
    call->dh[2] = WLAN_EID_EXT_OWE_DH_PARAM;
    WPA_PUT_LE16(call->dh + 3, OWE_DH_GRP19);
    os_memcpy(call->dh + 5, wpabuf_head(pub), OWE_PRIME_LEN);
    wpabuf_free(pub);
}

static void owe_join(struct owe_test_call *call)
{
    call->op = OWE_JOIN;
    atomic_store(&assoc_status[call->mac[5] - 1], UINT16_MAX);
    TEST_ASSERT_EQUAL(ESP_OK, eloop_register_timeout_blocking(owe_test_wifi, NULL, call));
}

static void owe_wait(struct owe_test_call *call)
{
    call->op = OWE_READ;
    int ret = ESP_ERR_NOT_FINISHED;
    for (int i = 0; i < 300 && ret == ESP_ERR_NOT_FINISHED; ++i) {
        ret = eloop_register_timeout_blocking(owe_test_wifi, NULL, call);
        if (ret == ESP_ERR_NOT_FINISHED) {
            vTaskDelay(pdMS_TO_TICKS(20) + 1);
        }
    }
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_TRUE(call->started);
}

static void owe_check_peer_pmk(struct owe_test_call *call)
{
    /* Derive independently using the peer private key and actual response
     * public key. Merely comparing the AP's two PMKs is insufficient. */
    struct wpabuf *secret = crypto_ecdh_set_peerkey(call->peer, 0, call->ap_pub,
                                                    sizeof(call->ap_pub));
    secret = wpabuf_zeropad(secret, OWE_PRIME_LEN);
    TEST_ASSERT_NOT_NULL(secret);
    TEST_ASSERT_EQUAL(OWE_PRIME_LEN, wpabuf_len(secret));
    u8 salt[2 * OWE_PRIME_LEN + 2], prk[SHA256_MAC_LEN], pmk[PMK_LEN];
    const char *info = "OWE Key Generation";
    os_memcpy(salt, call->dh + 5, OWE_PRIME_LEN);
    os_memcpy(salt + OWE_PRIME_LEN, call->ap_pub, OWE_PRIME_LEN);
    WPA_PUT_LE16(salt + 2 * OWE_PRIME_LEN, OWE_DH_GRP19);
    TEST_ASSERT_EQUAL(0, hmac_sha256(salt, sizeof(salt), wpabuf_head(secret),
                                     wpabuf_len(secret), prk));
    TEST_ASSERT_EQUAL(0, hmac_sha256_kdf(prk, sizeof(prk), NULL,
                                         (const u8 *)info, os_strlen(info),
                                         pmk, sizeof(pmk)));
    TEST_ASSERT_TRUE(call->has_pmk);
    TEST_ASSERT_EQUAL_MEMORY(pmk, call->pmk, sizeof(pmk));
    wpabuf_clear_free(secret);
    forced_memzero(prk, sizeof(prk));
    forced_memzero(pmk, sizeof(pmk));
}

static void owe_check_fresh(struct owe_test_call *call)
{
    TEST_ASSERT_TRUE(call->joined);
    TEST_ASSERT_EQUAL(WLAN_STATUS_SUCCESS, atomic_load(&assoc_status[call->mac[5] - 1]));
    TEST_ASSERT_EQUAL(1, call->response_dh);
    owe_wait(call);
    TEST_ASSERT_FALSE(call->cached);
    owe_check_peer_pmk(call);
}

static void owe_clear_peer(struct owe_test_call *call)
{
    if (call->peer) {
        crypto_ecdh_deinit(call->peer);
    }
    forced_memzero(call, sizeof(*call));
}

TEST_CASE("SoftAP OWE shares and periodically rotates AP key", "[wpa3_owe]")
{
    set_leak_threshold(4000);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_OWE);
    TEST_ASSERT_NOT_NULL(hapd);
    struct owe_test_call calls[3];

    owe_init_peer(&calls[0], hapd, 0);
    owe_init_peer(&calls[1], hapd, 1);
    owe_join(&calls[0]);
    owe_join(&calls[1]);
    owe_check_fresh(&calls[0]);
    owe_check_fresh(&calls[1]);
    TEST_ASSERT_EQUAL_MEMORY(calls[0].ap_pub, calls[1].ap_pub, OWE_PRIME_LEN);
    TEST_ASSERT_NOT_EQUAL(0, os_memcmp(calls[0].pmk, calls[1].pmk, PMK_LEN));

    u8 old_key[OWE_PRIME_LEN], old_pmk[PMK_LEN];
    os_memcpy(old_key, calls[0].ap_pub, sizeof(old_key));
    os_memcpy(old_pmk, calls[0].pmk, sizeof(old_pmk));

    /* Exercise the real production rotation interval without a test-only
     * timer or a production fault-injection hook. */
    vTaskDelay(pdMS_TO_TICKS(61000));
    owe_init_peer(&calls[2], hapd, 2);
    owe_join(&calls[2]);
    owe_check_fresh(&calls[2]);
    TEST_ASSERT_NOT_EQUAL(0, os_memcmp(old_key, calls[2].ap_pub, sizeof(old_key)));

    /* Retry the original exchange after rotation; do not start a different
     * exchange or change its public key/PMK just because the AP rotated. */
    owe_join(&calls[0]);
    owe_check_fresh(&calls[0]);
    TEST_ASSERT_EQUAL_MEMORY(old_key, calls[0].ap_pub, sizeof(old_key));
    TEST_ASSERT_EQUAL_MEMORY(old_pmk, calls[0].pmk, sizeof(old_pmk));
    forced_memzero(old_pmk, sizeof(old_pmk));

    /* PMKSA hit must omit the DH element and use the cached PMK. */
    calls[1].use_cache = true;
    owe_join(&calls[1]);
    TEST_ASSERT_TRUE(calls[1].joined);
    TEST_ASSERT_EQUAL(WLAN_STATUS_SUCCESS, atomic_load(&assoc_status[1]));
    TEST_ASSERT_EQUAL(0, calls[1].response_dh);
    owe_wait(&calls[1]);
    TEST_ASSERT_TRUE(calls[1].cached);
    TEST_ASSERT_FALSE(calls[1].has_pmk);

    u8 rotated_key[OWE_PRIME_LEN];
    os_memcpy(rotated_key, calls[2].ap_pub, sizeof(rotated_key));
    for (int i = 0; i < 3; ++i) {
        owe_clear_peer(&calls[i]);
    }
    stop_ap();

    hapd = start_ap(WIFI_AUTH_OWE);
    TEST_ASSERT_NOT_NULL(hapd);
    owe_init_peer(&calls[0], hapd, 0);
    owe_join(&calls[0]);
    owe_check_fresh(&calls[0]);
    TEST_ASSERT_NOT_EQUAL(0, os_memcmp(rotated_key, calls[0].ap_pub, sizeof(rotated_key)));
    owe_clear_peer(&calls[0]);
    stop_ap();
}

TEST_CASE("SoftAP OWE discards the result of a removed station", "[wpa3_owe]")
{
    set_leak_threshold(4000);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_OWE);
    TEST_ASSERT_NOT_NULL(hapd);
    struct owe_test_call old_peer, new_peer;
    owe_init_peer(&old_peer, hapd, 0);
    owe_init_peer(&new_peer, hapd, 0);
    arm_stall(&owe_stall);
    owe_join(&old_peer);
    TEST_ASSERT_TRUE(old_peer.joined);
    TEST_ASSERT_TRUE(wait_stall_flag(&owe_stall.entered));

    old_peer.op = OWE_REMOVE;
    TEST_ASSERT_EQUAL(ESP_OK, eloop_register_timeout_blocking(owe_test_wifi, NULL, &old_peer));

    /* The same address returns with a new DH key before the old job ends. */
    owe_join(&new_peer);
    atomic_store(&owe_stall.release, true);
    owe_check_fresh(&new_peer);

    owe_clear_peer(&old_peer);
    owe_clear_peer(&new_peer);
    stop_ap();
    /* Each job holds a reference to the AP key: a leaked job keeps it alive. */
    TEST_ASSERT_TRUE(wait_stall_flag(&owe_stall.freed));
}

TEST_CASE("SoftAP OWE releases running and queued jobs after restart", "[wpa3_owe]")
{
    set_leak_threshold(4000);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_OWE);
    TEST_ASSERT_NOT_NULL(hapd);
    struct owe_test_call running, queued, returning;
    owe_init_peer(&running, hapd, 0);
    owe_init_peer(&queued, hapd, 1);
    arm_stall(&owe_stall);
    owe_join(&running);
    TEST_ASSERT_TRUE(running.joined);
    TEST_ASSERT_TRUE(wait_stall_flag(&owe_stall.entered));
    owe_join(&queued);
    TEST_ASSERT_TRUE(queued.joined);
    queued.op = OWE_READ;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FINISHED,
                      eloop_register_timeout_blocking(owe_test_wifi, NULL, &queued));

    stop_ap();
    hapd = start_ap(WIFI_AUTH_OWE);
    bool retained = !atomic_load(&owe_stall.freed);
    atomic_store(&owe_stall.release, true);
    TEST_ASSERT_NOT_NULL(hapd);
    TEST_ASSERT_TRUE(retained);
    /* Both jobs reference the old AP key, so this needs both released. */
    TEST_ASSERT_TRUE(wait_stall_flag(&owe_stall.freed));

    owe_init_peer(&returning, hapd, 0);
    owe_join(&returning);
    owe_check_fresh(&returning);
    TEST_ASSERT_NOT_EQUAL(0, os_memcmp(running.ap_pub, returning.ap_pub, OWE_PRIME_LEN));
    owe_clear_peer(&running);
    owe_clear_peer(&queued);
    owe_clear_peer(&returning);
    stop_ap();
}

TEST_CASE("SoftAP OWE rejects an invalid public key before association", "[wpa3_owe]")
{
    set_leak_threshold(4000);
    struct hostapd_data *hapd = start_ap(WIFI_AUTH_OWE);
    TEST_ASSERT_NOT_NULL(hapd);
    struct owe_test_call call;
    owe_init_peer(&call, hapd, 0);
    /* Existing OWE regression vector: x=1 is not a valid P-256 point. */
    os_memset(call.dh + 5, 0, OWE_PRIME_LEN);
    call.dh[5 + OWE_PRIME_LEN - 1] = 1;
    owe_join(&call);
    TEST_ASSERT_FALSE(call.joined);
    TEST_ASSERT_NOT_EQUAL(WLAN_STATUS_SUCCESS, atomic_load(&assoc_status[0]));
    owe_clear_peer(&call);
    stop_ap();
}
#endif
#endif
