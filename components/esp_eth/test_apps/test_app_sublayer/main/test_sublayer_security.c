/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * Security/sublayer composition regression.
 *
 * The test uses the real software MACsec datapath with PHY loopback. It proves
 * that the security hook composes around both the untagged and 802.1Q VLAN
 * child paths: VLAN mux happens before MACsec TX protection, while MACsec RX
 * validation/decryption happens before VLAN demux. It also verifies that the
 * controlled-port gate closes both paths before encryption.
 */

#include "sdkconfig.h"

#if CONFIG_ETH_MACSEC_ENABLE && CONFIG_ETH_MACSEC_MKA_ENABLE

#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_eth_macsec.h"
#include "esp_eth_spec.h"
#include "esp_eth_security_session.h"
#include "esp_private/esp_eth_eap_client.h"
#include "esp_private/esp_eth_mka.h"
#include "esp_private/esp_eth_security_internal.h"
#include "esp_private/esp_eth_macsec_internal.h"
#include "esp_eth_macsec_test.h"
#include "esp_eth_sublayer_core.h"
#include "esp_vfs_l2tap.h"
#include "unity.h"
#include "unity_test_utils_memory.h"
#include "test_sublayer_common.h"

static esp_eth_port_auth_state_t security_test_get_port_state(
    esp_eth_security_session_t *session)
{
    esp_eth_security_session_status_t status = {0};
    TEST_ESP_OK(esp_eth_security_session_get_status(session, &status));
    return status.port_auth_state;
}

#include "utils/includes.h"
#include "utils/common.h"
#include "utils/eloop.h"
#include "esp_private/esp_supplicant_eloop.h"
#include "common/eapol_common.h"
#include "eap_peer/eap_defs.h"
#include "pae/ieee802_1x_cp.h"
#include "pae/ieee802_1x_kay.h"
#include "pae/ieee802_1x_kay_i.h"

#if CONFIG_ETH_MACSEC_TEST_ENABLE
esp_eth_security_ctx_t *esp_eth_security_session_test_get_security_ctx(
    esp_eth_security_session_t *session);
esp_err_t esp_eth_mka_start(esp_eth_handle_t eth_handle);
esp_err_t esp_eth_mka_notify_eap_success(esp_eth_handle_t eth_handle,
                                         const uint8_t *msk, size_t msk_len,
                                         const uint8_t *peer_addr,
                                         const uint8_t *session_id, size_t session_id_len);
void esp_supplicant_test_eloop_fail_next_timeout_alloc(void);
void esp_supplicant_test_eloop_fail_next_fallback_signal_create(void);
void esp_supplicant_test_eloop_fail_next_fallback_task_create(void);
void esp_supplicant_test_eloop_fail_next_timer_entry_alloc(void);
void esp_supplicant_test_eloop_fail_next_timer_create(void);
#if CONFIG_ETH_802_1X_ENABLE
void esp_eth_eap_test_pause_start_commit(bool pause);
bool esp_eth_eap_test_start_commit_entered(void);
void esp_eth_security_test_pause_ready_commit(bool pause);
bool esp_eth_security_test_ready_commit_entered(void);
void esp_eth_eap_test_pause_success_commit(bool pause);
bool esp_eth_eap_test_success_commit_entered(void);
bool esp_eth_eap_test_desired_running(esp_eth_handle_t eth_handle);
bool esp_eth_eap_test_start_timer_registered(esp_eth_handle_t eth_handle);
void esp_eth_eap_test_reset_password_zeroization(void);
bool esp_eth_eap_test_password_copy_zeroized(size_t *len);
esp_err_t esp_eth_eap_test_build_nak(esp_eth_handle_t eth_handle,
                                     uint8_t requested_type, uint8_t id,
                                     uint8_t *out, size_t out_size,
                                     size_t *out_len);
esp_err_t esp_eth_eap_test_init_sm(esp_eth_handle_t eth_handle);
esp_err_t esp_eth_eap_test_schedule_success(esp_eth_handle_t eth_handle,
                                            uint8_t id);
void esp_eth_eap_test_fail_next_method_init(void);
bool esp_eth_eap_test_method_context_consistent(esp_eth_handle_t eth_handle);
bool esp_eth_eap_test_reauth_timer_registered(esp_eth_handle_t eth_handle);
esp_err_t esp_eth_eap_test_rx_frame(esp_eth_handle_t eth_handle,
                                      const uint8_t *frame, size_t len);
esp_err_t esp_eth_eap_test_process_packet(esp_eth_handle_t eth_handle,
                                          const uint8_t *packet, size_t len);
esp_err_t esp_eth_eap_test_start_now(esp_eth_handle_t eth_handle);
esp_err_t esp_eth_eap_test_fire_auth_timeout(esp_eth_handle_t eth_handle);
esp_err_t esp_eth_eap_test_fire_reauth_timeout(esp_eth_handle_t eth_handle);

void ieee802_1x_kay_test_fail_next_kek_derivation(void);
bool ieee802_1x_kay_test_constructor_zeroized(void);
int ieee802_1x_kay_test_decode_dist_sak(
    struct ieee802_1x_mka_participant *participant,
    const u8 *msg, size_t len);
int ieee802_1x_kay_test_decode_sak_use(
    struct ieee802_1x_mka_participant *participant,
    const u8 *msg, size_t len);
int ieee802_1x_kay_test_get_lpn(
    struct ieee802_1x_mka_participant *participant,
    struct ieee802_1x_mka_ki *ki, u32 *lpn);
bool ieee802_1x_kay_test_deinit_receive_sc(
    struct ieee802_1x_mka_participant *participant,
    struct receive_sc *sc);
bool ieee802_1x_kay_test_deinit_transmit_sc(
    struct ieee802_1x_mka_participant *participant,
    struct transmit_sc *sc);
int ieee802_1x_cp_test_enter_receiving(struct ieee802_1x_cp_sm *sm);
int ieee802_1x_cp_test_enter_transmitting(struct ieee802_1x_cp_sm *sm);
int ieee802_1x_cp_test_enter_abandon(struct ieee802_1x_cp_sm *sm,
                                     const struct ieee802_1x_mka_ki *ki,
                                     u8 an);
int ieee802_1x_cp_test_enter_retire(struct ieee802_1x_cp_sm *sm,
                                    const struct ieee802_1x_mka_ki *ki,
                                    u8 an);
bool ieee802_1x_cp_test_has_latest_ki(const struct ieee802_1x_cp_sm *sm);
bool ieee802_1x_cp_test_has_old_ki(const struct ieee802_1x_cp_sm *sm);
uint32_t esp_eth_mka_test_generation(esp_eth_handle_t eth_handle);
esp_err_t esp_eth_mka_test_create_receive_sc(esp_eth_handle_t eth_handle,
                                             const uint8_t sci[8]);
struct data_key *ieee802_1x_kay_test_alloc_data_key(size_t key_len);
void ieee802_1x_kay_test_use_data_key(struct data_key *key);
void ieee802_1x_kay_test_release_data_key(struct data_key *key);
bool ieee802_1x_kay_test_data_key_zeroized(void);
int ieee802_1x_kay_test_encode_mkpdu(
    struct ieee802_1x_mka_participant *participant,
    u8 *out, size_t out_size, size_t *out_len);
int ieee802_1x_kay_test_decode_mkpdu(struct ieee802_1x_kay *kay,
                                     const u8 *buf, size_t len);
int ieee802_1x_kay_test_deadline_from_now(struct os_reltime *deadline,
                                         os_time_t secs, suseconds_t usecs);
bool ieee802_1x_kay_test_deadline_expired(
    const struct os_reltime *deadline, const struct os_reltime *now);
#endif
#endif

#define SECURITY_TEST_VLAN_ID           101
#define SECURITY_TEST_IFKEY_UNTAGGED    "ETH_SEC"
#define SECURITY_TEST_IFKEY_VLAN        "ETH_SEC_VLAN"
#define SECURITY_TEST_ETHERTYPE_PLAIN   0x88B8
#define SECURITY_TEST_ETHERTYPE_VLAN    0x88B9
#define SECURITY_TEST_FRAME_LEN         256
#define SECURITY_TEST_IO_TIMEOUT_MS     5000
#define SECURITY_TEST_DROP_TIMEOUT_MS   1000

ESP_EVENT_DEFINE_BASE(SECURITY_TEST_TEARDOWN_EVENT);

enum {
    SECURITY_TEST_TEARDOWN_TRIGGER = 1,
    SECURITY_TEST_TEARDOWN_FILL,
};

typedef struct {
    sublayer_test_ctx_t base;
    esp_eth_sublayer_vlan_handle_t vlan_untagged;
    esp_eth_sublayer_vlan_handle_t vlan_tagged;
    esp_eth_macsec_ctx_t *macsec;
    esp_eth_macsec_ctx_t *peer_macsec;
    uint8_t peer_mac[ETH_ADDR_LEN];
} security_sublayer_test_ctx_t;

typedef struct {
    atomic_bool seen;
    int32_t event_id;
    esp_eth_security_event_data_t data;
} security_public_event_capture_t;

static void security_capture_public_event(void *arg,
                                          esp_event_base_t event_base,
                                          int32_t event_id,
                                          void *event_data)
{
    security_public_event_capture_t *capture = arg;
    if (event_data) {
        capture->data = *(const esp_eth_security_event_data_t *)event_data;
    }
    capture->event_id = event_id;
    atomic_store(&capture->seen, true);
    (void)event_base;
}


#if CONFIG_ETH_MACSEC_TEST_ENABLE
static void security_eloop_fault_timeout(void *eloop_ctx, void *timeout_ctx)
{
    bool *fired = eloop_ctx;
    (void)timeout_ctx;
    *fired = true;
}

#if CONFIG_ETH_802_1X_ENABLE
typedef struct {
    bool controlled_port_enabled;
    unsigned int controlled_port_calls;
    bool tx_sc_created;
    unsigned int tx_sc_create_calls;
    unsigned int tx_sc_delete_calls;
    bool fail_get_tx_pn;
    bool fail_get_rx_pn;
    bool fail_set_rx_pn;
    bool fail_disable_rx_sa;
    bool fail_delete_rx_sa;
    bool fail_disable_tx_sa;
    bool fail_delete_tx_sa;
} security_cp_mock_t;

static int security_cp_mock_bool_ok(void *ctx, bool enabled)
{
    (void)ctx;
    (void)enabled;
    return 0;
}

static int security_cp_mock_replay_ok(void *ctx, bool enabled, u32 window)
{
    (void)ctx;
    (void)enabled;
    (void)window;
    return 0;
}

static int security_cp_mock_cipher_ok(void *ctx, u64 cipher_suite)
{
    (void)ctx;
    (void)cipher_suite;
    return 0;
}

static int security_cp_mock_offload_ok(void *ctx, u8 offload)
{
    (void)ctx;
    (void)offload;
    return 0;
}

static int security_cp_mock_enable_port(void *ctx, bool enabled)
{
    security_cp_mock_t *mock = ctx;
    mock->controlled_port_enabled = enabled;
    mock->controlled_port_calls++;
    return 0;
}

static int security_mka_mock_create_transmit_sc(void *ctx, struct transmit_sc *sc,
                                                enum confidentiality_offset co)
{
    security_cp_mock_t *mock = ctx;
    (void)sc;
    (void)co;
    mock->tx_sc_created = true;
    mock->tx_sc_create_calls++;
    return 0;
}

static int security_mka_mock_delete_transmit_sc(void *ctx, struct transmit_sc *sc)
{
    security_cp_mock_t *mock = ctx;
    (void)sc;
    mock->tx_sc_created = false;
    mock->tx_sc_delete_calls++;
    return 0;
}

static int security_mka_mock_create_receive_sc(void *ctx, struct receive_sc *sc,
                                                enum validate_frames vf,
                                                enum confidentiality_offset co)
{
    (void)ctx;
    (void)sc;
    (void)vf;
    (void)co;
    return 0;
}

static int security_mka_mock_delete_receive_sc(void *ctx, struct receive_sc *sc)
{
    (void)ctx;
    (void)sc;
    return 0;
}

static int security_mka_mock_get_tx_pn(void *ctx, struct transmit_sa *sa)
{
    security_cp_mock_t *mock = ctx;
    if (mock->fail_get_tx_pn) {
        return -1;
    }
    sa->next_pn++;
    return 0;
}

static int security_mka_mock_get_rx_pn(void *ctx, struct receive_sa *sa)
{
    security_cp_mock_t *mock = ctx;
    (void)sa;
    return mock->fail_get_rx_pn ? -1 : 0;
}

static int security_mka_mock_set_rx_pn(void *ctx, struct receive_sa *sa)
{
    security_cp_mock_t *mock = ctx;
    (void)sa;
    return mock->fail_set_rx_pn ? -1 : 0;
}

static int security_mka_mock_disable_rx_sa(void *ctx, struct receive_sa *sa)
{
    security_cp_mock_t *mock = ctx;
    (void)sa;
    return mock->fail_disable_rx_sa ? -1 : 0;
}

static int security_mka_mock_delete_rx_sa(void *ctx, struct receive_sa *sa)
{
    security_cp_mock_t *mock = ctx;
    (void)sa;
    return mock->fail_delete_rx_sa ? -1 : 0;
}

static int security_mka_mock_disable_tx_sa(void *ctx, struct transmit_sa *sa)
{
    security_cp_mock_t *mock = ctx;
    (void)sa;
    return mock->fail_disable_tx_sa ? -1 : 0;
}

static int security_mka_mock_delete_tx_sa(void *ctx, struct transmit_sa *sa)
{
    security_cp_mock_t *mock = ctx;
    (void)sa;
    return mock->fail_delete_tx_sa ? -1 : 0;
}

