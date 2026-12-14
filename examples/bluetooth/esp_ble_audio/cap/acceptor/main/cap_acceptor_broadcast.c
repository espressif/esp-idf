/*
 * SPDX-FileCopyrightText: 2024 Nordic Semiconductor ASA
 * SPDX-FileContributor: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <errno.h>

#include "sdkconfig.h"
#include "esp_timer.h"

#if CONFIG_BT_BLUEDROID_ENABLED
#include "esp_bt_defs.h"
#else
#include "nimble/ble.h"
#endif

#include "cap_acceptor.h"

#if CONFIG_EXAMPLE_SCAN_SELF
#define TARGET_DEVICE_NAME      "CAP Broadcast Source"
#define TARGET_DEVICE_NAME_LEN  (sizeof(TARGET_DEVICE_NAME) - 1)
#define TARGET_BROADCAST_CODE   "1234"
#endif /* CONFIG_EXAMPLE_SCAN_SELF */

#define PA_SYNC_HANDLE_INIT     UINT16_MAX
#define PAST_SRC_ID_NONE        (-1)
#define PA_SYNC_TIMEOUT_US      (10LL * 1000 * 1000)

enum broadcast_flag {
    FLAG_BROADCAST_SYNC_REQUESTED,
    FLAG_BROADCAST_CODE_REQUIRED,
    FLAG_BROADCAST_SYNCABLE,
    FLAG_BROADCAST_SYNCING,
    FLAG_BROADCAST_SYNCED,
    FLAG_BROADCAST_RESYNC_PENDING,
    /* Set when the last BIS stream stops; cleared in stopped_cb.
     * Bridges the window where EPs are IDLE but big_stopped has not yet cleared
     * BASS bis_sync — pa_lost must not rem_src/delete during that window.
     */
    FLAG_BROADCAST_STOP_PENDING,
    /* Set when PA is lost while a BIG is still active/stopping so the retained
     * sink has lost its PA binding and must be rebuilt once the BIG stops. */
    FLAG_BROADCAST_SINK_STALE,
    FLAG_BASE_RECEIVED,
    FLAG_PA_SYNCING,
    FLAG_PA_SYNC_CANCELLING,
    FLAG_PA_PAST_CANCEL_NEEDED,
    FLAG_PA_SYNCED,
    FLAG_SCANNING,
};
static uint32_t flags;

static esp_timer_handle_t past_timer;
/* Waiting src_id, or PAST_SRC_ID_NONE when idle. Cleared by whichever comes
 * first: the PAST event, a cancel, or the timeout. */
static atomic_int past_wait_src_id = PAST_SRC_ID_NONE;

static inline bool flag_test(uint8_t bit)
{
    return (flags & (1u << bit)) != 0;
}

static inline void flag_set(uint8_t bit)
{
    flags |= (1u << bit);
}

static inline void flag_clear(uint8_t bit)
{
    flags &= ~(1u << bit);
}

static inline bool flag_test_and_set(uint8_t bit)
{
    bool was_set = flag_test(bit);

    flags |= (1u << bit);

    return was_set;
}

static inline bool flag_test_and_clear(uint8_t bit)
{
    bool was_set = flag_test(bit);

    flags &= ~(1u << bit);

    return was_set;
}

/* BASS 3.1.1.4 / 3.1.1.5: no SyncInfo in time, report No PAST (0x04). */
static void past_timeout_cb(void *arg)
{
    int src_id = atomic_exchange(&past_wait_src_id, PAST_SRC_ID_NONE);
    esp_err_t err;

    (void)arg;

    if (src_id == PAST_SRC_ID_NONE) {
        return;
    }

    err = esp_ble_audio_bap_scan_delegator_set_pa_state(
              (uint8_t)src_id, ESP_BLE_AUDIO_BAP_PA_STATE_NO_PAST);
    if (err) {
        ESP_LOGE(TAG, "Failed to report NO_PAST, err %d", err);
    }
}

/* Returns true if we were still waiting, i.e. the timeout has not fired. */
static bool past_wait_stop(void)
{
    (void)esp_timer_stop(past_timer);

    return atomic_exchange(&past_wait_src_id, PAST_SRC_ID_NONE) != PAST_SRC_ID_NONE;
}

static bool past_is_waiting(void)
{
    return atomic_load(&past_wait_src_id) != PAST_SRC_ID_NONE;
}

static void stop_scan(void)
{
    if (flag_test(FLAG_SCANNING)) {
        int err = ext_scan_stop();
        if (err) {
            ESP_LOGE(TAG, "Failed to stop scanning, err %d", err);
        } else {
            flag_clear(FLAG_SCANNING);
        }
    }
}

static struct broadcast_sink {
    esp_ble_audio_cap_stream_t cap_streams[CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT];
    const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state;
    esp_ble_audio_bap_broadcast_sink_t *sink;
    uint8_t received_base[UINT8_MAX];
    uint32_t requested_bis_sync;
    uint32_t broadcast_id;
    uint16_t sync_handle;
    uint8_t active_streams;
} broadcast_sink = {
    .sync_handle = PA_SYNC_HANDLE_INIT,
};

/* BASS 3.1.1.6: a Broadcast_Code belongs to one Source_ID, so keep one per
 * receive state. A new source gets a new Source_ID, so an old code never
 * matches it. */
static struct {
    const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state;
    uint8_t src_id;
    uint8_t code[ESP_BLE_ISO_BROADCAST_CODE_SIZE];
} source_codes[CONFIG_BT_BAP_SCAN_DELEGATOR_RECV_STATE_COUNT];

static void source_code_store(const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state,
                              const uint8_t code[ESP_BLE_ISO_BROADCAST_CODE_SIZE])
{
    /* Entries are never freed, so a match always comes before a free one. */
    for (size_t i = 0; i < ARRAY_SIZE(source_codes); i++) {
        if (source_codes[i].recv_state == recv_state || source_codes[i].recv_state == NULL) {
            source_codes[i].recv_state = recv_state;
            source_codes[i].src_id = recv_state->src_id;
            memcpy(source_codes[i].code, code, sizeof(source_codes[i].code));
            return;
        }
    }
}

static const uint8_t *source_code_find(const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state)
{
    if (recv_state == NULL) {
        return NULL;
    }

    for (size_t i = 0; i < ARRAY_SIZE(source_codes); i++) {
        if (source_codes[i].recv_state == recv_state &&
                source_codes[i].src_id == recv_state->src_id) {
            return source_codes[i].code;
        }
    }

    return NULL;
}

static example_audio_rx_metrics_t rx_metrics[CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT];