TEST_CASE("CP step enqueue failure closes a previously open controlled port",
          "[sublayer_security][eloop_fault][cp]")
{
    security_cp_mock_t mock = {0};
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_protect_frames = security_cp_mock_bool_ok,
        .enable_encrypt = security_cp_mock_bool_ok,
        .set_replay_protect = security_cp_mock_replay_ok,
        .set_current_cipher_suite = security_cp_mock_cipher_ok,
        .enable_controlled_port = security_cp_mock_enable_port,
        .set_offload = security_cp_mock_offload_ok,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .macsec_protect = true,
        .macsec_encrypt = true,
        .macsec_validate = Strict,
        .macsec_confidentiality = CONFIDENTIALITY_OFFSET_0,
        .macsec_csindex = 0,
    };

    TEST_ASSERT_EQUAL(0, eloop_init_ethernet());
    /* eloop keeps its shared data lock across lifecycles by design. Exclude
     * that one-time process allocation from this per-test ownership check. */
    unity_utils_record_free_mem();
    dl_list_init(&kay.participant_list);
    kay.cp = ieee802_1x_cp_sm_init(&kay);
    TEST_ASSERT_NOT_NULL(kay.cp);

    /* Establish the exact security boundary from the review: the controlled
     * port is open before KaY withdraws its usable-security decision. */
    ieee802_1x_cp_connect_authenticated(kay.cp);
    ieee802_1x_cp_sm_step(kay.cp);
    for (int i = 0; i < 20 && !mock.controlled_port_enabled; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    TEST_ASSERT_TRUE(mock.controlled_port_enabled);
    TEST_ASSERT_FALSE(kay.failed);

    /* Losing the decision requires a zero-delay CP transition. If allocating
     * that timeout fails, the error path must close the already-open port
     * synchronously rather than leaving stale authorization in place. */
    ieee802_1x_cp_connect_pending(kay.cp);
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    ieee802_1x_cp_sm_step(kay.cp);

    TEST_ASSERT_FALSE(mock.controlled_port_enabled);
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_FALSE(kay.secured);
    TEST_ASSERT_GREATER_OR_EQUAL(2U, mock.controlled_port_calls);

    ieee802_1x_cp_sm_deinit(kay.cp);
    kay.cp = NULL;
    eloop_destroy_ethernet();
}



TEST_CASE("MKA data-key references release exactly once and zeroize",
          "[sublayer_security][mka][key_lifetime]")
{
    /* Repeat enough cycles to turn an off-by-one into a visible heap leak
     * while also checking the owner/SA reference count at each transition. */
    unity_utils_record_free_mem();
    for (int iteration = 0; iteration < 32; iteration++) {
        struct data_key *key = ieee802_1x_kay_test_alloc_data_key(16);
        TEST_ASSERT_NOT_NULL(key);
        TEST_ASSERT_EQUAL_INT(1, key->user);

        ieee802_1x_kay_test_use_data_key(key);
        TEST_ASSERT_EQUAL_INT(2, key->user);
        ieee802_1x_kay_test_use_data_key(key);
        TEST_ASSERT_EQUAL_INT(3, key->user);

        ieee802_1x_kay_test_release_data_key(key);
        TEST_ASSERT_EQUAL_INT(2, key->user);
        ieee802_1x_kay_test_release_data_key(key);
        TEST_ASSERT_EQUAL_INT(1, key->user);
        TEST_ASSERT_FALSE(ieee802_1x_kay_test_data_key_zeroized());

        /* Final sak_list-owner release frees the key only after its contents
         * and metadata have been wiped. Do not dereference key after this. */
        ieee802_1x_kay_test_release_data_key(key);
        TEST_ASSERT_TRUE(ieee802_1x_kay_test_data_key_zeroized());
    }
}

TEST_CASE("valid-ICV zero-body Distributed-SAK withdraws secure session",
          "[sublayer_security][mka][authenticated_withdrawal]")
{
    security_cp_mock_t sender_mock = {0};
    security_cp_mock_t receiver_mock = {
        .controlled_port_enabled = true,
    };
    struct ieee802_1x_kay_ctx sender_ops = {
        .ctx = &sender_mock,
        .enable_protect_frames = security_cp_mock_bool_ok,
        .enable_encrypt = security_cp_mock_bool_ok,
        .set_replay_protect = security_cp_mock_replay_ok,
        .set_current_cipher_suite = security_cp_mock_cipher_ok,
        .enable_controlled_port = security_cp_mock_enable_port,
        .set_offload = security_cp_mock_offload_ok,
        .create_receive_sc = security_mka_mock_create_receive_sc,
        .delete_receive_sc = security_mka_mock_delete_receive_sc,
        .create_transmit_sc = security_mka_mock_create_transmit_sc,
        .delete_transmit_sc = security_mka_mock_delete_transmit_sc,
    };
    struct ieee802_1x_kay_ctx receiver_ops = sender_ops;
    receiver_ops.ctx = &receiver_mock;

    struct ieee802_1x_kay sender = {
        .ctx = &sender_ops,
        .enable = true,
        .macsec_desired = true,
        .macsec_capable = MACSEC_CAP_INTEG_AND_CONF,
        .macsec_protect = true,
        .macsec_encrypt = true,
        .macsec_validate = Strict,
        .macsec_confidentiality = CONFIDENTIALITY_OFFSET_0,
        .mka_algindex = 0,
        .mka_hello_time = MKA_HELLO_TIME,
        .actor_priority = 16,
        .mka_version = MKA_VERSION_ID,
        .algo_agility = {0x00, 0x80, 0xC2, 0x01},
    };
    struct ieee802_1x_kay receiver = {
        .ctx = &receiver_ops,
        .enable = true,
        .macsec_desired = true,
        .macsec_capable = MACSEC_CAP_INTEG_AND_CONF,
        .macsec_protect = true,
        .macsec_encrypt = true,
        .macsec_validate = Strict,
        .macsec_confidentiality = CONFIDENTIALITY_OFFSET_0,
        .mka_algindex = 0,
        .mka_hello_time = MKA_HELLO_TIME,
        .actor_priority = 255,
        .mka_version = MKA_VERSION_ID,
        .algo_agility = {0x00, 0x80, 0xC2, 0x01},
        .secured = true,
        .authenticated = true,
    };
    dl_list_init(&sender.participant_list);
    dl_list_init(&receiver.participant_list);
    memset(sender.actor_sci.addr, 0x12, sizeof(sender.actor_sci.addr));
    sender.actor_sci.port = host_to_be16(1);
    memset(receiver.actor_sci.addr, 0x34, sizeof(receiver.actor_sci.addr));
    receiver.actor_sci.port = host_to_be16(1);

    struct mka_key_name ckn = {
        .name = {0x49, 0x43, 0x56, 0x2d, 0x57, 0x49, 0x54, 0x48},
        .len = 8,
    };
    struct mka_key cak = {
        .key = {
            0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
            0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f, 0x50,
        },
        .len = 16,
    };

    TEST_ASSERT_EQUAL(0, eloop_init_ethernet());
    receiver.cp = ieee802_1x_cp_sm_init(&receiver);
    TEST_ASSERT_NOT_NULL(receiver.cp);
    /* CP INIT closes the controlled port. Re-establish the pre-existing
     * secure-port condition that this regression is specifically testing. */
    receiver_mock.controlled_port_enabled = true;

    /* Hold off the participants' own timers, which would expire the synthetic
     * peer below. */
    eloop_dispatch_acquire();
    struct ieee802_1x_mka_participant *sender_part =
        ieee802_1x_kay_create_mka(&sender, &ckn, &cak, 0,
                                  EAP_EXCHANGE, true);
    struct ieee802_1x_mka_participant *receiver_part =
        ieee802_1x_kay_create_mka(&receiver, &ckn, &cak, 0,
                                  EAP_EXCHANGE, false);
    TEST_ASSERT_NOT_NULL(sender_part);
    TEST_ASSERT_NOT_NULL(receiver_part);

    /* Sender advertises the receiver in its live-peer list. That makes the
     * sender eligible to become the receiver's live/elected key server during
     * the authenticated packet's normal preflight/commit path. */
    struct ieee802_1x_kay_peer *receiver_peer =
        calloc(1, sizeof(*receiver_peer));
    TEST_ASSERT_NOT_NULL(receiver_peer);
    memcpy(receiver_peer->mi, receiver_part->mi, sizeof(receiver_peer->mi));
    receiver_peer->mn = receiver_part->mn;
    receiver_peer->sci = receiver.actor_sci;
    receiver_peer->macsec_desired = true;
    receiver_peer->macsec_capability = MACSEC_CAP_INTEG_AND_CONF;
    dl_list_add(&sender_part->live_peers, &receiver_peer->list);

    /* A zero-body Distributed-SAK is encoded only when the key server has a
     * distribution pending but advises no MACsec. new_key is merely the
     * presence gate here; the zero-body encoder never reads its key bytes. */
    struct data_key dummy_key = {0};
    sender_part->to_dist_sak = true;
    sender_part->advised_desired = false;
    sender_part->new_key = &dummy_key;

    uint8_t frame[512] = {0};
    size_t frame_len = 0;
    TEST_ASSERT_EQUAL(0,
                      ieee802_1x_kay_test_encode_mkpdu(
                          sender_part, frame, sizeof(frame), &frame_len));
    TEST_ASSERT_GREATER_THAN(ETH_HEADER_LEN +
                             sizeof(struct ieee802_1x_hdr) + 16,
                             frame_len);

    /* Corrupting the ICV must be rejected before the withdrawal branch. */
    uint8_t bad_frame[sizeof(frame)] = {0};
    memcpy(bad_frame, frame, frame_len);
    bad_frame[frame_len - 1] ^= 0x80;
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_kay_test_decode_mkpdu(&receiver,
                                                       bad_frame, frame_len));
    TEST_ASSERT_TRUE(receiver_mock.controlled_port_enabled);
    TEST_ASSERT_FALSE(receiver.failed);

    /* The first CMAC validation on this image can initialize process-lifetime
     * crypto state. Restart leak accounting only after that one-time path has
     * executed; allocations made by the valid decode below must still be
     * reclaimed by the normal KaY teardown. */
    unity_utils_record_free_mem();

    /* The untouched frame has a genuine ICV generated from the shared ICK.
     * It must authenticate, reach the zero-body DIST-SAK decoder, and close
     * the previously secure controlled port before decode returns. */
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_kay_test_decode_mkpdu(&receiver,
                                                       frame, frame_len));
    TEST_ASSERT_FALSE(receiver_mock.controlled_port_enabled);
    TEST_ASSERT_TRUE(receiver.failed);
    TEST_ASSERT_TRUE(receiver.backend_faulted);
    TEST_ASSERT_FALSE(receiver.secured);
    TEST_ASSERT_FALSE(receiver.authenticated);

    sender_part->new_key = NULL;
    ieee802_1x_kay_delete_mka(&sender, &ckn);
    ieee802_1x_kay_delete_mka(&receiver, &ckn);
    ieee802_1x_cp_sm_deinit(receiver.cp);
    receiver.cp = NULL;
    eloop_dispatch_release();
    eloop_destroy_ethernet();
}

TEST_CASE("MKA zero-body SAK withdrawal closes an established port synchronously",
          "[sublayer_security][mka][fail_closed]")
{
    security_cp_mock_t mock = {
        .controlled_port_enabled = true,
    };
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_controlled_port = security_cp_mock_enable_port,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .enable = true,
        .secured = true,
        .authenticated = true,
        .macsec_desired = true,
        .macsec_capable = MACSEC_CAP_INTEG_AND_CONF,
    };
    dl_list_init(&kay.participant_list);

    struct ieee802_1x_mka_participant participant = {
        .kay = &kay,
        .principal = true,
        .advised_desired = true,
        .to_use_sak = true,
    };
    dl_list_init(&participant.live_peers);
    dl_list_init(&participant.potential_peers);
    dl_list_init(&participant.sak_list);
    dl_list_init(&participant.rxsc_list);

    struct ieee802_1x_kay_peer peer = {0};
    memset(peer.mi, 0x51, sizeof(peer.mi));
    memcpy(participant.current_peer_id.mi, peer.mi, sizeof(peer.mi));
    memset(peer.sci.addr, 0x62, sizeof(peer.sci.addr));
    peer.sci.port = host_to_be16(1);
    kay.key_server_sci = peer.sci;
    dl_list_add(&participant.live_peers, &peer.list);

    struct ieee802_1x_mka_hdr dist = {
        .type = MKA_DISTRIBUTED_SAK,
        .length = 0,
        .length1 = 0,
    };
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_kay_test_decode_dist_sak(
                          &participant, (const uint8_t *)&dist, sizeof(dist)));
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_TRUE(kay.backend_faulted);
    TEST_ASSERT_FALSE(kay.secured);
    TEST_ASSERT_FALSE(kay.authenticated);
    TEST_ASSERT_FALSE(participant.advised_desired);
    TEST_ASSERT_FALSE(participant.to_use_sak);
}

TEST_CASE("MKA PN backend faults withdraw the controlled port",
          "[sublayer_security][mka][pn_fault]")
{
    security_cp_mock_t mock = {0};
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_controlled_port = security_cp_mock_enable_port,
        .get_transmit_next_pn = security_mka_mock_get_tx_pn,
        .get_receive_lowest_pn = security_mka_mock_get_rx_pn,
        .set_receive_lowest_pn = security_mka_mock_set_rx_pn,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .secured = true,
        .authenticated = true,
    };

    struct data_key tx_key = {0};
    tx_key.key_identifier.kn = 7;
    memset(tx_key.key_identifier.mi, 0x71, sizeof(tx_key.key_identifier.mi));
    struct transmit_sc txsc = {0};
    dl_list_init(&txsc.sa_list);
    struct transmit_sa txsa = {
        .pkey = &tx_key,
        .sc = &txsc,
        .next_pn = 100,
    };
    dl_list_add(&txsc.sa_list, &txsa.list);
    struct ieee802_1x_mka_participant tx_participant = {
        .kay = &kay,
        .txsc = &txsc,
    };

    mock.fail_get_tx_pn = true;
    u32 lpn = 0;
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_kay_test_get_lpn(&tx_participant,
                                                  &tx_key.key_identifier,
                                                  &lpn));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_TRUE(kay.backend_faulted);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    /* Build a complete delay-protect SAK-Use body around one installed RX SA. */
    memset(&kay, 0, sizeof(kay));
    kay.ctx = &ops;
    kay.secured = true;
    kay.authenticated = true;
    mock.controlled_port_enabled = true;
    mock.fail_get_tx_pn = false;

    struct ieee802_1x_mka_participant rx_participant = {
        .kay = &kay,
        .principal = true,
    };
    dl_list_init(&rx_participant.live_peers);
    dl_list_init(&rx_participant.potential_peers);
    dl_list_init(&rx_participant.sak_list);
    dl_list_init(&rx_participant.rxsc_list);

    struct ieee802_1x_kay_peer peer = {0};
    memset(peer.mi, 0x81, sizeof(peer.mi));
    memcpy(rx_participant.current_peer_id.mi, peer.mi, sizeof(peer.mi));
    dl_list_add(&rx_participant.live_peers, &peer.list);

    struct data_key rx_key = {0};
    rx_key.key_identifier.kn = 9;
    memset(rx_key.key_identifier.mi, 0x91, sizeof(rx_key.key_identifier.mi));
    dl_list_add(&rx_participant.sak_list, &rx_key.list);

    struct receive_sc rxsc = {0};
    dl_list_init(&rxsc.sa_list);
    dl_list_add(&rx_participant.rxsc_list, &rxsc.list);
    struct receive_sa rxsa = {
        .pkey = &rx_key,
        .sc = &rxsc,
        .lowest_pn = 1,
    };
    dl_list_add(&rxsc.sa_list, &rxsa.list);

    struct ieee802_1x_mka_sak_use_body body = {
        .type = MKA_SAK_USE,
        .length = 0,
        .length1 = 40,
        .delay_protect = true,
        .lrx = true,
        .llpn = host_to_be32(10),
        .olpn = host_to_be32(10),
        .lkn = host_to_be32(rx_key.key_identifier.kn),
    };
    memcpy(body.lsrv_mi, rx_key.key_identifier.mi, sizeof(body.lsrv_mi));

    mock.fail_get_rx_pn = true;
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_kay_test_decode_sak_use(
                          &rx_participant, (const uint8_t *)&body,
                          sizeof(body)));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_TRUE(kay.backend_faulted);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    kay.failed = false;
    kay.backend_faulted = false;
    kay.secured = true;
    kay.authenticated = true;
    mock.controlled_port_enabled = true;
    mock.fail_get_rx_pn = false;
    mock.fail_set_rx_pn = true;
    rxsa.lowest_pn = 1;
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_kay_test_decode_sak_use(
                          &rx_participant, (const uint8_t *)&body,
                          sizeof(body)));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_TRUE(kay.backend_faulted);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);
}

static struct data_key *security_alloc_mock_key(uint8_t seed, u32 kn)
{
    struct data_key *key = calloc(1, sizeof(*key));
    TEST_ASSERT_NOT_NULL(key);
    key->key = calloc(1, 16);
    TEST_ASSERT_NOT_NULL(key->key);
    memset(key->key, seed, 16);
    key->key_len = 16;
    key->user = 2; /* one retained owner plus the SA reference */
    key->key_identifier.kn = kn;
    memset(key->key_identifier.mi, seed, sizeof(key->key_identifier.mi));
    return key;
}

static void security_free_mock_key(struct data_key *key)
{
    if (!key) {
        return;
    }
    if (key->key) {
        memset(key->key, 0, key->key_len);
        free(key->key);
    }
    memset(key, 0, sizeof(*key));
    free(key);
}

TEST_CASE("MKA SA teardown faults retain ownership and latch fail-closed",
          "[sublayer_security][mka][sa_retire]")
{
    security_cp_mock_t mock = {
        .controlled_port_enabled = true,
    };
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_controlled_port = security_cp_mock_enable_port,
        .disable_receive_sa = security_mka_mock_disable_rx_sa,
        .delete_receive_sa = security_mka_mock_delete_rx_sa,
        .delete_receive_sc = security_mka_mock_delete_receive_sc,
        .disable_transmit_sa = security_mka_mock_disable_tx_sa,
        .delete_transmit_sa = security_mka_mock_delete_tx_sa,
        .delete_transmit_sc = security_mka_mock_delete_transmit_sc,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .secured = true,
        .authenticated = true,
    };
    struct ieee802_1x_mka_participant participant = {
        .kay = &kay,
    };
    dl_list_init(&participant.rxsc_list);

    struct data_key *rx_key = security_alloc_mock_key(0xa1, 1);
    struct receive_sc *rxsc = calloc(1, sizeof(*rxsc));
    struct receive_sa *rxsa = calloc(1, sizeof(*rxsa));
    TEST_ASSERT_NOT_NULL(rxsc);
    TEST_ASSERT_NOT_NULL(rxsa);
    dl_list_init(&rxsc->sa_list);
    dl_list_add(&participant.rxsc_list, &rxsc->list);
    rxsa->pkey = rx_key;
    rxsa->sc = rxsc;
    rxsa->enable_receive = true;
    dl_list_add(&rxsc->sa_list, &rxsa->list);

    mock.fail_disable_rx_sa = true;
    TEST_ASSERT_FALSE(ieee802_1x_kay_test_deinit_receive_sc(&participant, rxsc));
    TEST_ASSERT_FALSE(dl_list_empty(&rxsc->sa_list));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_TRUE(kay.backend_faulted);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    mock.fail_disable_rx_sa = false;
    kay.terminating = true;
    TEST_ASSERT_TRUE(ieee802_1x_kay_test_deinit_receive_sc(&participant, rxsc));
    security_free_mock_key(rx_key);

    kay.terminating = false;
    kay.failed = false;
    kay.backend_faulted = false;
    kay.secured = true;
    kay.authenticated = true;
    mock.controlled_port_enabled = true;

    struct data_key *tx_key = security_alloc_mock_key(0xb2, 2);
    struct transmit_sc *txsc = calloc(1, sizeof(*txsc));
    struct transmit_sa *txsa = calloc(1, sizeof(*txsa));
    TEST_ASSERT_NOT_NULL(txsc);
    TEST_ASSERT_NOT_NULL(txsa);
    dl_list_init(&txsc->sa_list);
    txsa->pkey = tx_key;
    txsa->sc = txsc;
    txsa->enable_transmit = true;
    dl_list_add(&txsc->sa_list, &txsa->list);

    mock.fail_delete_tx_sa = true;
    TEST_ASSERT_FALSE(ieee802_1x_kay_test_deinit_transmit_sc(&participant, txsc));
    TEST_ASSERT_FALSE(dl_list_empty(&txsc->sa_list));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_TRUE(kay.backend_faulted);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    mock.fail_delete_tx_sa = false;
    kay.terminating = true;
    TEST_ASSERT_TRUE(ieee802_1x_kay_test_deinit_transmit_sc(&participant, txsc));
    security_free_mock_key(tx_key);
}

TEST_CASE("MKA KEK derivation rollback removes backend and zeroizes participant",
          "[sublayer_security][mka][constructor_fault]")
{
    security_cp_mock_t mock = {0};
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_protect_frames = security_cp_mock_bool_ok,
        .set_replay_protect = security_cp_mock_replay_ok,
        .set_offload = security_cp_mock_offload_ok,
        .create_transmit_sc = security_mka_mock_create_transmit_sc,
        .delete_transmit_sc = security_mka_mock_delete_transmit_sc,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .enable = true,
        .macsec_protect = true,
        .macsec_replay_protect = true,
        .mka_algindex = 0,
        .mka_hello_time = MKA_HELLO_TIME,
    };
    dl_list_init(&kay.participant_list);
    memset(kay.actor_sci.addr, 0x31, sizeof(kay.actor_sci.addr));
    kay.actor_sci.port = host_to_be16(1);

    struct mka_key_name ckn = {
        .name = {0x4b, 0x45, 0x4b, 0x2d, 0x46, 0x41, 0x49, 0x4c},
        .len = 8,
    };
    struct mka_key cak = {
        .key = {
            0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
            0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
        },
        .len = 16,
    };

    ieee802_1x_kay_test_fail_next_kek_derivation();
    TEST_ASSERT_NULL(ieee802_1x_kay_create_mka(&kay, &ckn, &cak,
                                               0, PSK, false));
    TEST_ASSERT_TRUE(dl_list_empty(&kay.participant_list));
    TEST_ASSERT_EQUAL_UINT32(1, mock.tx_sc_create_calls);
    TEST_ASSERT_EQUAL_UINT32(1, mock.tx_sc_delete_calls);
    TEST_ASSERT_FALSE(mock.tx_sc_created);
    TEST_ASSERT_TRUE(ieee802_1x_kay_test_constructor_zeroized());
}


TEST_CASE("CP transmit and retirement timer allocation failures fail closed",
          "[sublayer_security][cp][eloop_fault]")
{
    security_cp_mock_t mock = {0};
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_protect_frames = security_cp_mock_bool_ok,
        .enable_encrypt = security_cp_mock_bool_ok,
        .set_replay_protect = security_cp_mock_replay_ok,
        .set_current_cipher_suite = security_cp_mock_cipher_ok,
        .enable_controlled_port = security_cp_mock_enable_port,
        .set_offload = security_cp_mock_offload_ok,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .macsec_protect = true,
        .macsec_encrypt = true,
        .macsec_validate = Strict,
        .macsec_confidentiality = CONFIDENTIALITY_OFFSET_0,
        .macsec_csindex = 0,
    };
    dl_list_init(&kay.participant_list);

    struct transmit_sc txsc = {0};
    dl_list_init(&txsc.sa_list);
    struct ieee802_1x_mka_participant participant = {
        .kay = &kay,
        .principal = true,
        .txsc = &txsc,
        .retry_count = MAX_RETRY_CNT,
        .mode = EAP_EXCHANGE,
    };
    dl_list_init(&participant.sak_list);
    dl_list_init(&participant.rxsc_list);
    dl_list_init(&participant.live_peers);
    dl_list_init(&participant.potential_peers);
    dl_list_add(&kay.participant_list, &participant.list);

    TEST_ASSERT_EQUAL(0, eloop_init_ethernet());
    kay.cp = ieee802_1x_cp_sm_init(&kay);
    TEST_ASSERT_NOT_NULL(kay.cp);

    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ASSERT_EQUAL(-1, ieee802_1x_cp_test_enter_receiving(kay.cp));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    ieee802_1x_cp_sm_deinit(kay.cp);
    kay.cp = NULL;
    kay.failed = false;
    kay.secured = true;
    mock.controlled_port_enabled = true;

    kay.cp = ieee802_1x_cp_sm_init(&kay);
    TEST_ASSERT_NOT_NULL(kay.cp);
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ASSERT_EQUAL(-1, ieee802_1x_cp_test_enter_transmitting(kay.cp));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    ieee802_1x_cp_sm_deinit(kay.cp);
    kay.cp = NULL;
    eloop_destroy_ethernet();
}

TEST_CASE("CP ABANDON and RETIRE retain KI when SecY deletion fails",
          "[sublayer_security][cp][sa_retire]")
{
    security_cp_mock_t mock = {0};
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_protect_frames = security_cp_mock_bool_ok,
        .enable_encrypt = security_cp_mock_bool_ok,
        .set_replay_protect = security_cp_mock_replay_ok,
        .set_current_cipher_suite = security_cp_mock_cipher_ok,
        .enable_controlled_port = security_cp_mock_enable_port,
        .set_offload = security_cp_mock_offload_ok,
        .disable_transmit_sa = security_mka_mock_disable_tx_sa,
        .delete_transmit_sa = security_mka_mock_delete_tx_sa,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .macsec_protect = true,
        .macsec_encrypt = true,
        .macsec_validate = Strict,
        .macsec_confidentiality = CONFIDENTIALITY_OFFSET_0,
        .macsec_csindex = 0,
    };
    dl_list_init(&kay.participant_list);

    struct transmit_sc txsc = {0};
    dl_list_init(&txsc.sa_list);
    struct ieee802_1x_mka_participant participant = {
        .kay = &kay,
        .principal = true,
        .txsc = &txsc,
    };
    dl_list_init(&participant.sak_list);
    dl_list_init(&participant.rxsc_list);
    dl_list_init(&participant.live_peers);
    dl_list_init(&participant.potential_peers);
    dl_list_add(&kay.participant_list, &participant.list);

    TEST_ASSERT_EQUAL(0, eloop_init_ethernet());
    kay.cp = ieee802_1x_cp_sm_init(&kay);
    TEST_ASSERT_NOT_NULL(kay.cp);

    struct data_key *key = security_alloc_mock_key(0xc3, 31);
    dl_list_add(&participant.sak_list, &key->list);
    struct transmit_sa *txsa = calloc(1, sizeof(*txsa));
    TEST_ASSERT_NOT_NULL(txsa);
    txsa->pkey = key;
    txsa->sc = &txsc;
    txsa->enable_transmit = true;
    dl_list_add(&txsc.sa_list, &txsa->list);

    mock.fail_delete_tx_sa = true;
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_cp_test_enter_abandon(
                          kay.cp, &key->key_identifier, 1));
    TEST_ASSERT_TRUE(ieee802_1x_cp_test_has_latest_ki(kay.cp));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    mock.fail_delete_tx_sa = false;
    ieee802_1x_cp_sm_deinit(kay.cp);
    kay.cp = NULL;
    dl_list_del(&txsa->list);
    free(txsa);
    dl_list_del(&key->list);
    security_free_mock_key(key);

    kay.failed = false;
    kay.secured = true;
    mock.controlled_port_enabled = true;
    kay.cp = ieee802_1x_cp_sm_init(&kay);
    TEST_ASSERT_NOT_NULL(kay.cp);

    key = security_alloc_mock_key(0xd4, 32);
    dl_list_add(&participant.sak_list, &key->list);
    txsa = calloc(1, sizeof(*txsa));
    TEST_ASSERT_NOT_NULL(txsa);
    txsa->pkey = key;
    txsa->sc = &txsc;
    txsa->enable_transmit = true;
    dl_list_add(&txsc.sa_list, &txsa->list);

    mock.fail_delete_tx_sa = true;
    TEST_ASSERT_EQUAL(-1,
                      ieee802_1x_cp_test_enter_retire(
                          kay.cp, &key->key_identifier, 2));
    TEST_ASSERT_TRUE(ieee802_1x_cp_test_has_old_ki(kay.cp));
    TEST_ASSERT_TRUE(kay.failed);
    TEST_ASSERT_FALSE(mock.controlled_port_enabled);

    mock.fail_delete_tx_sa = false;
    ieee802_1x_cp_sm_deinit(kay.cp);
    kay.cp = NULL;
    dl_list_del(&txsa->list);
    free(txsa);
    dl_list_del(&key->list);
    security_free_mock_key(key);
    dl_list_del(&participant.list);
    eloop_destroy_ethernet();
}

TEST_CASE("MKA deadlines use monotonic time and expire predictably",
          "[sublayer_security][mka][time]")
{
    struct os_reltime deadline = {0};
    struct os_reltime now = {0};

    /* Exercise the exact helpers used by CAK, peer, MKA-life and SAK
     * retirement deadlines. They are built exclusively on os_get_reltime(),
     * so global wall-clock adjustments cannot enter the comparison path. */
    TEST_ASSERT_EQUAL(0,
                      ieee802_1x_kay_test_deadline_from_now(
                          &deadline, 0, 500000));
    TEST_ASSERT_EQUAL(0, os_get_reltime(&now));
    TEST_ASSERT_TRUE(os_reltime_before(&now, &deadline));
    TEST_ASSERT_FALSE(
        ieee802_1x_kay_test_deadline_expired(&deadline, &now));

    vTaskDelay(pdMS_TO_TICKS(650));
    TEST_ASSERT_EQUAL(0, os_get_reltime(&now));
    TEST_ASSERT_TRUE(
        ieee802_1x_kay_test_deadline_expired(&deadline, &now));

    /* An unset deadline remains non-expiring; this is the representation used
     * to disable PSK MKA lifetime expiry. */
    struct os_reltime unset = {0};
    TEST_ASSERT_FALSE(
        ieee802_1x_kay_test_deadline_expired(&unset, &now));
}