#if CONFIG_EXAMPLE_SCAN_SELF
int check_start_scan(void)
{
    int err;

    if (flag_test(FLAG_SCANNING)) {
        ESP_LOGW(TAG, "FLAG_SCANNING");
        return -EALREADY;
    }

    if (flag_test(FLAG_PA_SYNCED)) {
        ESP_LOGW(TAG, "FLAG_PA_SYNCED");
        return -EALREADY;
    }

    if (flag_test(FLAG_BROADCAST_SYNCED)) {
        ESP_LOGW(TAG, "FLAG_BROADCAST_SYNCED");
        return -EALREADY;
    }

    err = ext_scan_start();
    if (err) {
        return err;
    }

    flag_set(FLAG_SCANNING);

    return 0;
}

struct scan_recv_data {
    bool target_matched;
    bool broadcast_id_found;
    uint32_t broadcast_id;
};

static bool data_cb(uint8_t type, const uint8_t *data,
                    uint8_t data_len, void *user_data)
{
    struct scan_recv_data *sr = user_data;
    uint16_t uuid;

    switch (type) {
    case EXAMPLE_AD_TYPE_NAME_SHORTENED:
    case EXAMPLE_AD_TYPE_NAME_COMPLETE:
    case EXAMPLE_AD_TYPE_BROADCAST_NAME:
        sr->target_matched = (data_len == TARGET_DEVICE_NAME_LEN) &&
                             !memcmp(data, TARGET_DEVICE_NAME, TARGET_DEVICE_NAME_LEN);
        if (!sr->target_matched) {
            return false;
        }
        return true;
    case EXAMPLE_AD_TYPE_SERVICE_DATA16:
        if (data_len < ESP_BLE_AUDIO_UUID_SIZE_16 + ESP_BLE_AUDIO_BROADCAST_ID_SIZE) {
            return true;
        }
        uuid = sys_get_le16(data);
        if (uuid != ESP_BLE_AUDIO_UUID_BROADCAST_AUDIO_VAL) {
            return true;
        }
        sr->broadcast_id = sys_get_le24(data + ESP_BLE_AUDIO_UUID_SIZE_16);
        sr->broadcast_id_found = true;
        return true;
    default:
        return true;
    }
}

void broadcast_scan_recv(esp_ble_audio_gap_app_event_t *event)
{
    struct scan_recv_data sr = {0};
    int err;

    /* Periodic advertising interval. 0 if no periodic advertising. */
    if (event->ext_scan_recv.per_adv_itvl == 0) {
        return;
    }

    esp_ble_audio_data_parse(event->ext_scan_recv.data,
                             event->ext_scan_recv.data_len,
                             data_cb, &sr);

    if (!sr.target_matched || !sr.broadcast_id_found) {
        return;
    }

    if (flag_test(FLAG_PA_SYNCING) == false &&
            flag_test(FLAG_PA_SYNC_CANCELLING) == false &&
            !past_is_waiting() &&
            broadcast_sink.recv_state == NULL) {
        /* Since we are scanning ourselves, we consider this as
         * broadcast sync has been requested.
         */
        broadcast_sink.requested_bis_sync = ESP_BLE_AUDIO_BAP_BIS_SYNC_NO_PREF;
        broadcast_sink.broadcast_id = sr.broadcast_id;

        err = pa_sync_create(event->ext_scan_recv.addr.type,
                             event->ext_scan_recv.addr.val,
                             event->ext_scan_recv.sid);
        if (err) {
            return;
        }

        ESP_LOGI(TAG, "Syncing without PAST from scan");

        flag_set(FLAG_PA_SYNCING);
        flag_set(FLAG_BROADCAST_SYNC_REQUESTED);
    }
}
#endif /* CONFIG_EXAMPLE_SCAN_SELF */

static void sink_availability_update(bool receiving);

static void broadcast_sink_reset(void)
{
    bool pa_waiting = flag_test(FLAG_PA_SYNCING) || past_is_waiting();
    bool pa_in_progress = pa_waiting || flag_test(FLAG_PA_SYNC_CANCELLING);
    bool preserve_bis_req = flag_test(FLAG_BROADCAST_RESYNC_PENDING) &&
                            pa_waiting &&
                            !flag_test(FLAG_PA_SYNC_CANCELLING);

    /* Reception is over however we got here (Remove Source, PA loss, ACL drop),
     * so the sink pool is free again even if no receive state said so.
     */
    sink_availability_update(false);

    /* Keep recv_state, scanning flag, and in-flight PA flags when a new PA
     * request or cancellation is already underway while an old BIG finishes
     * stopping; PA events, term_req, timeout, and ACL disconnect own them. */
    if (!pa_in_progress) {
        broadcast_sink.recv_state = NULL;
    }
    broadcast_sink.sink = NULL;
    if (!preserve_bis_req) {
        broadcast_sink.requested_bis_sync = 0;
    }
    broadcast_sink.sync_handle = PA_SYNC_HANDLE_INIT;
    broadcast_sink.active_streams = 0;

    flag_clear(FLAG_BROADCAST_SYNCABLE);
    flag_clear(FLAG_BROADCAST_SYNCING);
    flag_clear(FLAG_BROADCAST_SYNCED);
    flag_clear(FLAG_BROADCAST_SINK_STALE);
    flag_clear(FLAG_PA_SYNCED);
    flag_clear(FLAG_BASE_RECEIVED);
    flag_clear(FLAG_BROADCAST_CODE_REQUIRED);
    if (!preserve_bis_req) {
        flag_clear(FLAG_BROADCAST_SYNC_REQUESTED);
    }
    flag_clear(FLAG_BROADCAST_RESYNC_PENDING);
    flag_clear(FLAG_BROADCAST_STOP_PENDING);
    if (!pa_in_progress) {
        flag_clear(FLAG_SCANNING);
    }

#if CONFIG_EXAMPLE_SCAN_SELF
    check_start_scan();
#endif /* CONFIG_EXAMPLE_SCAN_SELF */
}

struct base_subgroup_pick {
    uint32_t bis_indexes;
    bool found;
};

static bool base_pick_subgroup_cb(const esp_ble_audio_bap_base_subgroup_t *subgroup,
                                  void *user_data)
{
    struct base_subgroup_pick *pick = user_data;

    /* Keep the first subgroup only. BIS of different subgroups carry different
     * codec configurations, so a sink synchronizes within one subgroup.
     */
    if (pick->found == false &&
            esp_ble_audio_bap_base_subgroup_get_bis_indexes(subgroup,
                                                            &pick->bis_indexes) == ESP_OK) {
        pick->found = true;
    }

    /* Always continue: stopping early makes the iterator return -ECANCELED. */
    return true;
}