TEST_CASE("MKA initial timer failure rolls constructor state back",
          "[sublayer_security][eloop_fault][mka]")
{
    security_cp_mock_t mock = {0};
    struct ieee802_1x_kay_ctx ops = {
        .ctx = &mock,
        .enable_protect_frames = security_cp_mock_bool_ok,
        .set_replay_protect = security_cp_mock_replay_ok,
        .set_offload = security_cp_mock_offload_ok,
        .create_transmit_sc = security_mka_mock_create_transmit_sc,
        .delete_transmit_sc = security_mka_mock_delete_transmit_sc,
    };
    struct ieee802_1x_kay kay = {
        .ctx = &ops,
        .enable = true,
        .macsec_protect = true,
        .macsec_replay_protect = true,
        .macsec_replay_window = 0,
        .macsec_offload = 0,
        .mka_algindex = 0,
        .mka_hello_time = MKA_HELLO_TIME,
    };
    dl_list_init(&kay.participant_list);
    memset(kay.actor_sci.addr, 0x2a, sizeof(kay.actor_sci.addr));
    kay.actor_sci.port = host_to_be16(1);

    struct mka_key_name ckn = {
        .name = {0x43, 0x4b, 0x4e, 0x2d, 0x66, 0x61, 0x75, 0x6c, 0x74},
        .len = 9,
    };
    struct mka_key cak = {
        .key = {
            0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
            0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
        },
        .len = 16,
    };

    TEST_ASSERT_EQUAL(0, eloop_init_ethernet());

    /* Run the injected rollback twice. The first pass also absorbs any
     * process-lifetime lazy allocations in the crypto/eloop stack; resetting
     * the Unity baseline afterwards means the second pass still catches a
     * true per-constructor leak. */
    for (unsigned int attempt = 1; attempt <= 2; attempt++) {
        esp_supplicant_test_eloop_fail_next_timeout_alloc();

        struct ieee802_1x_mka_participant *participant =
            ieee802_1x_kay_create_mka(&kay, &ckn, &cak, 0, PSK, false);

        TEST_ASSERT_NULL(participant);
        TEST_ASSERT_TRUE(dl_list_empty(&kay.participant_list));
        TEST_ASSERT_EQUAL_UINT32(attempt, mock.tx_sc_create_calls);
        TEST_ASSERT_EQUAL_UINT32(attempt, mock.tx_sc_delete_calls);
        TEST_ASSERT_FALSE(mock.tx_sc_created);

        if (attempt == 1) {
            unity_utils_record_free_mem();
        }
    }

    eloop_destroy_ethernet();
}
#endif /* CONFIG_ETH_802_1X_ENABLE */

TEST_CASE("Ethernet eloop construction failures roll back cleanly",
          "[sublayer_security][eloop_fault]")
{
    bool fired = false;

    esp_supplicant_test_eloop_fail_next_timer_entry_alloc();
    TEST_ASSERT_EQUAL(-1, eloop_init_ethernet());
    TEST_ASSERT_EQUAL(-1, eloop_register_timeout(0, 1000,
                                                 security_eloop_fault_timeout,
                                                 &fired, NULL));

    esp_supplicant_test_eloop_fail_next_timer_create();
    TEST_ASSERT_EQUAL(-1, eloop_init_ethernet());

    esp_supplicant_test_eloop_fail_next_fallback_signal_create();
    TEST_ASSERT_EQUAL(-1, eloop_init_ethernet());

    for (int i = 0; i < 3; i++) {
        esp_supplicant_test_eloop_fail_next_fallback_task_create();
        TEST_ASSERT_EQUAL(-1, eloop_init_ethernet());
    }

    TEST_ASSERT_EQUAL(0, eloop_init_ethernet());

    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ASSERT_EQUAL(-1, eloop_register_timeout(0, 1000,
                                                 security_eloop_fault_timeout,
                                                 &fired, NULL));

    TEST_ASSERT_EQUAL(0, eloop_register_timeout(0, 1000,
                                                security_eloop_fault_timeout,
                                                &fired, NULL));
    for (int i = 0; i < 20 && !fired; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    TEST_ASSERT_TRUE(fired);

    eloop_destroy_ethernet();

    /* A successful lifecycle after repeated injected first-user failures proves
     * the timer map, fallback signal/task and data-lock ownership were all
     * rolled back rather than stranded in a half-initialized state. */
    fired = false;
    TEST_ASSERT_EQUAL(0, eloop_init_ethernet());
    TEST_ASSERT_EQUAL(0, eloop_register_timeout(0, 1000,
                                                security_eloop_fault_timeout,
                                                &fired, NULL));
    for (int i = 0; i < 20 && !fired; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    TEST_ASSERT_TRUE(fired);
    eloop_destroy_ethernet();
}
#endif

static const uint8_t s_test_sak[16] = {
    0x2a, 0x7f, 0x51, 0x1c, 0x83, 0x09, 0xd4, 0x65,
    0xb1, 0x3e, 0x28, 0xa7, 0x4d, 0xc2, 0x96, 0xf0,
};

static int security_l2tap_open(const char *if_key, uint16_t ethertype_filter, bool filtered)
{
    int fd = open(L2TAP_VFS_DEFAULT_PATH, O_NONBLOCK);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(-1, fd, "failed to open L2TAP device");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(-1, ioctl(fd, L2TAP_S_INTF_DEVICE, if_key),
                                  "failed to bind L2TAP fd to interface");
    if (filtered) {
        TEST_ASSERT_NOT_EQUAL_MESSAGE(-1, ioctl(fd, L2TAP_S_RCV_FILTER, &ethertype_filter),
                                      "failed to set L2TAP ethertype filter");
    }
    return fd;
}

static bool security_l2tap_wait(int fd, uint8_t *buf, size_t buf_size,
                                size_t *out_len, int timeout_ms)
{
    struct timeval tv = {
        .tv_sec = timeout_ms / 1000,
        .tv_usec = (timeout_ms % 1000) * 1000,
    };
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);

    int ret = select(fd + 1, &rfds, NULL, NULL, &tv);
    if (ret <= 0 || !FD_ISSET(fd, &rfds)) {
        return false;
    }

    ssize_t len = read(fd, buf, buf_size);
    if (len <= 0) {
        return false;
    }
    *out_len = (size_t)len;
    return true;
}

static void security_build_frame(uint8_t frame[SECURITY_TEST_FRAME_LEN],
                                 esp_eth_handle_t eth, uint16_t ethertype)
{
    uint8_t mac[ETH_ADDR_LEN];
    TEST_ESP_OK(esp_eth_ioctl(eth, ETH_CMD_G_MAC_ADDR, mac));

    memset(frame, 0, SECURITY_TEST_FRAME_LEN);
    memcpy(frame, mac, ETH_ADDR_LEN);
    memcpy(frame + ETH_ADDR_LEN, mac, ETH_ADDR_LEN);
    frame[12] = (uint8_t)(ethertype >> 8);
    frame[13] = (uint8_t)ethertype;
    for (size_t i = ETH_HEADER_LEN; i < SECURITY_TEST_FRAME_LEN; i++) {
        frame[i] = (uint8_t)(i ^ 0x5aU);
    }
}

static size_t security_build_peer_wire_frame(
    security_sublayer_test_ctx_t *ctx, const char *if_key, uint16_t ethertype,
    uint8_t expected[SECURITY_TEST_FRAME_LEN],
    uint8_t wire[SECURITY_TEST_FRAME_LEN + ETH_VLAN_TAG_LEN])
{
    security_build_frame(expected, ctx->base.eth_handles[0], ethertype);
    memcpy(expected + ETH_ADDR_LEN, ctx->peer_mac, ETH_ADDR_LEN);

    if (strcmp(if_key, SECURITY_TEST_IFKEY_VLAN) != 0) {
        memcpy(wire, expected, SECURITY_TEST_FRAME_LEN);
        return SECURITY_TEST_FRAME_LEN;
    }

    memcpy(wire, expected, 2 * ETH_ADDR_LEN);
    wire[12] = 0x81;
    wire[13] = 0x00;
    wire[14] = (uint8_t)((SECURITY_TEST_VLAN_ID >> 8) & 0x0f);
    wire[15] = (uint8_t)(SECURITY_TEST_VLAN_ID & 0xff);
    wire[16] = expected[12];
    wire[17] = expected[13];
    memcpy(wire + 18, expected + ETH_HEADER_LEN,
           SECURITY_TEST_FRAME_LEN - ETH_HEADER_LEN);
    return SECURITY_TEST_FRAME_LEN + ETH_VLAN_TAG_LEN;
}

static void security_send_and_expect(security_sublayer_test_ctx_t *ctx,
                                     const char *if_key, uint16_t ethertype,
                                     bool expect_frame)
{
    uint8_t tx_frame[SECURITY_TEST_FRAME_LEN];
    security_build_frame(tx_frame, ctx->base.eth_handles[0], ethertype);

    int rx_fd = security_l2tap_open(if_key, ethertype, true);
    int tx_fd = security_l2tap_open(if_key, 0, false);
    ssize_t written = write(tx_fd, tx_frame, sizeof(tx_frame));
    close(tx_fd);
    TEST_ASSERT_EQUAL((ssize_t)sizeof(tx_frame), written);

    /*
     * PHY loopback returns the local TX SCI. A production SecY must reject
     * installing that same SAK+SCI as an RX SA because TX/RX PN spaces are
     * independent and would reuse GCM nonces. Exercise RX composition with a
     * distinct synthetic peer instead of weakening that safety rule.
     */
    uint8_t expected[SECURITY_TEST_FRAME_LEN];
    uint8_t wire[SECURITY_TEST_FRAME_LEN + ETH_VLAN_TAG_LEN];
    size_t wire_len = security_build_peer_wire_frame(ctx, if_key, ethertype,
                                                     expected, wire);
    uint8_t protected_frame[SECURITY_TEST_FRAME_LEN + ETH_VLAN_TAG_LEN +
                            ESP_ETH_MACSEC_OVERHEAD];
    size_t protected_len = 0;
    TEST_ESP_OK(esp_eth_macsec_encrypt_copy(ctx->peer_macsec, wire, wire_len,
                                            protected_frame, &protected_len));

    uint8_t *owned = malloc(protected_len);
    TEST_ASSERT_NOT_NULL(owned);
    memcpy(owned, protected_frame, protected_len);
    esp_err_t inject_ret = eth_sublayer_input(ctx->base.eth_handles[0], owned,
                                              (uint32_t)protected_len,
                                              ctx->base.sub, NULL);
    if (expect_frame) {
        TEST_ESP_OK(inject_ret);
    }

    uint8_t rx_frame[SECURITY_TEST_FRAME_LEN + ESP_ETH_MACSEC_OVERHEAD];
    size_t rx_len = 0;
    bool got_frame = security_l2tap_wait(rx_fd, rx_frame, sizeof(rx_frame), &rx_len,
                                         expect_frame ? SECURITY_TEST_IO_TIMEOUT_MS :
                                         SECURITY_TEST_DROP_TIMEOUT_MS);
    close(rx_fd);

    if (expect_frame) {
        TEST_ASSERT_TRUE(got_frame);
        TEST_ASSERT_EQUAL(sizeof(expected), rx_len);
        TEST_ASSERT_EQUAL_MEMORY(expected, rx_frame, sizeof(expected));
    } else {
        TEST_ASSERT_FALSE(got_frame);
    }
}



static const uint8_t s_security_test_eap_identity[] = "test-user";
static const uint8_t s_security_test_eap_password[] = "test-password";

static void security_test_create_sublayer(sublayer_test_ctx_t *base, esp_eth_security_session_t *session)
{
    esp_eth_sublayer_config_t sub_cfg = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    sub_cfg.eth_handle = base->eth_handles[0];
    TEST_ESP_OK(esp_eth_security_session_configure_sublayer(session, &sub_cfg));
    TEST_ESP_OK(esp_eth_sublayer_new(&sub_cfg, &base->sub));
    TEST_ASSERT_EQUAL_PTR(base->sub, esp_eth_security_session_get_sublayer(session));
}

static void security_set_valid_tunneled_eap_credentials(esp_eth_security_session_config_t *cfg)
{
    cfg->eap.identity = s_security_test_eap_identity;
    cfg->eap.identity_len = sizeof(s_security_test_eap_identity) - 1;
    cfg->eap.password = s_security_test_eap_password;
    cfg->eap.password_len = sizeof(s_security_test_eap_password) - 1;
}

static void security_test_setup(security_sublayer_test_ctx_t *ctx);

typedef struct {
    esp_eth_security_ctx_t *security_ctx;
    int calls;
    uint8_t expected[ETH_HEADER_LEN + 4];
} security_relocated_eapol_ctx_t;

static esp_err_t security_relocated_eapol_cb(uint8_t *frame, uint32_t len, void *priv)
{
    security_relocated_eapol_ctx_t *cb = priv;
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_UINT32(sizeof(cb->expected), len);
    TEST_ASSERT_EQUAL_MEMORY(cb->expected, frame, sizeof(cb->expected));
    cb->calls++;
    esp_eth_security_release_rx_buffer(cb->security_ctx, frame);
    return ESP_OK;
}

static void security_eapol_ownership_setup(sublayer_test_ctx_t *base)
{
    memset(base, 0, sizeof(*base));
    sublayer_test_create_event_loop(base);
    sublayer_test_init_ethernet(base);
    sublayer_test_register_ctx(base);

    /* This regression only needs the uncontrolled EAPOL ownership path and
     * the physical sublayer IO provider. Avoid MACsec/VLAN/netif setup so
     * unrelated lazy allocations cannot hide a small ownership leak. */
    esp_eth_security_config_t security_cfg = {
        .enable_eap = true,
        .enable_mka = false,
        .eap_auto_start = false,
    };
    TEST_ESP_OK(esp_eth_security_init(base->eth_handles[0], &security_cfg,
                                      &base->security_ctx));

    esp_eth_sublayer_config_t sub_cfg = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    sub_cfg.eth_handle = base->eth_handles[0];
    TEST_ESP_OK(esp_eth_security_bind_sublayer(base->security_ctx, &sub_cfg));
    TEST_ESP_OK(esp_eth_sublayer_new(&sub_cfg, &base->sub));
    TEST_ASSERT_EQUAL_PTR(base->sub, esp_eth_security_get_sublayer(base->security_ctx));
}

TEST_CASE("security EAPOL RX owns relocated switch-demux frames",
          "[sublayer_security][ownership]")
{
    sublayer_test_ctx_t base;
    security_eapol_ownership_setup(&base);

    security_relocated_eapol_ctx_t cb = {
        .security_ctx = base.security_ctx,
    };
    memset(cb.expected, 0, sizeof(cb.expected));
    cb.expected[0] = 0x01;
    cb.expected[1] = 0x80;
    cb.expected[2] = 0xc2;
    cb.expected[5] = 0x03;
    cb.expected[6] = 0x02;
    cb.expected[11] = 0x01;
    cb.expected[12] = 0x88;
    cb.expected[13] = 0x8e;
    cb.expected[14] = 0x03;
    cb.expected[15] = 0x01;
    cb.expected[16] = 0x00;
    cb.expected[17] = 0x00;

    TEST_ESP_OK(esp_eth_security_set_eapol_rx_cb(base.security_ctx,
                                                 security_relocated_eapol_cb,
                                                 &cb));

    const size_t switch_tag_len = 4;
    const size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    uint8_t *alloc_base = malloc(switch_tag_len + sizeof(cb.expected));
    TEST_ASSERT_NOT_NULL(alloc_base);
    memset(alloc_base, 0xa5, switch_tag_len);
    memcpy(alloc_base + switch_tag_len, cb.expected, sizeof(cb.expected));

    uint8_t *logical_frame = alloc_base + switch_tag_len;
    uint32_t logical_len = sizeof(cb.expected);
    esp_eth_sublayer_rx_info_t info = {
        .l2_buffer = alloc_base,
    };

    TEST_ESP_OK(esp_eth_security_rx_hook(base.eth_handles[0],
                                         &logical_frame, &logical_len,
                                         &info, base.security_ctx));
    TEST_ASSERT_EQUAL_UINT32(0, logical_len);
    TEST_ASSERT_EQUAL_INT(1, cb.calls);

    /* Callback releases the relocated copy and the RX hook releases the
     * original driver allocation. Exact heap recovery catches either leak;
     * a double release is caught by heap poisoning. */
    const size_t heap_after = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    TEST_ASSERT_TRUE_MESSAGE(heap_after == heap_before,
                             "relocated EAPOL ownership did not free both buffers");

    TEST_ESP_OK(esp_eth_security_set_eapol_rx_cb(base.security_ctx, NULL, NULL));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

static void security_configure_macsec(security_sublayer_test_ctx_t *ctx)
{
    void *macsec_raw = NULL;
    TEST_ESP_OK(esp_eth_security_get_macsec_ctx(ctx->base.security_ctx, &macsec_raw));
    TEST_ASSERT_NOT_NULL(macsec_raw);
    ctx->macsec = (esp_eth_macsec_ctx_t *)macsec_raw;

    uint8_t mac[ETH_ADDR_LEN];
    TEST_ESP_OK(esp_eth_ioctl(ctx->base.eth_handles[0], ETH_CMD_G_MAC_ADDR, mac));

    esp_eth_macsec_sa_t tx_sa = {
        .sak = s_test_sak,
        .sak_len = sizeof(s_test_sak),
        .an = 0,
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0,
        .initial_pn = 1,
    };
    memcpy(tx_sa.sci, mac, ETH_ADDR_LEN);
    tx_sa.sci[6] = 0;
    tx_sa.sci[7] = 1;
    TEST_ESP_OK(esp_eth_macsec_install_tx_sa(ctx->macsec, &tx_sa));

    memcpy(ctx->peer_mac, mac, ETH_ADDR_LEN);
    ctx->peer_mac[ETH_ADDR_LEN - 1] ^= 0x02;
    esp_eth_macsec_sa_t rx_sa = tx_sa;
    memcpy(rx_sa.sci, ctx->peer_mac, ETH_ADDR_LEN);
    rx_sa.sci[6] = 0;
    rx_sa.sci[7] = 1;
    TEST_ESP_OK(esp_eth_macsec_install_rx_sa(ctx->macsec, &rx_sa));
    TEST_ESP_OK(esp_eth_macsec_enable_rx_sa(ctx->macsec, rx_sa.an));
    TEST_ESP_OK(esp_eth_macsec_enable_tx_sa(ctx->macsec, tx_sa.an));

    TEST_ESP_OK(esp_eth_macsec_test_init(rx_sa.sci, s_test_sak,
                                         sizeof(s_test_sak),
                                         &ctx->peer_macsec));
    TEST_ASSERT_NOT_NULL(ctx->peer_macsec);
}

static void security_test_teardown(security_sublayer_test_ctx_t *ctx)
{
    if (ctx->peer_macsec) {
        esp_eth_macsec_test_deinit(ctx->peer_macsec);
        ctx->peer_macsec = NULL;
    }
    sublayer_test_teardown(&ctx->base);
}

static void security_test_setup(security_sublayer_test_ctx_t *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    sublayer_test_create_event_loop(&ctx->base);
    sublayer_test_init_ethernet(&ctx->base);
    sublayer_test_register_l2tap(&ctx->base);
    sublayer_test_register_ctx(&ctx->base);

    esp_eth_security_config_t security_cfg = {
        .enable_eap = false,
        .enable_mka = true,
        .macsec_integrity_only = false,
        .eap_auto_start = false,
    };
    TEST_ESP_OK(esp_eth_security_init(ctx->base.eth_handles[0], &security_cfg,
                                      &ctx->base.security_ctx));

    esp_eth_sublayer_config_t sub_cfg = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    sub_cfg.eth_handle = ctx->base.eth_handles[0];
    TEST_ESP_OK(esp_eth_security_bind_sublayer(ctx->base.security_ctx, &sub_cfg));
    TEST_ASSERT_EQUAL_PTR(ctx->base.security_ctx, sub_cfg.hook_ctx);
    TEST_ASSERT_NOT_NULL(sub_cfg.tx_hook);
    TEST_ASSERT_NOT_NULL(sub_cfg.rx_hook);
    /* MACsec TX scratch is serialized by the sublayer transmit mutex, so the
     * security layer needs no post-TX hook. */
    TEST_ASSERT_NULL(sub_cfg.post_tx_hook);
    TEST_ASSERT_EQUAL_UINT16(ESP_ETH_MACSEC_OVERHEAD, sub_cfg.netif_mtu_overhead);

    TEST_ESP_OK(esp_eth_sublayer_new(&sub_cfg, &ctx->base.sub));
    TEST_ASSERT_EQUAL_PTR(ctx->base.sub, esp_eth_security_get_sublayer(ctx->base.security_ctx));

    TEST_ESP_OK(esp_eth_sublayer_vlan_add(ctx->base.sub, ESP_ETH_SUBLAYER_UNTAGGED_VID,
                                          &ctx->vlan_untagged));
    TEST_ESP_OK(esp_eth_sublayer_vlan_add(ctx->base.sub, SECURITY_TEST_VLAN_ID,
                                          &ctx->vlan_tagged));

    esp_netif_t *untagged = sublayer_test_create_eth_netif(&ctx->base,
                                                            SECURITY_TEST_IFKEY_UNTAGGED,
                                                            "eth_sec");
    esp_netif_t *tagged = sublayer_test_create_eth_netif(&ctx->base,
                                                          SECURITY_TEST_IFKEY_VLAN,
                                                          "eth_sec_vlan");
    TEST_ESP_OK(esp_netif_attach(untagged, ctx->vlan_untagged));
    TEST_ESP_OK(esp_netif_attach(tagged, ctx->vlan_tagged));

    /* Attach leaves the pre-start MTU alone; the stack sets it on START. */
    uint16_t mtu = UINT16_MAX;
    TEST_ESP_OK(esp_netif_get_mtu(untagged, &mtu));
    TEST_ASSERT_EQUAL_UINT16(0, mtu);
    TEST_ESP_OK(esp_netif_get_mtu(tagged, &mtu));
    TEST_ASSERT_EQUAL_UINT16(0, mtu);

    security_configure_macsec(ctx);
    sublayer_test_start_and_wait_connect(&ctx->base);

    /* START applies the MACsec cap to both children. */
    TEST_ESP_OK(esp_netif_get_mtu(untagged, &mtu));
    TEST_ASSERT_EQUAL_UINT16(ETH_MAX_PAYLOAD_LEN - ESP_ETH_MACSEC_OVERHEAD, mtu);
    TEST_ESP_OK(esp_netif_get_mtu(tagged, &mtu));
    TEST_ASSERT_EQUAL_UINT16(ETH_MAX_PAYLOAD_LEN - ESP_ETH_MACSEC_OVERHEAD, mtu);

    TEST_ESP_OK(esp_eth_security_set_secy_policy(ctx->base.security_ctx, true,
                                                 ESP_ETH_MACSEC_VALIDATE_STRICT, true));
    TEST_ESP_OK(esp_eth_security_set_secy_operational(ctx->base.security_ctx, true));
    TEST_ESP_OK(esp_eth_security_set_controlled_port(ctx->base.security_ctx, true));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
}

TEST_CASE("security auth events carry linearized readiness snapshots",
          "[sublayer_security][events][ready]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    esp_eth_security_config_t security_cfg = {
        .session_id = 0x1234,
        .enable_eap = true,
        .enable_mka = false,
        .macsec_integrity_only = false,
        .eap_auto_start = false,
    };
    TEST_ESP_OK(esp_eth_security_init(base.eth_handles[0], &security_cfg,
                                      &base.security_ctx));
    sublayer_test_start_and_wait_connect(&base);

    TEST_ESP_OK(esp_eth_security_set_port_auth(base.security_ctx,
                                               ESP_ETH_PORT_AUTH_AUTHENTICATING));

    security_public_event_capture_t success = {
        .seen = ATOMIC_VAR_INIT(false),
    };
    esp_event_handler_instance_t success_instance = NULL;
    TEST_ESP_OK(esp_event_handler_instance_register(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_AUTH_SUCCESS,
        security_capture_public_event, &success, &success_instance));

    TEST_ESP_OK(esp_eth_security_notify_auth_done(base.security_ctx, true));
    for (int i = 0; i < 500 && !atomic_load(&success.seen); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&success.seen),
                             "AUTH_SUCCESS event was not delivered");
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHORIZED,
                      success.data.port_auth_state);
    TEST_ASSERT_FALSE(success.data.ready);
    TEST_ESP_OK(esp_event_handler_instance_unregister(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_AUTH_SUCCESS,
        success_instance));

    esp_eth_port_auth_state_t port_state = ESP_ETH_PORT_AUTH_DISABLED;
    bool ready = false;
    bool link_up = false;
    esp_err_t last_reason = ESP_FAIL;
    TEST_ESP_OK(esp_eth_security_get_status(base.security_ctx, &port_state,
                                            &ready, &link_up, &last_reason));
    TEST_ASSERT_TRUE(link_up);
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHORIZED, port_state);

    security_public_event_capture_t restart = {
        .seen = ATOMIC_VAR_INIT(false),
    };
    esp_event_handler_instance_t restart_instance = NULL;
    TEST_ESP_OK(esp_event_handler_instance_register(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_AUTH_START,
        security_capture_public_event, &restart, &restart_instance));

    TEST_ESP_OK(esp_eth_security_set_port_auth(base.security_ctx,
                                               ESP_ETH_PORT_AUTH_AUTHENTICATING));
    for (int i = 0; i < 500 && !atomic_load(&restart.seen); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&restart.seen),
                             "AUTH_START event was not delivered");
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHENTICATING,
                      restart.data.port_auth_state);
    TEST_ASSERT_FALSE(restart.data.ready);
    TEST_ESP_OK(esp_event_handler_instance_unregister(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_AUTH_START,
        restart_instance));

    security_public_event_capture_t failure = {
        .seen = ATOMIC_VAR_INIT(false),
    };
    esp_event_handler_instance_t failure_instance = NULL;
    TEST_ESP_OK(esp_event_handler_instance_register(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_AUTH_FAILURE,
        security_capture_public_event, &failure, &failure_instance));

    TEST_ESP_OK(esp_eth_security_notify_auth_done(base.security_ctx, false));
    for (int i = 0; i < 500 && !atomic_load(&failure.seen); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&failure.seen),
                             "AUTH_FAILURE event was not delivered");
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED,
                      failure.data.port_auth_state);
    TEST_ASSERT_FALSE(failure.data.ready);
    TEST_ASSERT_EQUAL(ESP_FAIL, failure.data.reason);
    TEST_ESP_OK(esp_event_handler_instance_unregister(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_AUTH_FAILURE,
        failure_instance));

    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}


TEST_CASE("security MACsec composes with untagged and VLAN sublayer paths",
          "[sublayer_security]")
{
    /* The first fully attached Ethernet netif/MACsec lifecycle may trigger
     * process-lifetime lazy allocations in the network/crypto stacks. Exercise
     * and tear down one complete lifecycle before starting this test's leak
     * baseline. A real per-lifecycle leak will still reproduce below. */
    security_sublayer_test_ctx_t warmup;
    security_test_setup(&warmup);
    security_test_teardown(&warmup);
    sublayer_test_unregister_ctx();
    unity_utils_record_free_mem();

    security_sublayer_test_ctx_t ctx;
    security_test_setup(&ctx);

    uint32_t tx_pn_before = 0;
    TEST_ESP_OK(esp_eth_macsec_get_tx_sa_next_pn(ctx.macsec, 0, &tx_pn_before));

    esp_eth_macsec_stats_t stats_before = {0};
    TEST_ESP_OK(esp_eth_macsec_get_stats(ctx.macsec, &stats_before));

    security_send_and_expect(&ctx, SECURITY_TEST_IFKEY_UNTAGGED,
                             SECURITY_TEST_ETHERTYPE_PLAIN, true);
    security_send_and_expect(&ctx, SECURITY_TEST_IFKEY_VLAN,
                             SECURITY_TEST_ETHERTYPE_VLAN, true);

    uint32_t tx_pn_after = 0;
    TEST_ESP_OK(esp_eth_macsec_get_tx_sa_next_pn(ctx.macsec, 0, &tx_pn_after));
    /* The attached real netifs may emit background stack traffic. The two
     * explicit L2TAP frames must each consume a protected PN, but they need
     * not be the only protected frames during this interval. */
    TEST_ASSERT_TRUE(tx_pn_after >= tx_pn_before + 2);

    esp_eth_macsec_stats_t stats_after_roundtrip = {0};
    TEST_ESP_OK(esp_eth_macsec_get_stats(ctx.macsec, &stats_after_roundtrip));
    TEST_ASSERT_TRUE(stats_after_roundtrip.tx_protected >=
                     stats_before.tx_protected + 2);
    TEST_ASSERT_TRUE(stats_after_roundtrip.rx_validated >=
                     stats_before.rx_validated + 2);

    TEST_ESP_OK(esp_eth_security_set_controlled_port(ctx.base.security_ctx, false));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    /* Snapshot after the synchronous controlled-port close and propagation
     * delay. From this point, neither the explicit frames nor background
     * non-EAPOL traffic may reach MACsec protection/deprotection. */
    esp_eth_macsec_stats_t stats_closed = {0};
    TEST_ESP_OK(esp_eth_macsec_get_stats(ctx.macsec, &stats_closed));

    security_send_and_expect(&ctx, SECURITY_TEST_IFKEY_UNTAGGED,
                             SECURITY_TEST_ETHERTYPE_PLAIN, false);
    security_send_and_expect(&ctx, SECURITY_TEST_IFKEY_VLAN,
                             SECURITY_TEST_ETHERTYPE_VLAN, false);

    esp_eth_macsec_stats_t stats_after_close = {0};
    TEST_ESP_OK(esp_eth_macsec_get_stats(ctx.macsec, &stats_after_close));
    TEST_ASSERT_TRUE(stats_after_close.tx_protected == stats_closed.tx_protected);
    TEST_ASSERT_TRUE(stats_after_close.rx_validated == stats_closed.rx_validated);

    security_test_teardown(&ctx);
    sublayer_test_unregister_ctx();
}