static void check_sync_broadcast(void)
{
    esp_ble_audio_bap_stream_t *streams[CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT];
#if CONFIG_EXAMPLE_SCAN_SELF
    uint8_t default_code[ESP_BLE_ISO_BROADCAST_CODE_SIZE] = { 0 };
#endif /* CONFIG_EXAMPLE_SCAN_SELF */
    const uint8_t *code = NULL;
    uint32_t sync_bitfield;
    uint8_t stream_count;
    int err;

    if (flag_test(FLAG_BASE_RECEIVED) == false) {
        ESP_LOGI(TAG, "Waiting for BASE");
        return;
    }

    if (flag_test(FLAG_BROADCAST_SYNCABLE) == false) {
        ESP_LOGI(TAG, "Waiting for BIGInfo");
        return;
    }

    if (flag_test(FLAG_BROADCAST_CODE_REQUIRED)) {
        code = source_code_find(broadcast_sink.recv_state);
        if (code == NULL) {
#if CONFIG_EXAMPLE_SCAN_SELF
            /* If self-scanning is enabled and no Assistant supplied a code,
             * fall back to the local broadcast code. */
            memcpy(default_code, TARGET_BROADCAST_CODE,
                   MIN(sizeof(default_code), strlen(TARGET_BROADCAST_CODE)));
            code = default_code;
#else
            ESP_LOGI(TAG, "Waiting for broadcast code");
            return;
#endif /* CONFIG_EXAMPLE_SCAN_SELF */
        }
    }

    if (flag_test(FLAG_BROADCAST_SYNC_REQUESTED) == false) {
        ESP_LOGI(TAG, "Waiting for sync request");
        return;
    }

    if (flag_test(FLAG_PA_SYNCED) == false) {
        ESP_LOGI(TAG, "Waiting for PA sync");
        return;
    }

    if (flag_test(FLAG_BROADCAST_SINK_STALE) || broadcast_sink.sink == NULL) {
        ESP_LOGI(TAG, "Waiting for broadcast sink");
        return;
    }

    if (flag_test(FLAG_BROADCAST_SYNCING)) {
        ESP_LOGI(TAG, "Already syncing");
        return;
    }

    if (flag_test(FLAG_BROADCAST_SYNCED)) {
        ESP_LOGI(TAG, "Already synced");
        return;
    }

    if (broadcast_sink.requested_bis_sync == ESP_BLE_AUDIO_BAP_BIS_SYNC_NO_PREF) {
        struct base_subgroup_pick pick = {0};
        uint32_t base_bis;

        /* Get the BIS indexes offered by the first subgroup of the BASE */
        err = esp_ble_audio_bap_base_foreach_subgroup(
                  (esp_ble_audio_bap_base_t *)broadcast_sink.received_base,
                  base_pick_subgroup_cb, &pick);
        if (err || pick.found == false) {
            ESP_LOGE(TAG, "Failed to get BIS indexes from BASE, err %d", err);
            return;
        }

        base_bis = pick.bis_indexes;
        sync_bitfield = 0;

        /* No Broadcast Assistant told us what to sync to, so take as many BIS as
         * this sink has streams for: a stereo source advertises one BIS per
         * channel and syncing to only the first would drop the other channel.
         */
        for (uint8_t i = ESP_BLE_ISO_BIS_INDEX_MIN; i <= ESP_BLE_ISO_BIS_INDEX_MAX; i++) {
            if (base_bis & ESP_BLE_ISO_BIS_INDEX_BIT(i)) {
                sync_bitfield |= ESP_BLE_ISO_BIS_INDEX_BIT(i);

                if (__builtin_popcount(sync_bitfield) >=
                        CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT) {
                    break;
                }
            }
        }

        if (sync_bitfield == 0) {
            ESP_LOGE(TAG, "No valid BIS index found in BASE");
            return;
        }
    } else {
        sync_bitfield = broadcast_sink.requested_bis_sync;
    }

    stream_count = __builtin_popcount(sync_bitfield);
    if (stream_count > CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT) {
        ESP_LOGE(TAG, "Bitfield 0x%08X needs %u streams, have %u",
                 sync_bitfield, stream_count, CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT);
        return;
    }

    for (uint8_t i = 0; i < stream_count; i++) {
        streams[i] = &broadcast_sink.cap_streams[i].bap_stream;
    }

    /* Needed by internal regression tests: do not change this log. */
    ESP_LOGI(TAG, "Syncing to broadcast %p with bitfield 0x%08X (%u streams)",
             broadcast_sink.sink, sync_bitfield, stream_count);

    /* Sync the BIG */
    err = esp_ble_audio_bap_broadcast_sink_sync(broadcast_sink.sink,
                                                sync_bitfield, streams,
                                                code);
    if (err) {
        ESP_LOGE(TAG, "Failed to sync the broadcast sink, err %d", err);
        return;
    }

    flag_set(FLAG_BROADCAST_SYNCING);
}

static uint8_t broadcast_stream_idx(const esp_ble_audio_bap_stream_t *stream)
{
    for (uint8_t i = 0; i < CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT; i++) {
        if (&broadcast_sink.cap_streams[i].bap_stream == stream) {
            return i;
        }
    }
    return 0xFF;
}

static void broadcast_stream_started_cb(esp_ble_audio_bap_stream_t *stream)
{
    uint8_t idx = broadcast_stream_idx(stream);

    /* Needed by internal regression tests: do not change this log. */
    ESP_LOGI(TAG, "[SNK #%u] Stream started", idx);

    if (idx < ARRAY_SIZE(rx_metrics)) {
        example_audio_rx_metrics_reset(&rx_metrics[idx]);
    }

    broadcast_sink.active_streams++;
    flag_clear(FLAG_BROADCAST_SYNCING);
    flag_set(FLAG_BROADCAST_SYNCED);
}

static void broadcast_stream_stopped_cb(esp_ble_audio_bap_stream_t *stream, uint8_t reason)
{
    ESP_LOGI(TAG, "[SNK #%u] Stream stopped, reason 0x%02x",
             broadcast_stream_idx(stream), reason);

    if (broadcast_sink.active_streams > 0) {
        broadcast_sink.active_streams--;
    }

    /* Multi-BIS: defer teardown / re-sync until every stream of this sink
     * has stopped. Calling _delete or _sync while another BIS is still
     * active hits the lib's "sink not idle" path.
     */
    if (broadcast_sink.active_streams > 0) {
        return;
    }

    flag_clear(FLAG_BROADCAST_SYNCING);
    flag_clear(FLAG_BROADCAST_SYNCED);
    /* Mark BIG teardown in progress until stopped_cb runs (after BIG cleanup
     * and update_recv_state_big_cleared). Both sink deletion and BIS resync
     * are deferred to stopped_cb: calling _sync here races big_disconnect()
     * while sink->big and ISO channels are still active (-EALREADY).
     */
    flag_set(FLAG_BROADCAST_STOP_PENDING);
}

static void stopped_cb(esp_ble_audio_bap_broadcast_sink_t *sink,
                       uint8_t reason)
{
    esp_err_t err;

    ESP_LOGI(TAG, "Broadcast sink stopped, reason 0x%02x", reason);

    flag_clear(FLAG_BROADCAST_STOP_PENDING);

    if (flag_test(FLAG_PA_SYNCED)) {
        if (flag_test(FLAG_BROADCAST_SINK_STALE)) {
            /* PA recovered while the old BIG was still active; rebuild the
             * stale sink now that the old BIG has finished stopping. */
            bool resync = flag_test_and_clear(FLAG_BROADCAST_RESYNC_PENDING);

            if (broadcast_sink.sink != NULL) {
                err = esp_ble_audio_bap_broadcast_sink_delete(broadcast_sink.sink);
                if (err) {
                    ESP_LOGE(TAG, "Failed to delete stale broadcast sink, err %d", err);
                    return;
                }

                broadcast_sink.sink = NULL;
            }

            flag_clear(FLAG_BROADCAST_SINK_STALE);
            flag_clear(FLAG_BASE_RECEIVED);
            flag_clear(FLAG_BROADCAST_SYNCABLE);
            flag_clear(FLAG_BROADCAST_CODE_REQUIRED);
            if (!resync) {
                broadcast_sink.requested_bis_sync = 0;
                flag_clear(FLAG_BROADCAST_SYNC_REQUESTED);
            }

            err = esp_ble_audio_bap_broadcast_sink_create(broadcast_sink.sync_handle,
                                                          broadcast_sink.broadcast_id,
                                                          &broadcast_sink.sink);
            if (err) {
                ESP_LOGE(TAG, "Failed to recreate broadcast sink, err %d", err);
            }
            return;
        }

        /* Healthy sink with PA alive: drive deferred BIS resync now that
         * sink->big and ISO channels have been cleared. */
        if (flag_test_and_clear(FLAG_BROADCAST_RESYNC_PENDING)) {
            check_sync_broadcast();
        }
        return;
    }

    if (broadcast_sink.sink == NULL) {
        return;
    }

    err = esp_ble_audio_bap_broadcast_sink_delete(broadcast_sink.sink);
    if (err) {
        ESP_LOGE(TAG, "Failed to delete broadcast sink, err %d", err);
        return;
    }

    broadcast_sink_reset();
}

static void broadcast_stream_recv_cb(esp_ble_audio_bap_stream_t *stream,
                                     const esp_ble_iso_recv_info_t *info,
                                     const uint8_t *data, uint16_t len)
{
    uint8_t idx = broadcast_stream_idx(stream);
    char obj_name[10];

    if (idx >= ARRAY_SIZE(rx_metrics)) {
        return;
    }

    rx_metrics[idx].last_sdu = data;

    rx_metrics[idx].last_sdu_len = len;
    snprintf(obj_name, sizeof(obj_name), "SNK #%u", idx);
    example_audio_rx_metrics_on_recv(info, &rx_metrics[idx], TAG, obj_name);
}

static void base_recv_cb(esp_ble_audio_bap_broadcast_sink_t *sink,
                         const esp_ble_audio_bap_base_t *base,
                         size_t base_size)
{
    if (base_size > sizeof(broadcast_sink.received_base)) {
        ESP_LOGE(TAG, "Too large BASE (%u > %u)",
                 base_size, sizeof(broadcast_sink.received_base));
        return;
    }

    memcpy(broadcast_sink.received_base, base, base_size);

    if (!flag_test_and_set(FLAG_BASE_RECEIVED)) {
        /* Needed by internal regression tests: do not change this log. */
        ESP_LOGI(TAG, "BASE received");

        check_sync_broadcast();
    }
}

static void syncable_cb(esp_ble_audio_bap_broadcast_sink_t *sink,
                        const esp_ble_iso_biginfo_t *biginfo)
{
    if (biginfo->encryption == false) {
        flag_clear(FLAG_BROADCAST_CODE_REQUIRED);
    } else {
        flag_set(FLAG_BROADCAST_CODE_REQUIRED);
    }

    if (!flag_test_and_set(FLAG_BROADCAST_SYNCABLE)) {
        ESP_LOGI(TAG, "BIGInfo received");

        check_sync_broadcast();
    }
}

/* CAP 7.3.1.8 / 7.3.1.9: "Start of reception can affect an Acceptor's
 * availability for unicast Audio Streams. In this case, the Acceptor will
 * update its Available Audio Contexts characteristic."
 *
 * It does affect us: stream_alloc() hands unicast and broadcast the same sink
 * pool, so while every sink stream carries a BIS there is none left to accept a
 * unicast Config. Saying so keeps the Initiator's view honest instead of
 * letting it discover the shortage through a NO_MEM.
 *
 * Driven off BIS_Sync rather than off a local "broadcasting" flag because that
 * is the field the Assistant clears first when it stops our reception - which
 * puts the restore well ahead of the unicast Config that follows in a
 * broadcast-to-unicast handover.
 */
static void sink_availability_update(bool receiving)
{
    static bool reported_unavailable;
    esp_ble_audio_context_t context;
    esp_err_t err;

    if (receiving == reported_unavailable) {
        return;
    }

    context = receiving ? ESP_BLE_AUDIO_CONTEXT_TYPE_NONE : SINK_CONTEXT;

    err = esp_ble_audio_pacs_set_available_contexts(ESP_BLE_AUDIO_DIR_SINK, context);
    if (err) {
        ESP_LOGE(TAG, "Failed to update sink available contexts, err %d", err);
        return;
    }

    reported_unavailable = receiving;

    ESP_LOGI(TAG, "Sink available contexts now 0x%04x (%s broadcast)",
             context, receiving ? "receiving" : "not receiving");
}