TEST_CASE("MKA controlled traffic stays blocked until full READY",
          "[sublayer_security][ready][fail_closed]")
{
    security_sublayer_test_ctx_t ctx;
    security_test_setup(&ctx);

    /* A frame too short to classify is dropped even while READY. */
    uint8_t runt[ETH_HEADER_LEN - 1] = {0};
    uint8_t *runt_frame = runt;
    uint32_t runt_len = sizeof(runt);
    esp_eth_sublayer_rx_info_t runt_info = {
        .l2_buffer = runt,
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      esp_eth_security_rx_hook(ctx.base.eth_handles[0],
                                               &runt_frame, &runt_len, &runt_info,
                                               ctx.base.security_ctx));

    /* Model the dangerous partial CP/SecY transition explicitly: CP remains
     * authorized while KaY withdraws protectFrames. The session is UNREADY and
     * no controlled plaintext may cross the data path in that interval. */
    TEST_ESP_OK(esp_eth_security_set_secy_policy(ctx.base.security_ctx, false,
                                                 ESP_ETH_MACSEC_VALIDATE_STRICT, false));

    esp_eth_port_auth_state_t port_state = ESP_ETH_PORT_AUTH_DISABLED;
    bool ready = true;
    bool link_up = false;
    esp_err_t last_reason = ESP_OK;
    TEST_ESP_OK(esp_eth_security_get_status(ctx.base.security_ctx, &port_state,
                                            &ready, &link_up, &last_reason));
    TEST_ASSERT_TRUE(link_up);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHORIZED, port_state);
    TEST_ASSERT_FALSE(ready);

    uint8_t frame[64] = {0};
    frame[12] = 0x08;
    frame[13] = 0x00;
    uint8_t *rx_frame = frame;
    uint32_t rx_len = sizeof(frame);
    esp_eth_sublayer_rx_info_t rx_info = {
        .l2_buffer = frame,
    };
    TEST_ASSERT_EQUAL(ESP_FAIL,
                      esp_eth_security_rx_hook(ctx.base.eth_handles[0],
                                               &rx_frame, &rx_len, &rx_info,
                                               ctx.base.security_ctx));

    esp_eth_buf_desc_t desc = {
        .buf = frame,
        .len = sizeof(frame),
    };
    size_t count = 1;
    esp_eth_sublayer_tx_bufs_t tx_bufs = {
        .bufs = &desc,
        .buf_count = &count,
        .buf_capacity = 1,
    };
    TEST_ESP_OK(esp_eth_security_tx_hook(ctx.base.eth_handles[0], &tx_bufs,
                                         ctx.base.security_ctx));
    TEST_ASSERT_EQUAL_UINT32(0, count);

    security_test_teardown(&ctx);
    sublayer_test_unregister_ctx();
}


typedef struct {
    esp_eth_security_session_t *session;
    atomic_bool done;
    esp_err_t fill_result;
    esp_err_t quiesce_result;
    unsigned int queued;
} security_teardown_event_ctx_t;

static void security_teardown_from_full_event_queue(void *arg,
                                                    esp_event_base_t event_base,
                                                    int32_t event_id,
                                                    void *event_data)
{
    security_teardown_event_ctx_t *ctx = arg;
    esp_err_t ret;
    unsigned int queued = 0;

    do {
        ret = esp_event_post(SECURITY_TEST_TEARDOWN_EVENT,
                             SECURITY_TEST_TEARDOWN_FILL,
                             NULL, 0, 0);
        if (ret == ESP_OK) {
            queued++;
        }
    } while (ret == ESP_OK);

    ctx->queued = queued;
    ctx->fill_result = ret;
    ctx->quiesce_result = esp_eth_security_session_quiesce(ctx->session);
    atomic_store(&ctx->done, true);
    (void)event_base;
    (void)event_id;
    (void)event_data;
}

TEST_CASE("security teardown retries after full default event queue",
          "[sublayer_security][handler][event_queue][lifecycle]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_MKA_PSK;
    cfg.eap_auto_start = false;
    memset(cfg.mka_psk.cak, 0x5a, 16);
    cfg.mka_psk.cak_len = 16;
    memset(cfg.mka_psk.ckn, 0xa5, 8);
    cfg.mka_psk.ckn_len = 8;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    security_teardown_event_ctx_t teardown = {
        .session = session,
        .done = ATOMIC_VAR_INIT(false),
        .fill_result = ESP_OK,
        .quiesce_result = ESP_OK,
    };
    esp_event_handler_instance_t trigger_instance = NULL;
    TEST_ESP_OK(esp_event_handler_instance_register(
        SECURITY_TEST_TEARDOWN_EVENT, SECURITY_TEST_TEARDOWN_TRIGGER,
        security_teardown_from_full_event_queue, &teardown, &trigger_instance));
    TEST_ESP_OK(esp_event_post(SECURITY_TEST_TEARDOWN_EVENT,
                               SECURITY_TEST_TEARDOWN_TRIGGER,
                               NULL, 0, pdMS_TO_TICKS(1000)));

    for (int i = 0; i < 2000 && !atomic_load(&teardown.done); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&teardown.done),
                             "teardown callback did not complete");
    TEST_ASSERT_GREATER_THAN_UINT32(0, teardown.queued);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, teardown.fill_result);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, teardown.quiesce_result);

#if CONFIG_ETH_802_1X_ENABLE
    /* Control APIs must not revive a session whose quiesce has started. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_security_session_auth_start(session));
#endif

    TEST_ESP_OK(esp_event_handler_instance_unregister(
        SECURITY_TEST_TEARDOWN_EVENT, SECURITY_TEST_TEARDOWN_TRIGGER,
        trigger_instance));

    /* The failed callback-context teardown must leave the session and every
     * still-registered handler alive. Retrying from this task can synchronously
     * detach the handlers and finish destruction without a stale callback. */
    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));

    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}


#if CONFIG_ETH_802_1X_ENABLE

typedef struct {
    esp_eth_handle_t eth_handle;
    atomic_bool done;
    esp_err_t result;
} security_eap_stop_task_ctx_t;

static void security_eap_stop_task(void *arg)
{
    security_eap_stop_task_ctx_t *ctx = arg;
    ctx->result = esp_eth_eap_stop(ctx->eth_handle);
    atomic_store(&ctx->done, true);
    vTaskDelete(NULL);
}

static void security_eap_start_task(void *arg)
{
    security_eap_stop_task_ctx_t *ctx = arg;
    ctx->result = esp_eth_eap_start(ctx->eth_handle);
    atomic_store(&ctx->done, true);
    vTaskDelete(NULL);
}


TEST_CASE("security link enqueue failures reconcile MKA stop and restart",
          "[sublayer_security][handler][eloop_fault][mka]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_MKA_PSK;
    cfg.eap_auto_start = false;
    memset(cfg.mka_psk.cak, 0x11, 16);
    cfg.mka_psk.cak_len = 16;
    memset(cfg.mka_psk.ckn, 0x22, 8);
    cfg.mka_psk.ckn_len = 8;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);
    TEST_ESP_OK(esp_eth_mka_start(base.eth_handles[0]));

    esp_eth_mka_runtime_status_t status = {0};
    TEST_ESP_OK(esp_eth_mka_get_runtime_status(base.eth_handles[0], &status));
    TEST_ASSERT_TRUE(status.active);

    esp_eth_handle_t handle = base.eth_handles[0];
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    for (int i = 0; i < 500; i++) {
        TEST_ESP_OK(esp_eth_mka_get_runtime_status(handle, &status));
        if (!status.active) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_FALSE_MESSAGE(status.active,
                              "link-down enqueue failure left MKA active");

    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    for (int i = 0; i < 500; i++) {
        TEST_ESP_OK(esp_eth_mka_get_runtime_status(handle, &status));
        if (status.active) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(status.active,
                             "link-up enqueue failure did not restart PSK MKA");

    /* Cross the two execution modes deliberately. Hold the dispatcher so the
     * first event stays queued, then force allocation failure for the opposite
     * event. The direct fallback records a newer generation and blocks on the
     * dispatcher; after release, the stale queued callback must self-reject. */
    eloop_dispatch_acquire();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    eloop_dispatch_release();

    for (int i = 0; i < 500; i++) {
        TEST_ESP_OK(esp_eth_mka_get_runtime_status(handle, &status));
        if (!status.active) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_FALSE_MESSAGE(status.active,
                              "stale queued link-up resurrected MKA after link-down");

    eloop_dispatch_acquire();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    eloop_dispatch_release();

    for (int i = 0; i < 500; i++) {
        TEST_ESP_OK(esp_eth_mka_get_runtime_status(handle, &status));
        if (status.active) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(status.active,
                             "stale queued link-down stopped a newer reconnect");

    /* A rapid DOWN->UP while MKA is already active must retire and recreate
     * the generation, not merely preserve final link=UP. Force the UP through
     * the synchronous allocation-failure path while the queued DOWN is stale. */
    uint32_t generation_before = esp_eth_mka_test_generation(handle);
    TEST_ASSERT_GREATER_THAN_UINT32(0, generation_before);
    eloop_dispatch_acquire();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    eloop_dispatch_release();

    for (int i = 0; i < 500; i++) {
        TEST_ESP_OK(esp_eth_mka_get_runtime_status(handle, &status));
        if (status.active &&
                esp_eth_mka_test_generation(handle) > generation_before) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(status.active,
                             "rapid link recovery left MKA inactive");
    TEST_ASSERT_GREATER_THAN_UINT32(
        generation_before, esp_eth_mka_test_generation(handle));

    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_STOP,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

TEST_CASE("integrated MKA permanently fail-closes a second remote SCI",
          "[sublayer_security][mka][topology]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_MKA_PSK;
    cfg.eap_auto_start = false;
    memset(cfg.mka_psk.cak, 0x31, 16);
    cfg.mka_psk.cak_len = 16;
    memset(cfg.mka_psk.ckn, 0x42, 8);
    cfg.mka_psk.ckn_len = 8;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    uint8_t sci_a[8] = {0x02, 0, 0, 0, 0, 1, 0, 1};
    uint8_t sci_b[8] = {0x02, 0, 0, 0, 0, 2, 0, 1};
    TEST_ESP_OK(esp_eth_mka_test_create_receive_sc(base.eth_handles[0], sci_a));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      esp_eth_mka_test_create_receive_sc(base.eth_handles[0],
                                                         sci_b));
    /* Once a generation sees an unsupported second SCI, even the original
     * SCI cannot reopen it; restart must create a fresh MKA generation. */
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      esp_eth_mka_test_create_receive_sc(base.eth_handles[0],
                                                         sci_a));

    esp_eth_port_auth_state_t state = ESP_ETH_PORT_AUTH_AUTHORIZED;
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

TEST_CASE("Ethernet EAP NAK is session-scoped and password copy is zeroized",
          "[sublayer_security][eap][policy][zeroize]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    static const uint8_t password[] = "sensitive-test-password";
    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    cfg.eap_auto_start = false;
    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&cfg);
    cfg.eap.password = password;
    cfg.eap.password_len = sizeof(password) - 1;
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    uint8_t nak[32] = {0};
    size_t nak_len = 0;
    TEST_ESP_OK(esp_eth_eap_test_build_nak(base.eth_handles[0],
                                            EAP_TYPE_TLS, 0x42,
                                            nak, sizeof(nak), &nak_len));
    TEST_ASSERT_EQUAL_UINT32(sizeof(struct eap_hdr) + 2, nak_len);
    const struct eap_hdr *hdr = (const struct eap_hdr *)nak;
    TEST_ASSERT_EQUAL_UINT8(EAP_CODE_RESPONSE, hdr->code);
    TEST_ASSERT_EQUAL_UINT8(0x42, hdr->identifier);
    TEST_ASSERT_EQUAL_UINT16(nak_len, be_to_host16(hdr->length));
    TEST_ASSERT_EQUAL_UINT8(EAP_TYPE_NAK, nak[sizeof(*hdr)]);
    TEST_ASSERT_EQUAL_UINT8(EAP_TYPE_PEAP, nak[sizeof(*hdr) + 1]);

    esp_eth_eap_test_reset_password_zeroization();
    TEST_ESP_OK(esp_eth_eap_stop(base.eth_handles[0]));
    size_t zeroized_len = 0;
    TEST_ASSERT_TRUE(esp_eth_eap_test_password_copy_zeroized(&zeroized_len));
    TEST_ASSERT_EQUAL_UINT32(sizeof(password) - 1, zeroized_len);

    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

TEST_CASE("malformed EAP Request cannot claim authenticator or tear down authorization",
          "[sublayer_security][eap][validation]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    cfg.eap_auto_start = false;
    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&cfg);
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    esp_eth_handle_t handle = base.eth_handles[0];
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_eth_eap_test_start_now(handle));

    static const uint8_t pae_group[ETH_ALEN] =
        {0x01, 0x80, 0xC2, 0x00, 0x00, 0x03};
    static const uint8_t bad_src[ETH_ALEN] =
        {0x02, 0x00, 0x00, 0x00, 0x00, 0x41};
    static const uint8_t good_src[ETH_ALEN] =
        {0x02, 0x00, 0x00, 0x00, 0x00, 0x42};

    uint8_t malformed[14 + sizeof(struct ieee802_1x_hdr) +
                      sizeof(struct eap_hdr)] = {0};
    memcpy(malformed, pae_group, ETH_ALEN);
    memcpy(malformed + ETH_ALEN, bad_src, ETH_ALEN);
    malformed[12] = 0x88;
    malformed[13] = 0x8e;
    struct ieee802_1x_hdr *eapol =
        (struct ieee802_1x_hdr *)(malformed + 14);
    eapol->version = 2;
    eapol->type = IEEE802_1X_TYPE_EAP_PACKET;
    eapol->length = host_to_be16(sizeof(struct eap_hdr));
    struct eap_hdr *eap =
        (struct eap_hdr *)(malformed + 14 + sizeof(*eapol));
    eap->code = EAP_CODE_REQUEST;
    eap->identifier = 0x21;
    eap->length = host_to_be16(sizeof(struct eap_hdr));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      esp_eth_eap_test_rx_frame(handle, malformed,
                                                sizeof(malformed)));

    /* A malformed first Request must not claim auth_addr. Prove it by sending
     * a valid Request from a different source and requiring it to be accepted. */
    uint8_t valid[14 + sizeof(struct ieee802_1x_hdr) +
                  sizeof(struct eap_hdr) + 1] = {0};
    memcpy(valid, pae_group, ETH_ALEN);
    memcpy(valid + ETH_ALEN, good_src, ETH_ALEN);
    valid[12] = 0x88;
    valid[13] = 0x8e;
    eapol = (struct ieee802_1x_hdr *)(valid + 14);
    eapol->version = 2;
    eapol->type = IEEE802_1X_TYPE_EAP_PACKET;
    eapol->length = host_to_be16(sizeof(struct eap_hdr) + 1);
    eap = (struct eap_hdr *)(valid + 14 + sizeof(*eapol));
    eap->code = EAP_CODE_REQUEST;
    eap->identifier = 0x22;
    eap->length = host_to_be16(sizeof(struct eap_hdr) + 1);
    valid[14 + sizeof(*eapol) + sizeof(*eap)] = EAP_TYPE_IDENTITY;
    TEST_ESP_OK(esp_eth_eap_test_rx_frame(handle, valid, sizeof(valid)));

    esp_eth_eap_test_pause_success_commit(false);
    TEST_ESP_OK(esp_eth_eap_test_schedule_success(handle, 0x22));
    esp_eth_port_auth_state_t state = ESP_ETH_PORT_AUTH_UNAUTHORIZED;
    for (int i = 0; i < 200; i++) {
        state = security_test_get_port_state(session);
        if (state == ESP_ETH_PORT_AUTH_AUTHORIZED) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHORIZED, state);

    /* Once authorized, the same malformed Request from the learned
     * authenticator must be rejected before the unsolicited-reauth path can
     * withdraw authorization or tear down the current EAP state machine. */
    memcpy(malformed + ETH_ALEN, good_src, ETH_ALEN);
    eap = (struct eap_hdr *)(malformed + 14 + sizeof(struct ieee802_1x_hdr));
    eap->identifier = 0x23;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      esp_eth_eap_test_rx_frame(handle, malformed,
                                                sizeof(malformed)));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHORIZED, state);
    vTaskDelay(pdMS_TO_TICKS(20));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHORIZED, state);

    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_STOP,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