static void recv_state_updated_cb(esp_ble_conn_t *conn,
                                  const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state)
{
    bool receiving = false;

    ESP_LOGI(TAG, "Receive state updated, pa_sync 0x%02x encrypt 0x%02x",
             recv_state->pa_sync_state, recv_state->encrypt_state);

    for (uint8_t i = 0; i < recv_state->num_subgroups; i++) {
        ESP_LOGI(TAG, "subgroup %d bis_sync 0x%08x", i, recv_state->subgroups[i].bis_sync);

        /* BIS_SYNC_FAILED is non-zero but carries no BIS (BASS 3.1.1.5). */
        if (recv_state->subgroups[i].bis_sync != 0 &&
                recv_state->subgroups[i].bis_sync != ESP_BLE_AUDIO_BAP_BIS_SYNC_FAILED) {
            receiving = true;
        }
    }

    sink_availability_update(receiving);

    if (recv_state->pa_sync_state == ESP_BLE_AUDIO_BAP_PA_STATE_SYNCED) {
        broadcast_sink.recv_state = recv_state;
    }
}

static uint8_t addr_type_bass_to_host(uint8_t type)
{
#if CONFIG_BT_BLUEDROID_ENABLED
    return (type == BT_ADDR_LE_PUBLIC ||
            type == BT_ADDR_LE_PUBLIC_ID) ? BLE_ADDR_TYPE_PUBLIC : BLE_ADDR_TYPE_RANDOM;
#else
    return (type == BT_ADDR_LE_PUBLIC ||
            type == BT_ADDR_LE_PUBLIC_ID) ? BLE_ADDR_PUBLIC : BLE_ADDR_RANDOM;
#endif
}

static int pa_sync_req_cb(esp_ble_conn_t *conn,
                          const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state,
                          bool past_available, uint16_t pa_interval)
{
    int err;

    ESP_LOGI(TAG, "Received request to sync to PA (PAST %savailable): %u",
             past_available ? "" : "not ", recv_state->pa_sync_state);

    if (flag_test(FLAG_PA_SYNC_CANCELLING)) {
        ESP_LOGW(TAG, "PA sync cancellation in progress, rejecting");
        return -EBUSY;
    }

    if (recv_state->pa_sync_state == ESP_BLE_AUDIO_BAP_PA_STATE_SYNCED ||
            recv_state->pa_sync_state == ESP_BLE_AUDIO_BAP_PA_STATE_INFO_REQ ||
            broadcast_sink.sync_handle != PA_SYNC_HANDLE_INIT ||
            flag_test(FLAG_PA_SYNCING) ||
            past_is_waiting()) {
        /* Already syncing */
        ESP_LOGW(TAG, "Rejecting PA sync request");
        return -EALREADY;
    }

    if (flag_test_and_clear(FLAG_PA_PAST_CANCEL_NEEDED)) {
        err = pa_past_cancel(conn->handle);
        if (err) {
            ESP_LOGW(TAG, "Failed to clear prior PAST receive, err %d", err);
        }
    }

    if (past_available) {
        err = pa_sync_with_past(conn->handle,
                                addr_type_bass_to_host(recv_state->addr.type),
                                recv_state->addr.a.val);
        if (err) {
            return -EIO;
        }

        /* Arm PAST wait before notifying the Assistant via INFO_REQ so any
         * early-arriving PA_SYNC_PAST event is matched. */
        broadcast_sink.recv_state = recv_state;
        broadcast_sink.broadcast_id = recv_state->broadcast_id;
        flag_set(FLAG_PA_PAST_CANCEL_NEEDED);
        atomic_store(&past_wait_src_id, recv_state->src_id);

        /* Tell the Assistant we are waiting for PAST so it sends
         * HCI_LE_Periodic_Advertising_Sync_Transfer. */
        err = esp_ble_audio_bap_scan_delegator_set_pa_state(recv_state->src_id,
                                                            ESP_BLE_AUDIO_BAP_PA_STATE_INFO_REQ);
        if (err) {
            ESP_LOGE(TAG, "Failed to set PA state to INFO_REQ, err %d", err);

            /* Disarm the PAST receive we just enabled — Assistant was never
             * notified, so any late-arriving PAST would land on stale state. */
            atomic_store(&past_wait_src_id, PAST_SRC_ID_NONE);
            flag_clear(FLAG_PA_PAST_CANCEL_NEEDED);
            broadcast_sink.recv_state = NULL;

            (void)pa_past_cancel(conn->handle);
            return -EIO;
        }

        if (esp_timer_start_once(past_timer, PA_SYNC_TIMEOUT_US) != ESP_OK) {
            ESP_LOGW(TAG, "Failed to start PAST timeout timer");
        }

        ESP_LOGI(TAG, "Waiting for PAST...");
        return 0;
    } else {
        bool started_scan = false;
        uint8_t addr[6];

        memcpy(addr, recv_state->addr.a.val, sizeof(addr));

        if (!flag_test(FLAG_SCANNING)) {
            err = ext_scan_start();
            if (err) {
                ESP_LOGE(TAG, "Failed to start scanning, err %d", err);
                return -EIO;
            }

            flag_set(FLAG_SCANNING);
            started_scan = true;
        }

        err = pa_sync_create(addr_type_bass_to_host(recv_state->addr.type),
                             addr, recv_state->adv_sid);
        if (err) {
#if !CONFIG_EXAMPLE_SCAN_SELF
            if (started_scan) {
                stop_scan();
            }
#else
            (void)started_scan;
#endif
            return err;
        }

        broadcast_sink.recv_state = recv_state;
        broadcast_sink.broadcast_id = recv_state->broadcast_id;
        flag_set(FLAG_PA_SYNCING);

        ESP_LOGI(TAG, "Syncing without PAST");
        return 0;
    }
}

static int pa_sync_term_req_cb(esp_ble_conn_t *conn,
                               const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state)
{
    int err;

    ESP_LOGI(TAG, "Received request to terminate PA sync");

    if (flag_test(FLAG_PA_SYNC_CANCELLING)) {
        ESP_LOGI(TAG, "PA sync cancellation already in progress");
        return 0;
    }

    broadcast_sink.recv_state = recv_state;

    if (broadcast_sink.sync_handle == PA_SYNC_HANDLE_INIT) {
        if (past_wait_stop()) {
            flag_clear(FLAG_PA_PAST_CANCEL_NEEDED);

            /* Disarm PAST receive; even if the host reports an error (e.g.,
             * BLE_HS_EALREADY because PAST just arrived and is queued), clear
             * local waiting state so a late PA_SYNC_PAST is terminated/ignored. */
            err = pa_past_cancel(conn->handle);
            if (err) {
                ESP_LOGW(TAG, "Failed to cancel PAST receive, err %d", err);
            }

            if (recv_state != NULL &&
                    recv_state->pa_sync_state != ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED) {
                esp_ble_audio_bap_scan_delegator_set_pa_state(
                    recv_state->src_id, ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED);
            }

            broadcast_sink.recv_state = NULL;
            return 0;
        }

        if (flag_test(FLAG_PA_SYNCING)) {
            err = pa_sync_cancel();
            if (err) {
                ESP_LOGE(TAG, "Failed to cancel pending PA sync, err %d", err);
                return -EIO;
            }
            flag_set(FLAG_PA_SYNC_CANCELLING);
            ESP_LOGI(TAG, "Cancelling pending PA sync");
            return 0;
        }

        if (flag_test_and_clear(FLAG_PA_PAST_CANCEL_NEEDED)) {
            err = pa_past_cancel(conn->handle);
            if (err) {
                ESP_LOGW(TAG, "Failed to cancel PAST receive, err %d", err);
            }
        }

        /* Nothing to terminate if PAST/PA-sync never started or already timed
         * out (e.g. NO_PAST write failed while state stayed INFO_REQ). Still
         * clear non-NOT_SYNCED BASS state so the Assistant can recover. */
        if (recv_state != NULL &&
                recv_state->pa_sync_state != ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED) {
            esp_ble_audio_bap_scan_delegator_set_pa_state(
                recv_state->src_id, ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED);
        }
        broadcast_sink.recv_state = NULL;
        ESP_LOGI(TAG, "PA sync never established, skip terminate");
        return 0;
    }

    err = pa_sync_terminate(broadcast_sink.sync_handle);
    if (err) {
        ESP_LOGE(TAG, "Failed to terminate PA sync, err %d", err);
        return -EIO;
    }

    /* Let BLE_GAP_EVENT_PERIODIC_SYNC_LOST drive cleanup via broadcast_pa_lost
     * (it gates on the original sync_handle). Resetting sync_handle here would
     * make that gate miss and leak broadcast_sink.sink.
     */
    return 0;
}

static void broadcast_code_cb(esp_ble_conn_t *conn,
                              const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state,
                              const uint8_t broadcast_code[ESP_BLE_ISO_BROADCAST_CODE_SIZE])
{
    ESP_LOGI(TAG, "Broadcast code received (src_id %u)", recv_state->src_id);

    source_code_store(recv_state, broadcast_code);

    /* If BIGInfo arrived before the code, nothing else will retry the sync. */
    check_sync_broadcast();
}

static uint32_t get_req_bis_sync(const uint32_t bis_sync_req[CONFIG_BT_BAP_BASS_MAX_SUBGROUPS])
{
    uint32_t bis_sync = 0;

    for (size_t i = 0; i < CONFIG_BT_BAP_BASS_MAX_SUBGROUPS; i++) {
        bis_sync |= bis_sync_req[i];
    }

    return bis_sync;
}

static int bis_sync_req_cb(esp_ble_conn_t *conn,
                           const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state,
                           const uint32_t bis_sync_req[CONFIG_BT_BAP_BASS_MAX_SUBGROUPS])
{
    const uint32_t new_bis_sync_req = get_req_bis_sync(bis_sync_req);
    esp_err_t err;

    ESP_LOGI(TAG, "BIS sync request received (src_id %u): 0x%08lx",
             recv_state->src_id, bis_sync_req[0]);

    if (new_bis_sync_req != ESP_BLE_AUDIO_BAP_BIS_SYNC_NO_PREF &&
            __builtin_popcount(new_bis_sync_req) > CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT) {
        ESP_LOGW(TAG, "Rejecting BIS sync 0x%08lx: needs %u streams, max %u",
                 new_bis_sync_req, __builtin_popcount(new_bis_sync_req),
                 CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT);
        return -ENOMEM;
    }

    if (broadcast_sink.requested_bis_sync == new_bis_sync_req &&
            (new_bis_sync_req == 0 ||
             flag_test(FLAG_BROADCAST_SYNCING) ||
             flag_test(FLAG_BROADCAST_SYNCED))) {
        ESP_LOGI(TAG, "BIS sync request unchanged (0x%08lx), no-op", new_bis_sync_req);
        return 0;
    }

    /* Update requested state BEFORE calling _stop. The lib can fire
     * stream_stopped_cb/stopped_cb synchronously from within _stop, and
     * stopped_cb drives the deferred re-sync once BIG teardown completes.
     */
    ESP_LOGI(TAG, "BIS sync request 0x%08lx -> 0x%08lx",
             broadcast_sink.requested_bis_sync, new_bis_sync_req);

    broadcast_sink.requested_bis_sync = new_bis_sync_req;

    if (broadcast_sink.requested_bis_sync != 0) {
        flag_set(FLAG_BROADCAST_SYNC_REQUESTED);
    } else {
        flag_clear(FLAG_BROADCAST_SYNC_REQUESTED);
    }

    if (flag_test(FLAG_BROADCAST_SYNCED)) {
        /* BIS sync request changed while streaming. Stop the BIG sync but
         * keep the sink object: BIGINFO_RECEIVED / qos / BASE are still
         * valid for the next sync on the same PA + broadcast_id.
         *
         * Leave FLAG_BROADCAST_SYNCED set; stream_stopped_cb clears it.
         * If the new bitmap is non-zero, mark FLAG_BROADCAST_RESYNC_PENDING so that
         * stopped_cb drives a re-sync once BIG teardown completes.
         * Otherwise (bitmap = 0, assistant unsubscribed) there is nothing
         * to re-sync to.
         */
        if (broadcast_sink.requested_bis_sync != 0) {
            flag_set(FLAG_BROADCAST_RESYNC_PENDING);
        } else {
            flag_clear(FLAG_BROADCAST_RESYNC_PENDING);
        }

        err = esp_ble_audio_bap_broadcast_sink_stop(broadcast_sink.sink);
        if (err) {
            ESP_LOGE(TAG, "Failed to stop Broadcast Sink, err %d", err);
            flag_clear(FLAG_BROADCAST_RESYNC_PENDING);
            return -EIO;
        }
    } else if (flag_test(FLAG_BROADCAST_STOP_PENDING)) {
        /* Old BIG teardown is already underway; let stopped_cb drive resync
         * once sink->big is cleared (and stale sink rebuilt if needed). */
        if (broadcast_sink.requested_bis_sync != 0) {
            flag_set(FLAG_BROADCAST_RESYNC_PENDING);
        } else {
            flag_clear(FLAG_BROADCAST_RESYNC_PENDING);
        }
    } else if (flag_test(FLAG_BROADCAST_SYNC_REQUESTED)) {
        check_sync_broadcast();
    }

    return 0;
}