TEST_CASE("EAP STOP linearizes against an admitted START",
          "[sublayer_security][eap][start_stop_race]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    cfg.eap_auto_start = false;
    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&cfg);
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    esp_eth_handle_t handle = base.eth_handles[0];
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    esp_eth_eap_test_pause_start_commit(true);
    security_eap_stop_task_ctx_t start = {
        .eth_handle = handle,
        .result = ESP_FAIL,
    };
    atomic_init(&start.done, false);
    TEST_ASSERT_EQUAL(pdPASS,
                      xTaskCreate(security_eap_start_task, "eap_start_test",
                                  4096, &start, 5, NULL));
    for (int i = 0; i < 200 && !esp_eth_eap_test_start_commit_entered(); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(esp_eth_eap_test_start_commit_entered(),
                             "START did not reach deterministic intent barrier");

    security_eap_stop_task_ctx_t stop = {
        .eth_handle = handle,
        .result = ESP_FAIL,
    };
    atomic_init(&stop.done, false);
    TEST_ASSERT_EQUAL(pdPASS,
                      xTaskCreate(security_eap_stop_task, "eap_stop_start_race",
                                  4096, &stop, 5, NULL));
    vTaskDelay(pdMS_TO_TICKS(30));
    TEST_ASSERT_FALSE_MESSAGE(atomic_load(&stop.done),
                              "STOP crossed START's dispatcher-owned commit boundary");

    esp_eth_eap_test_pause_start_commit(false);
    for (int i = 0; i < 500 &&
            (!atomic_load(&start.done) || !atomic_load(&stop.done)); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&start.done), "START did not complete");
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&stop.done), "STOP did not complete");
    TEST_ESP_OK(start.result);
    TEST_ESP_OK(stop.result);
    TEST_ASSERT_FALSE_MESSAGE(esp_eth_eap_test_desired_running(handle),
                              "STOP did not own the terminal desired-running state");
    TEST_ASSERT_FALSE_MESSAGE(esp_eth_eap_test_start_timer_registered(handle),
                              "deferred START work survived terminal STOP");

    static const uint8_t new_identity[] = "after-stop";
    TEST_ESP_OK(esp_eth_eap_set_identity(handle, new_identity,
                                         sizeof(new_identity) - 1));
    esp_eth_port_auth_state_t state = ESP_ETH_PORT_AUTH_AUTHORIZED;
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);
    vTaskDelay(pdMS_TO_TICKS(50));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_STOP,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}


TEST_CASE("link loss linearizes against EAP Success and READY publication",
          "[sublayer_security][eap][link_race]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    cfg.eap_auto_start = false;
    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&cfg);
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    esp_eth_handle_t handle = base.eth_handles[0];
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    /* First force DISCONNECTED to commit while an already-admitted EAP
     * Success is paused just before the security-core commit. The stale
     * completion must not reopen EAP-only authorization. */
    esp_eth_eap_test_pause_success_commit(true);
    TEST_ESP_OK(esp_eth_eap_test_schedule_success(handle, 0x61));
    for (int i = 0; i < 200 && !esp_eth_eap_test_success_commit_entered(); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(esp_eth_eap_test_success_commit_entered(),
                             "Success did not reach pre-security barrier");

    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    esp_eth_eap_test_pause_success_commit(false);
    vTaskDelay(pdMS_TO_TICKS(30));

    esp_eth_port_auth_state_t state = ESP_ETH_PORT_AUTH_AUTHORIZED;
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    /* Even a direct core authorization request while the physical link is
     * down must not leave the externally visible port-state enum authorized. */
    esp_eth_security_ctx_t *security_ctx =
        esp_eth_security_session_test_get_security_ctx(session);
    TEST_ASSERT_NOT_NULL(security_ctx);
    TEST_ESP_OK(esp_eth_security_set_port_auth(
        security_ctx, ESP_ETH_PORT_AUTH_AUTHORIZED));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    /* Reconnect and pause inside the READY recompute while gate_lock is held.
     * DISCONNECTED must serialize after that commit and therefore be the final
     * state; an older READY snapshot can no longer publish after link-down. */
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    esp_eth_security_test_pause_ready_commit(true);
    TEST_ESP_OK(esp_eth_eap_test_schedule_success(handle, 0x62));
    for (int i = 0; i < 200 && !esp_eth_security_test_ready_commit_entered(); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(esp_eth_security_test_ready_commit_entered(),
                             "READY recompute did not reach deterministic barrier");

    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(20));
    esp_eth_security_test_pause_ready_commit(false);

    for (int i = 0; i < 200; i++) {
        state = security_test_get_port_state(session);
        if (state == ESP_ETH_PORT_AUTH_UNAUTHORIZED) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);
    vTaskDelay(pdMS_TO_TICKS(30));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_STOP,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}


TEST_CASE("EAP STOP linearizes against an admitted Success",
          "[sublayer_security][eap][stop_race]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    cfg.eap_auto_start = false;
    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&cfg);
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    /* Model an admitted Success on a live link. Without the generation fence
     * this callback would be capable of authorizing the EAP-only port. */
    esp_eth_handle_t handle = base.eth_handles[0];
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    esp_eth_eap_test_pause_success_commit(true);
    TEST_ESP_OK(esp_eth_eap_test_schedule_success(handle, 0x31));
    for (int i = 0; i < 200 && !esp_eth_eap_test_success_commit_entered(); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(esp_eth_eap_test_success_commit_entered(),
                             "Success callback did not reach deterministic barrier");

    security_eap_stop_task_ctx_t stop = {
        .eth_handle = base.eth_handles[0],
        .result = ESP_FAIL,
    };
    atomic_init(&stop.done, false);
    TEST_ASSERT_EQUAL(pdPASS,
                      xTaskCreate(security_eap_stop_task, "eap_stop_test",
                                  4096, &stop, 5, NULL));
    vTaskDelay(pdMS_TO_TICKS(30));
    TEST_ASSERT_FALSE_MESSAGE(atomic_load(&stop.done),
                              "STOP returned while Success still owned dispatcher");

    esp_eth_eap_test_pause_success_commit(false);
    for (int i = 0; i < 500 && !atomic_load(&stop.done); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&stop.done), "STOP did not complete");
    TEST_ESP_OK(stop.result);

    esp_eth_port_auth_state_t state = ESP_ETH_PORT_AUTH_AUTHORIZED;
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);
    vTaskDelay(pdMS_TO_TICKS(50));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    /* EAP STOP is a protocol boundary, not the physical Ethernet STOP
     * required by the security-session lifetime contract. Complete the
     * physical stop before deleting the session so this race regression does
     * not depend on incidental driver/event timing during cleanup. */
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_STOP,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}


TEST_CASE("EAP method and timer failures fail closed without stale work",
          "[sublayer_security][eap][eloop_fault]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    cfg.eap_auto_start = false;
    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&cfg);
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;
    cfg.auth_timeout_ms = 1000;
    cfg.max_retries = 2;

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    /* Make the security core observe a physical link before exercising the
     * start callback's initial-deadline path. */
    esp_eth_handle_t handle = base.eth_handles[0];
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_CONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    esp_eth_port_auth_state_t state = ESP_ETH_PORT_AUTH_AUTHORIZED;

    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_eth_eap_test_start_now(handle));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    uint8_t identity_req[sizeof(struct eap_hdr) + 1] = {0};
    struct eap_hdr *hdr = (struct eap_hdr *)identity_req;
    hdr->code = EAP_CODE_REQUEST;
    hdr->identifier = 0x11;
    hdr->length = host_to_be16(sizeof(identity_req));
    identity_req[sizeof(*hdr)] = EAP_TYPE_IDENTITY;
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_eth_eap_test_process_packet(handle,
                                                identity_req,
                                                sizeof(identity_req)));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_eth_eap_test_fire_auth_timeout(handle));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ESP_OK(esp_eth_eap_test_fire_reauth_timeout(handle));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    /* A method-init failure must clear sm->m as well as the private context.
     * A same-type retry must never call process() with a NULL method context. */
    uint8_t peap_req[sizeof(struct eap_hdr) + 1] = {0};
    hdr = (struct eap_hdr *)peap_req;
    hdr->code = EAP_CODE_REQUEST;
    hdr->identifier = 0x22;
    hdr->length = host_to_be16(sizeof(peap_req));
    peap_req[sizeof(*hdr)] = EAP_TYPE_PEAP;
    esp_eth_eap_test_fail_next_method_init();
    TEST_ESP_OK(esp_eth_eap_test_process_packet(handle, peap_req,
                                                sizeof(peap_req)));
    TEST_ASSERT_TRUE(esp_eth_eap_test_method_context_consistent(handle));
    hdr->identifier++;
    TEST_ESP_OK(esp_eth_eap_test_process_packet(handle, peap_req,
                                                sizeof(peap_req)));
    TEST_ASSERT_TRUE(esp_eth_eap_test_method_context_consistent(handle));

    /* Authorize an idle EAP-only session and verify enabled -> disabled ->
     * enabled reauth-period updates cancel and recreate the live timer. */
    TEST_ESP_OK(esp_eth_eap_test_schedule_success(handle, 0x33));
    for (int i = 0; i < 200; i++) {
        state = security_test_get_port_state(session);
        if (state == ESP_ETH_PORT_AUTH_AUTHORIZED) {
            break;
        }
        vTaskDelay(1);
    }
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_AUTHORIZED, state);

    TEST_ESP_OK(esp_eth_eap_set_reauth_period(handle, 5));
    TEST_ASSERT_TRUE(esp_eth_eap_test_reauth_timer_registered(handle));
    TEST_ESP_OK(esp_eth_eap_set_reauth_period(handle, 0));
    TEST_ASSERT_FALSE(esp_eth_eap_test_reauth_timer_registered(handle));
    TEST_ESP_OK(esp_eth_eap_set_reauth_period(handle, 7));
    TEST_ASSERT_TRUE(esp_eth_eap_test_reauth_timer_registered(handle));

    TEST_ESP_OK(esp_eth_eap_set_reauth_period(handle, 0));
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM,
                      esp_eth_eap_set_reauth_period(handle, 5));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    /* The post-Success periodic-arm path has its own failure boundary. Pause
     * the admitted Success after it has been dequeued, inject allocation
     * failure, then release it into the periodic timer arm. */
    TEST_ESP_OK(esp_eth_eap_set_reauth_period(handle, 0));
    TEST_ESP_OK(esp_eth_eap_set_reauth_period(handle, 5));
    /* The setter cannot arm while unauthorized, so the next arm is Success. */
    esp_eth_eap_test_pause_success_commit(true);
    TEST_ESP_OK(esp_eth_eap_test_schedule_success(handle, 0x44));
    for (int i = 0; i < 200 && !esp_eth_eap_test_success_commit_entered(); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE(esp_eth_eap_test_success_commit_entered());
    esp_supplicant_test_eloop_fail_next_timeout_alloc();
    esp_eth_eap_test_pause_success_commit(false);
    vTaskDelay(pdMS_TO_TICKS(30));
    state = security_test_get_port_state(session);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, state);

    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_event_post(ETH_EVENT, ETHERNET_EVENT_STOP,
                               &handle, sizeof(handle),
                               pdMS_TO_TICKS(1000)));
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));
    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

TEST_CASE("manual EAP STOP retires only the EAP-derived MKA generation",
          "[sublayer_security][eap][mka][stop]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    esp_eth_security_session_config_t cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_MKA;
    cfg.eap_auto_start = false;
    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&cfg);

    esp_eth_security_session_t *session = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);

    uint8_t msk[32];
    uint8_t peer[ETH_ALEN] = {0x02, 0, 0, 0, 0, 0x55};
    uint8_t sid[16];
    memset(msk, 0x5a, sizeof(msk));
    memset(sid, 0xa5, sizeof(sid));
    TEST_ESP_OK(esp_eth_mka_notify_eap_success(base.eth_handles[0],
                                                msk, sizeof(msk), peer,
                                                sid, sizeof(sid)));

    esp_eth_mka_runtime_status_t before = {0};
    TEST_ESP_OK(esp_eth_mka_get_runtime_status(base.eth_handles[0], &before));
    TEST_ASSERT_TRUE(before.active);
    unity_utils_record_free_mem();

    TEST_ESP_OK(esp_eth_eap_stop(base.eth_handles[0]));

    esp_eth_mka_runtime_status_t after = {0};
    TEST_ESP_OK(esp_eth_mka_get_runtime_status(base.eth_handles[0], &after));
    TEST_ASSERT_FALSE(after.active);
    TEST_ASSERT_FALSE(after.kay_active);
    TEST_ASSERT_EQUAL_UINT8(0, after.rx_sa_created_mask);
    TEST_ASSERT_EQUAL_UINT8(0, after.tx_sa_created_mask);
    TEST_ASSERT_EQUAL_UINT8(0, after.rx_sa_enabled_mask);
    TEST_ASSERT_EQUAL_UINT8(0, after.tx_sa_enabled_mask);

    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

TEST_CASE("Ethernet EAP requires trusted server identity and validates method policy",
          "[sublayer_security][eap][policy]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_ctx(&base);

    static const uint8_t dummy_ca[] = "test-ca";
    esp_eth_security_session_config_t cfg = ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    cfg.eth_handle = base.eth_handles[0];
    cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    cfg.eap_auto_start = false;

    esp_eth_security_session_t *session = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_security_session_new(&cfg, &session));
    TEST_ASSERT_NULL(session);

    cfg.eap.ca_cert = dummy_ca;
    cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_security_session_new(&cfg, &session));
    TEST_ASSERT_NULL(session);

    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_ALL | (1U << 31);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_security_session_new(&cfg, &session));
    TEST_ASSERT_NULL(session);

    /* Optional credential pointers and lengths are one contract. */
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;
    cfg.eap.password = NULL;
    cfg.eap.password_len = 4;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_security_session_new(&cfg, &session));
    TEST_ASSERT_NULL(session);
    cfg.eap.password_len = 0;

    /* TLS-only cannot be usable without a client identity keypair. */
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_TLS;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_security_session_new(&cfg, &session));
    TEST_ASSERT_NULL(session);

    /* Password-based tunneled methods are unusable without a real identity
     * and password; reject the impossible configuration at session creation. */
    cfg.eap.allowed_methods = ESP_ETH_SECURITY_EAP_METHOD_PEAP;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_security_session_new(&cfg, &session));
    TEST_ASSERT_NULL(session);

    static const char embedded_nul_domain[] = "radius.test.local\0unexpected";
    cfg.eap.server_domain = embedded_nul_domain;
    cfg.eap.server_domain_len = sizeof(embedded_nul_domain) - 1;
    security_set_valid_tunneled_eap_credentials(&cfg);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_security_session_new(&cfg, &session));
    TEST_ASSERT_NULL(session);

    cfg.eap.server_domain = "radius.test.local";
    cfg.eap.server_domain_len = -1;
    TEST_ESP_OK(esp_eth_security_session_new(&cfg, &session));
    security_test_create_sublayer(&base, session);
    TEST_ASSERT_NOT_NULL(session);
    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    sublayer_test_delete_sublayer(&base);
    TEST_ESP_OK(esp_eth_security_session_del(session));
    session = NULL;

    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}

static esp_err_t security_test_foreign_rx_hook(esp_eth_handle_t eth, uint8_t **buf, uint32_t *len,
                                               esp_eth_sublayer_rx_info_t *info, void *ctx)
{
    (void)eth; (void)buf; (void)len; (void)info; (void)ctx;
    return ESP_OK;
}

TEST_CASE("security session attaches during sublayer construction and outlives STOP",
          "[sublayer_security][ownership]")
{
    sublayer_test_ctx_t base = {0};
    sublayer_test_create_event_loop(&base);
    sublayer_test_init_ethernet(&base);
    sublayer_test_register_l2tap(&base);
    sublayer_test_register_ctx(&base);

    esp_eth_security_session_config_t eap_cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    eap_cfg.mode = ESP_ETH_SECURITY_MODE_EAP_ONLY;
    eap_cfg.eap_auto_start = false;
    static const uint8_t dummy_ca[] = "test-ca";
    eap_cfg.eap.ca_cert = dummy_ca;
    eap_cfg.eap.ca_cert_len = sizeof(dummy_ca) - 1;
    eap_cfg.eap.server_domain = "radius.test.local";
    eap_cfg.eap.server_domain_len = -1;
    security_set_valid_tunneled_eap_credentials(&eap_cfg);

    esp_eth_security_session_t *session = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_eth_security_session_new(&eap_cfg, &session));
    TEST_ASSERT_NULL(session);

    eap_cfg.eth_handle = base.eth_handles[0];
    TEST_ESP_OK(esp_eth_security_session_new(&eap_cfg, &session));
    TEST_ASSERT_NULL(esp_eth_security_session_get_sublayer(session));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_driver_uninstall(eap_cfg.eth_handle));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_security_session_auth_start(session));

    esp_eth_sublayer_config_t sub_cfg = ESP_ETH_SUBLAYER_CONFIG_DEFAULT();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_eth_security_session_configure_sublayer(session, &sub_cfg));
    sub_cfg.eth_handle = eap_cfg.eth_handle;
    sub_cfg.rx_hook = security_test_foreign_rx_hook;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_security_session_configure_sublayer(session, &sub_cfg));
    TEST_ASSERT_TRUE(sub_cfg.rx_hook == security_test_foreign_rx_hook);
    TEST_ASSERT_NULL(sub_cfg.hook_ctx);
    sub_cfg.rx_hook = NULL;
    sub_cfg.netif_mtu_overhead = 48;
    sub_cfg.transmit_mutex_timeout_ms = 25;
    TEST_ESP_OK(esp_eth_security_session_configure_sublayer(session, &sub_cfg));
    TEST_ASSERT_NOT_NULL(sub_cfg.attach_hook);
    TEST_ASSERT_NOT_NULL(sub_cfg.detach_hook);
    TEST_ASSERT_EQUAL_UINT16(48, sub_cfg.netif_mtu_overhead);
    TEST_ASSERT_EQUAL_UINT32(25, sub_cfg.transmit_mutex_timeout_ms);
    TEST_ASSERT_NULL(esp_eth_security_session_get_sublayer(session));

    TEST_ESP_OK(esp_eth_sublayer_new(&sub_cfg, &base.sub));
    esp_eth_sublayer_handle_t sub = base.sub;
    TEST_ASSERT_EQUAL_PTR(sub, esp_eth_security_session_get_sublayer(session));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_sublayer_del(sub));
    esp_eth_sublayer_handle_t duplicate_sub = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_sublayer_new(&sub_cfg, &duplicate_sub));
    TEST_ASSERT_NULL(duplicate_sub);
    TEST_ASSERT_EQUAL_PTR(sub, esp_eth_security_session_get_sublayer(session));

    esp_netif_t *netif = sublayer_test_create_eth_netif(&base, "sec_own", "sec_own");
    esp_eth_sublayer_vlan_handle_t untagged = NULL;
    TEST_ESP_OK(esp_eth_sublayer_vlan_add(sub, ESP_ETH_SUBLAYER_UNTAGGED_VID, &untagged));
    TEST_ESP_OK(esp_netif_attach(netif, untagged));

#if CONFIG_ETH_SUBLAYER_VLAN_SUPPORT
    esp_netif_t *tagged_netif =
        sublayer_test_create_eth_netif(&base, "sec_vlan", "sec_vlan");
    esp_eth_sublayer_vlan_handle_t tagged = NULL;
    TEST_ESP_OK(esp_eth_sublayer_vlan_add(sub, SECURITY_TEST_VLAN_ID, &tagged));
    TEST_ESP_OK(esp_netif_attach(tagged_netif, tagged));
#endif

    /* The owner claim is per physical Ethernet driver, not per protocol
     * registry. A cross-mode MKA-only session must be rejected as well. */
    esp_eth_security_session_config_t mka_cfg =
        ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    mka_cfg.eth_handle = base.eth_handles[0];
    mka_cfg.mode = ESP_ETH_SECURITY_MODE_MKA_PSK;
    mka_cfg.eap_auto_start = false;
    memset(mka_cfg.mka_psk.cak, 0x11, 16);
    mka_cfg.mka_psk.cak_len = 16;
    memset(mka_cfg.mka_psk.ckn, 0x22, 8);
    mka_cfg.mka_psk.ckn_len = 8;
    esp_eth_security_session_t *duplicate = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_security_session_new(&mka_cfg, &duplicate));
    TEST_ASSERT_NULL(duplicate);

    esp_eth_security_session_status_t status = {0};
    TEST_ESP_OK(esp_eth_security_session_get_status(session, &status));
    TEST_ASSERT_TRUE(status.session_id != 0);
    TEST_ASSERT_TRUE(esp_eth_security_session_get_id(session) ==
                     status.session_id);
    const uint64_t first_session_id = status.session_id;
    TEST_ASSERT_EQUAL(ESP_ETH_SECURITY_MODE_EAP_ONLY, status.mode);
    TEST_ASSERT_EQUAL(ESP_ETH_PORT_AUTH_UNAUTHORIZED, status.port_auth_state);
    TEST_ASSERT_FALSE(status.link_up);
    TEST_ASSERT_FALSE(status.ready);
    TEST_ASSERT_EQUAL(ESP_OK, status.last_reason);

#if CONFIG_ETH_MACSEC_TEST_ENABLE
    security_public_event_capture_t capture = {
        .seen = ATOMIC_VAR_INIT(false),
    };
    esp_event_handler_instance_t security_event_instance = NULL;
    TEST_ESP_OK(esp_event_handler_instance_register(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_SESSION_FAILURE,
        security_capture_public_event, &capture, &security_event_instance));
    TEST_ESP_OK(esp_eth_security_fail_session(
        esp_eth_security_session_test_get_security_ctx(session), ESP_FAIL));
    for (int i = 0; i < 500 && !atomic_load(&capture.seen); i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&capture.seen),
                             "security public event was not delivered");
    TEST_ASSERT_EQUAL(ESP_ETH_SECURITY_EVENT_SESSION_FAILURE, capture.event_id);
    TEST_ASSERT_EQUAL_PTR(base.eth_handles[0], capture.data.eth_handle);
    TEST_ASSERT_TRUE(first_session_id == capture.data.session_id);
    TEST_ESP_OK(esp_event_handler_instance_unregister(
        ETH_SECURITY_EVENT, ESP_ETH_SECURITY_EVENT_SESSION_FAILURE,
        security_event_instance));
#endif

    /* Manual auth start must honor the security-owned physical-link state. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_security_session_auth_start(session));

    /* START invalidates the initial stopped state. Quiesce fail-closes but is
     * intentionally not a substitute for observing physical STOP: the hooks
     * must stay on the sublayer while Ethernet is running. */
    TEST_ESP_OK(esp_eth_start(base.eth_handles[0]));
    EventBits_t bits = xEventGroupWaitBits(base.eg, SUBLAYER_TEST_ETH_START_BIT,
                                          pdTRUE, pdTRUE,
                                          pdMS_TO_TICKS(SUBLAYER_TEST_ETH_START_TIMEOUT_MS));
    TEST_ASSERT_BITS(SUBLAYER_TEST_ETH_START_BIT, SUBLAYER_TEST_ETH_START_BIT, bits);

    TEST_ESP_OK(esp_eth_security_session_quiesce(session));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_security_session_del(session));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_sublayer_del(sub));
    TEST_ASSERT_EQUAL_PTR(sub, esp_eth_security_session_get_sublayer(session));
    TEST_ESP_OK(esp_eth_stop(base.eth_handles[0]));
    bits = xEventGroupWaitBits(base.eg, SUBLAYER_TEST_ETH_STOP_BIT,
                               pdTRUE, pdTRUE,
                               pdMS_TO_TICKS(SUBLAYER_TEST_ETH_STOP_TIMEOUT_MS));
    TEST_ASSERT_BITS(SUBLAYER_TEST_ETH_STOP_BIT, SUBLAYER_TEST_ETH_STOP_BIT, bits);
    vTaskDelay(pdMS_TO_TICKS(SUBLAYER_TEST_EVENT_PROPAGATION_MS));

    /* Even after STOP the hooks borrow session state until sublayer deletion. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_security_session_del(session));
    TEST_ASSERT_EQUAL_PTR(untagged, esp_netif_get_io_driver(netif));
#if CONFIG_ETH_SUBLAYER_VLAN_SUPPORT
    TEST_ASSERT_EQUAL_PTR(tagged, esp_netif_get_io_driver(tagged_netif));
#endif
    sublayer_test_delete_sublayer(&base);
    TEST_ASSERT_NULL(esp_eth_security_session_get_sublayer(session));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_sublayer_new(&sub_cfg, &base.sub));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_driver_uninstall(eap_cfg.eth_handle));
    TEST_ESP_OK(esp_eth_security_session_del(session));

    /* A fresh session may reuse the driver. It can also be torn down if the
     * application never finished constructing a sublayer. */
    esp_eth_security_session_t *replacement = NULL;
    TEST_ESP_OK(esp_eth_security_session_new(&eap_cfg, &replacement));
    TEST_ASSERT_NOT_NULL(replacement);
    TEST_ASSERT_TRUE(first_session_id != esp_eth_security_session_get_id(replacement));
    TEST_ESP_OK(esp_eth_security_session_quiesce(replacement));
    TEST_ESP_OK(esp_eth_security_session_del(replacement));

    sublayer_test_teardown(&base);
    sublayer_test_unregister_ctx();
}
#endif /* CONFIG_ETH_802_1X_ENABLE */

#endif /* CONFIG_ETH_MACSEC_ENABLE && CONFIG_ETH_MACSEC_MKA_ENABLE */