/* BASS address types collapse identity variants to public or random. */
static uint8_t addr_type_host_to_bass(uint8_t type)
{
#if CONFIG_BT_BLUEDROID_ENABLED
    return (type == BLE_ADDR_TYPE_PUBLIC ||
            type == BLE_ADDR_TYPE_RPA_PUBLIC) ? BT_ADDR_LE_PUBLIC : BT_ADDR_LE_RANDOM;
#else
    return (type == BLE_ADDR_PUBLIC ||
            type == BLE_ADDR_PUBLIC_ID) ? BT_ADDR_LE_PUBLIC : BT_ADDR_LE_RANDOM;
#endif
}

void broadcast_pa_synced(esp_ble_audio_gap_app_event_t *event)
{
    uint8_t addr_type = addr_type_host_to_bass(event->pa_sync.addr.type);
    uint8_t addr[6];
    int err;

    if (event->type == ESP_BLE_AUDIO_GAP_EVENT_PA_SYNC_PAST) {
        flag_clear(FLAG_PA_PAST_CANCEL_NEEDED);

        if (!past_wait_stop()) {
            ESP_LOGW(TAG, "Unexpected late PAST sync %u, terminating",
                     event->pa_sync.sync_handle);

            err = pa_sync_terminate(event->pa_sync.sync_handle);
            if (err) {
                ESP_LOGE(TAG, "Failed to terminate late PAST sync, err %d", err);
            }
            return;
        }
    } else if (flag_test_and_clear(FLAG_PA_SYNC_CANCELLING)) {
        /* Assistant cancel raced with sync establishment: terminate
         * immediately without creating a Broadcast Sink; broadcast_pa_lost()
         * completes cleanup. */
        flag_clear(FLAG_PA_SYNCING);
        broadcast_sink.sync_handle = event->pa_sync.sync_handle;

        ESP_LOGI(TAG, "PA sync %u established while cancelling, terminating",
                 broadcast_sink.sync_handle);

        stop_scan();

        err = pa_sync_terminate(broadcast_sink.sync_handle);
        if (err) {
            ESP_LOGE(TAG, "Failed to terminate raced PA sync, err %d", err);
        }
        return;
    }

    memcpy(addr, event->pa_sync.addr.val, sizeof(addr));

    if (broadcast_sink.sync_handle == PA_SYNC_HANDLE_INIT ||
            (broadcast_sink.recv_state &&
             broadcast_sink.recv_state->addr.type == addr_type &&
             memcmp(broadcast_sink.recv_state->addr.a.val, addr, sizeof(addr)) == 0 &&
             broadcast_sink.recv_state->adv_sid == event->pa_sync.sid)) {
        /* Needed by internal regression tests: do not change this log. */
        ESP_LOGI(TAG, "PA sync %u synced for broadcast sink", event->pa_sync.sync_handle);

        if (broadcast_sink.sync_handle == PA_SYNC_HANDLE_INIT) {
            broadcast_sink.sync_handle = event->pa_sync.sync_handle;
        }

        flag_set(FLAG_PA_SYNCED);
        flag_clear(FLAG_PA_SYNCING);

        if (event->type == ESP_BLE_AUDIO_GAP_EVENT_PA_SYNC) {
            stop_scan();
        }

        if (broadcast_sink.sink == NULL) {
            ESP_LOGI(TAG, "Creating broadcast sink for broadcast ID 0x%06X",
                     broadcast_sink.broadcast_id);

            err = esp_ble_audio_bap_broadcast_sink_create(broadcast_sink.sync_handle,
                                                          broadcast_sink.broadcast_id,
                                                          &broadcast_sink.sink);
            if (err) {
                ESP_LOGE(TAG, "Failed to create broadcast sink, err %d", err);
                return;
            }
        } else if (flag_test(FLAG_BROADCAST_SINK_STALE)) {
            /* Old BIG is still running on a stale sink; publish PA SYNCED now
             * and wait for stopped_cb() to rebuild the sink once BIG stops. */
            if (broadcast_sink.recv_state != NULL &&
                    broadcast_sink.recv_state->pa_sync_state !=
                    ESP_BLE_AUDIO_BAP_PA_STATE_SYNCED) {
                err = esp_ble_audio_bap_scan_delegator_set_pa_state(
                          broadcast_sink.recv_state->src_id,
                          ESP_BLE_AUDIO_BAP_PA_STATE_SYNCED);
                if (err) {
                    ESP_LOGE(TAG, "Failed to set PA state to SYNCED, err %d", err);
                }
            }
            return;
        }

        check_sync_broadcast();
    }
}

void broadcast_pa_sync_failed(esp_ble_audio_gap_app_event_t *event)
{
    esp_err_t err;

    if (event->type == ESP_BLE_AUDIO_GAP_EVENT_PA_SYNC_PAST) {
        flag_clear(FLAG_PA_PAST_CANCEL_NEEDED);

        if (!past_wait_stop()) {
            ESP_LOGW(TAG, "Ignoring late PAST sync failure, status %d",
                     event->pa_sync.status);
            return;
        }
    } else {
#if !CONFIG_EXAMPLE_SCAN_SELF
        stop_scan();
#endif /* !CONFIG_EXAMPLE_SCAN_SELF */

        flag_clear(FLAG_PA_SYNCING);

        if (flag_test_and_clear(FLAG_PA_SYNC_CANCELLING)) {
            ESP_LOGI(TAG, "Pending PA sync cancelled (status %d)",
                     event->pa_sync.status);
            if (broadcast_sink.recv_state != NULL) {
                if (broadcast_sink.recv_state->pa_sync_state !=
                        ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED) {
                    err = esp_ble_audio_bap_scan_delegator_set_pa_state(
                              broadcast_sink.recv_state->src_id,
                              ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED);
                    if (err) {
                        ESP_LOGE(TAG, "Failed to set PA state on sync cancel, err %d", err);
                    }
                }

                broadcast_sink.recv_state = NULL;
            }
            return;
        }
    }

    if (broadcast_sink.recv_state == NULL) {
        ESP_LOGI(TAG, "PA sync failed with no recv_state to report to");
        return;
    }

    /* SyncInfo was received but the sync failed: Failed (0x03), not No PAST
     * (BASS 3.1.1.4 / 3.1.1.5). */
    err = esp_ble_audio_bap_scan_delegator_set_pa_state(broadcast_sink.recv_state->src_id,
                                                        ESP_BLE_AUDIO_BAP_PA_STATE_FAILED);
    if (err) {
        ESP_LOGE(TAG, "Failed to set PA state on sync failure, err %d", err);
    }

    broadcast_sink.recv_state = NULL;
}

void broadcast_pa_lost(uint16_t sync_handle)
{
    esp_err_t err;

    if (sync_handle != broadcast_sink.sync_handle) {
        return;
    }

    /* Per BASS § 3.2.1.6 / § 3.2.1.9: PA_Sync_State and BIS_Sync_State are
     * independent. PA loss only requires updating PA_Sync_State; the BIG
     * keeps running as long as the broadcaster still transmits it.
     *
     * Skip set_pa_state when an Assistant-driven Modify Source already moved
     * the state to NOT_SYNCED (BASS updates recv_state in place before
     * PERIODIC_SYNC_LOST fires) — calling it again hits the lib's
     * "no state by SID" error path.
     */
    if (broadcast_sink.recv_state &&
            broadcast_sink.recv_state->pa_sync_state != ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED) {
        err = esp_ble_audio_bap_scan_delegator_set_pa_state(broadcast_sink.recv_state->src_id,
                                                            ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED);
        if (err) {
            ESP_LOGE(TAG, "Failed to set PA state to ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED, err %d", err);
        }
    }

    broadcast_sink.sync_handle = PA_SYNC_HANDLE_INIT;
    flag_clear(FLAG_PA_SYNCED);
    flag_clear(FLAG_PA_SYNCING);

    /* BIS still active or BIG teardown pending → leave the sink marked stale;
     * stopped_cb will tear it down (or rebuild it if PA recovers first).
     * Otherwise the sink is bound to a dead PA handle and its cached
     * BASE / BIGInfo are stale: delete the sink and clear the PA-derived
     * flags so the next PA sync creates a fresh sink and lets the lib
     * redeliver BASE / BIGInfo.
     */
    if (flag_test(FLAG_BROADCAST_SYNCING) || flag_test(FLAG_BROADCAST_SYNCED) ||
            flag_test(FLAG_BROADCAST_STOP_PENDING)) {
        if (broadcast_sink.sink != NULL) {
            flag_set(FLAG_BROADCAST_SINK_STALE);
        }
        return;
    }

    if (broadcast_sink.sink) {
        err = esp_ble_audio_bap_broadcast_sink_delete(broadcast_sink.sink);
        if (err) {
            ESP_LOGW(TAG, "Deferred sink delete pending after PA loss, err %d", err);
            return;
        }

        broadcast_sink.sink = NULL;
    }

    flag_clear(FLAG_BROADCAST_SINK_STALE);
    flag_clear(FLAG_BASE_RECEIVED);
    flag_clear(FLAG_BROADCAST_SYNCABLE);
    flag_clear(FLAG_BROADCAST_CODE_REQUIRED);

#if CONFIG_EXAMPLE_SCAN_SELF
    /* Clear cached recv_state so broadcast_scan_recv's gate can drive
     * a fresh PA sync. */
    broadcast_sink.recv_state = NULL;

    check_start_scan();
#endif /* CONFIG_EXAMPLE_SCAN_SELF */
}

void broadcast_acl_disconnected(void)
{
    const esp_ble_audio_bap_scan_delegator_recv_state_t *recv_state = broadcast_sink.recv_state;
    esp_err_t err;

    /* ACL is already gone so do not call pa_past_cancel(). */
    (void)past_wait_stop();

    flag_clear(FLAG_PA_PAST_CANCEL_NEEDED);

    if (recv_state == NULL || flag_test(FLAG_PA_SYNCING)) {
        return;
    }

    /* Release the receive state of a PAST request that is still waiting or has
     * timed out, so that a new Assistant or our own scan can sync again. */
    if (recv_state->pa_sync_state == ESP_BLE_AUDIO_BAP_PA_STATE_INFO_REQ) {
        err = esp_ble_audio_bap_scan_delegator_set_pa_state(
                  recv_state->src_id, ESP_BLE_AUDIO_BAP_PA_STATE_NOT_SYNCED);
        if (err) {
            ESP_LOGE(TAG, "Failed to clear PA state on ACL disconnect, err %d", err);
        }
    } else if (recv_state->pa_sync_state != ESP_BLE_AUDIO_BAP_PA_STATE_NO_PAST) {
        return;
    }

    broadcast_sink.recv_state = NULL;
}

int cap_acceptor_broadcast_init(void)
{
    static bool cbs_registered;
    int err;

    if (cbs_registered == false) {
        static esp_ble_audio_bap_scan_delegator_cb_t scan_delegator_cbs = {
            .recv_state_updated = recv_state_updated_cb,
            .pa_sync_req        = pa_sync_req_cb,
            .pa_sync_term_req   = pa_sync_term_req_cb,
            .broadcast_code     = broadcast_code_cb,
            .bis_sync_req       = bis_sync_req_cb,
        };
        static esp_ble_audio_bap_broadcast_sink_cb_t broadcast_sink_cbs = {
            .base_recv = base_recv_cb,
            .syncable  = syncable_cb,
            .stopped   = stopped_cb,
        };
        static esp_ble_audio_bap_stream_ops_t broadcast_stream_ops = {
            .started = broadcast_stream_started_cb,
            .stopped = broadcast_stream_stopped_cb,
            .recv    = broadcast_stream_recv_cb,
        };

        err = esp_ble_audio_bap_scan_delegator_register(&scan_delegator_cbs);
        if (err) {
            ESP_LOGE(TAG, "Failed to register scan delegator callbacks, err %d", err);
            return err;
        }

        err = esp_ble_audio_bap_broadcast_sink_register_cb(&broadcast_sink_cbs);
        if (err) {
            ESP_LOGE(TAG, "Failed to register broadcast sink callbacks, err %d", err);
            return err;
        }

        for (uint8_t i = 0; i < CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT; i++) {
            err = esp_ble_audio_cap_stream_ops_register(&broadcast_sink.cap_streams[i],
                                                        &broadcast_stream_ops);
            if (err) {
                ESP_LOGE(TAG, "Failed to register broadcast stream ops [%u], err %d", i, err);
                return err;
            }
        }

        const esp_timer_create_args_t timer_args = {
            .callback = past_timeout_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "cap_past_wait",
        };

        err = esp_timer_create(&timer_args, &past_timer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create PAST timer, err %d", err);
            return err;
        }

        cbs_registered = true;
    }

    /* Needed by internal regression tests: do not change this log. */
    ESP_LOGI(TAG, "CAP acceptor broadcast initialized");

    return 0;
}
