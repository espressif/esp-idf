/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <sys/param.h>
#include "usb_twai_adapter.h"
#include "esp_check.h"
#include "esp_log.h"
#include "tinyusb.h"

/* Convert gs_usb header fields only; payload stays in the shared gs_frame.data buffer. */
static void frame_gs_to_twai(twai_frame_t *twai_out, const struct gs_host_frame *gs_in)
{
    bool is_ext = !!(gs_in->can_id & CAN_EFF_FLAG);
    uint8_t dlc = gs_in->can_dlc & 0x0f;
    bool is_fd = !!(gs_in->flags & GS_CAN_FLAG_FD);

    twai_out->header.id = gs_in->can_id & (is_ext ? TWAI_EXT_ID_MASK : TWAI_STD_ID_MASK);
    twai_out->header.dlc = dlc;
    twai_out->header.ide = is_ext;
    twai_out->header.rtr = !!(gs_in->can_id & CAN_RTR_FLAG);
    twai_out->header.fdf = is_fd;
    twai_out->header.brs = is_fd && !!(gs_in->flags & GS_CAN_FLAG_BRS);
    twai_out->header.esi = !!(gs_in->flags & GS_CAN_FLAG_ESI);
    twai_out->header.trigger_time = 0; // no scheduled trigger
    twai_out->buffer_len = twaifd_dlc2len(dlc);
    if (!is_fd && twai_out->buffer_len > 8) {
        twai_out->buffer_len = 8;
    }
}

#if SOC_HAS(TWAI_FD)
#define GS_HOST_FRAME_MAX_IN_SIZE GS_HOST_FRAME_FD_TS_SIZE
#else
#define GS_HOST_FRAME_MAX_IN_SIZE GS_HOST_FRAME_CLASSIC_TS_SIZE
#endif
_Static_assert(CFG_TUD_VENDOR_TX_BUFSIZE >= GS_HOST_FRAME_MAX_IN_SIZE,
               "TinyUSB vendor TX FIFO must hold one complete gs_usb frame");

void tud_vendor_tx_cb(uint8_t itf, uint32_t sent_bytes)
{
    (void)itf;
    (void)sent_bytes;
    if (g_ctx.usb_in_done_sem) {
        xSemaphoreGive(g_ctx.usb_in_done_sem);
    }
}

/* Linux gs_usb parses one frame per bulk IN completion. With the writer mutex
 * held, wait until the previous frame is out of the software FIFO so its
 * tail cannot share a packet with the next frame. Queue the whole frame at
 * once so a full-size first packet cannot be followed by a premature ZLP. */
static void usb_write_frame(const struct gs_host_frame *frame)
{
    while (tud_vendor_n_write_available(ITF_NUM_VENDOR) < CFG_TUD_VENDOR_TX_BUFSIZE) {
        if (atomic_load_explicit(&g_ctx.stopping, memory_order_acquire) ||
                !tud_vendor_n_mounted(ITF_NUM_VENDOR)) {
            return;
        }
        tud_vendor_n_write_flush(ITF_NUM_VENDOR);
        // TinyUSB invokes the callback before its automatic flush. Try our
        // own flush before sleeping to avoid waiting on an already-free endpoint.
        if (tud_vendor_n_write_available(ITF_NUM_VENDOR) < CFG_TUD_VENDOR_TX_BUFSIZE) {
            xSemaphoreTake(g_ctx.usb_in_done_sem, portMAX_DELAY);
        }
    }
    if (atomic_load_explicit(&g_ctx.stopping, memory_order_acquire) ||
            !tud_vendor_n_mounted(ITF_NUM_VENDOR)) {
        return;
    }
    tud_vendor_n_write(ITF_NUM_VENDOR, frame, gs_host_frame_in_size(frame, g_ctx.hw_timestamp));
    tud_vendor_n_write_flush(ITF_NUM_VENDOR);
}

/* Same as frame_gs_to_twai: header only, payload already in place. */
static void frame_twai_to_gs(struct gs_host_frame *gs_out, const twai_frame_t *twai_in, uint32_t echo_id)
{
    const twai_frame_header_t *twai_header = &twai_in->header;

    gs_out->echo_id = echo_id;
    gs_out->can_id = twai_header->id & (twai_header->ide ? TWAI_EXT_ID_MASK : TWAI_STD_ID_MASK);
    if (twai_header->ide) {
        gs_out->can_id |= CAN_EFF_FLAG;
    }
    if (twai_header->rtr) {
        gs_out->can_id |= CAN_RTR_FLAG;
    }
    gs_out->can_id = (twai_header->id & CAN_ERR_FLAG) ? twai_header->id : gs_out->can_id;
    gs_out->can_dlc = twai_header->dlc;
    gs_out->channel = 0;
    gs_out->flags = (twai_header->fdf ? GS_CAN_FLAG_FD : 0) |
                    (twai_header->brs ? GS_CAN_FLAG_BRS : 0) |
                    (twai_header->esi ? GS_CAN_FLAG_ESI : 0);
    gs_out->reserved = 0;
    if (g_ctx.hw_timestamp) {
        /* RX: the node fills header.timestamp when timestamp_resolution_hz is enabled. */
        gs_host_frame_set_timestamp(gs_out, (uint32_t)twai_header->timestamp);
    }
}

static void timing_config_gs_to_twai(twai_timing_advanced_config_t *twai_bt, const struct gs_device_bittiming *gs_bt, bool is_fd)
{
    // gs_usb describes SEG1 as prop_seg + phase_seg1, but don't know them's hardware limits; split it for the TWAI HAL limits.
    twai_timing_limits_t timing_limits = {};
    twai_node_onchip_get_timing_limits(is_fd, &timing_limits);

    uint32_t whole_seg1 = gs_bt->phase_seg1 + gs_bt->prop_seg;
    twai_bt->tseg_1 = (whole_seg1 * 3) / 4;  // tseg_1 is usually larger than prop_seg.
    twai_bt->tseg_1 = MAX(timing_limits.tseg1_min, MIN(twai_bt->tseg_1, timing_limits.tseg1_max));
    twai_bt->prop_seg = whole_seg1 - twai_bt->tseg_1;
    twai_bt->tseg_2 = gs_bt->phase_seg2;
    twai_bt->sjw = gs_bt->sjw;
    twai_bt->brp = gs_bt->brp;
}

// The gs_usb driver receives state (active, warning ...) as special RX frame.
static void IRAM_ATTR make_state_change_frame(adapter_frame_t *frame, twai_error_state_t new_state)
{
    twai_frame_header_t *twai_header = &frame->twai_frame.header;
    uint8_t *data = frame->gs_frame.data;

    memset(twai_header, 0, sizeof(twai_frame_header_t));
    memset(data, 0, CAN_ERR_DLC);

    twai_header->id = CAN_ERR_FLAG;
    twai_header->dlc = CAN_ERR_DLC;

    switch (new_state) {
    case TWAI_ERROR_ACTIVE:
        twai_header->id |= CAN_ERR_CRTL;
        data[1] = CAN_ERR_CRTL_ACTIVE;
        break;
    case TWAI_ERROR_WARNING:
        twai_header->id |= CAN_ERR_CRTL;
        data[1] = CAN_ERR_CRTL_TX_WARNING | CAN_ERR_CRTL_RX_WARNING;
        break;
    case TWAI_ERROR_PASSIVE:
        twai_header->id |= CAN_ERR_CRTL;
        data[1] = CAN_ERR_CRTL_TX_PASSIVE | CAN_ERR_CRTL_RX_PASSIVE;
        break;
    case TWAI_ERROR_BUS_OFF:
        twai_header->id |= CAN_ERR_BUSOFF;
        break;
    default:
        break;
    }
}

static bool IRAM_ATTR twai_tx_done_callback(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata, void *user_ctx)
{
    (void)handle;
    (void)user_ctx;

    BaseType_t task_woken = pdFALSE;
    adapter_frame_t *frame = __containerof(edata->done_tx_frame, adapter_frame_t, twai_frame);
    if (g_ctx.hw_timestamp) {
        /* Completion sample is on the event; header.timestamp is trigger_time on a TX frame. */
        gs_host_frame_set_timestamp(&frame->gs_frame, (uint32_t)edata->timestamp);
    }
    // Publish the result only after the echo timestamp is ready.
    atomic_store_explicit(&frame->bus_tx_result, edata->is_tx_success ? BUS_TX_SENT : BUS_TX_FAILED,
                          memory_order_release);
    xSemaphoreGiveFromISR(g_ctx.tx_done_sem, &task_woken);
    return (task_woken == pdTRUE);
}

static bool IRAM_ATTR twai_rx_done_callback(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    (void)edata;
    (void)user_ctx;

    BaseType_t task_woken = pdFALSE;
    adapter_frame_pool_t *rx_pool = &g_ctx.rx_pool;

    // Keep one slot free for state-change error frames.
    if (frame_pool_full_with_reserved(rx_pool, 1)) {
        ESP_EARLY_LOGW(USB_TWAI_TAG, "No mem, drop esp rx frame");
        return false;
    }

    twai_frame_t *rx_frame = &frame_pool_slot(rx_pool, rx_pool->in_idx)->twai_frame;
    if (twai_node_receive_from_isr(handle, rx_frame) == ESP_OK) {
        rx_pool->in_idx++;
        xSemaphoreGiveFromISR(g_ctx.rx_cnt_sem, &task_woken);
    }
    return (task_woken == pdTRUE);
}

static bool IRAM_ATTR twai_state_change_callback(twai_node_handle_t handle, const twai_state_change_event_data_t *edata, void *user_ctx)
{
    (void)handle;
    (void)user_ctx;

    BaseType_t task_woken = pdFALSE;
    adapter_frame_pool_t *rx_pool = &g_ctx.rx_pool;

    /* TWAI-FD start leaves fcsi_int_st latched after _node_enable() stores
     * active, and repeated threshold interrupts can re-report the current
     * state until IDF-16835 fixes driver state-change filtering. */
    if (edata->old_sta == edata->new_sta) {
        return false;
    }
    /* Disabled is reported as bus-off, so the first bus-off -> active edge is
     * the node starting. A later edge, after a real bus-off, is recovery.
     * Dropped until the driver gets a proper stopped state (IDF-16835). */
    if (edata->new_sta == TWAI_ERROR_ACTIVE && edata->old_sta == TWAI_ERROR_BUS_OFF && !g_ctx.saw_bus_off) {
        return false;
    }
    if (edata->new_sta == TWAI_ERROR_BUS_OFF) {
        g_ctx.saw_bus_off = true;
    } else if (edata->new_sta == TWAI_ERROR_ACTIVE) {
        g_ctx.saw_bus_off = false;
    }

    if (frame_pool_full_with_reserved(rx_pool, 0)) {
        ESP_EARLY_LOGW(USB_TWAI_TAG, "No mem, drop state frame");
        return false;
    }

    // The state-change and RX callbacks run from the same ISR context, so in_idx does not need extra locking here.
    adapter_frame_t *frame = frame_pool_slot(rx_pool, rx_pool->in_idx);
    make_state_change_frame(frame, edata->new_sta);
    if (g_ctx.hw_timestamp) {
        frame->twai_frame.header.timestamp = edata->timestamp;
    }
    rx_pool->in_idx++;
    xSemaphoreGiveFromISR(g_ctx.rx_cnt_sem, &task_woken);
    return (task_woken == pdTRUE);
}

/* Echo completed and rejected frames in FIFO order to release their gs_usb
 * TX contexts. A pending head blocks later echoes until it completes. */
static void tx_echo_task(void *param)
{
    (void)param;

    adapter_frame_pool_t *tx_pool = &g_ctx.tx_pool;

    while (!atomic_load_explicit(&g_ctx.stopping, memory_order_acquire)) {
        // The binary semaphore can coalesce wakeups; drain all ready slots
        // from the head on each wakeup.
        if (xSemaphoreTake(g_ctx.tx_done_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (atomic_load_explicit(&g_ctx.stopping, memory_order_acquire)) {
            break;
        }

        xSemaphoreTake(g_ctx.usb_tx_mutex, portMAX_DELAY);
        while (!atomic_load_explicit(&g_ctx.stopping, memory_order_acquire) &&
                frame_pool_count(tx_pool) > 0) {
            adapter_frame_t *frame = frame_pool_slot(tx_pool, tx_pool->out_idx);

            uint8_t result = atomic_load_explicit(&frame->bus_tx_result, memory_order_acquire);
            if (result == BUS_TX_PENDING) {
                break;
            }
            /* The echo reuses the host's frame bytes, so pin the failure bit
             * to the result instead of trusting what the host sent. */
            if (result == BUS_TX_FAILED) {
                frame->gs_frame.flags |= GS_CAN_FLAG_TX_FAILED;
                ESP_LOGW(USB_TWAI_TAG, "TX frame not on bus, echoed as failed");
            } else {
                frame->gs_frame.flags &= ~GS_CAN_FLAG_TX_FAILED;
            }

            usb_write_frame(&frame->gs_frame);
            tx_pool->out_idx++;
        }
        xSemaphoreGive(g_ctx.usb_tx_mutex);
    }

    xSemaphoreGive(g_ctx.task_exit_sem);
    vTaskDelete(NULL);
}

static void twai_rx_task(void *param)
{
    (void)param;

    adapter_frame_pool_t *rx_pool = &g_ctx.rx_pool;

    while (!atomic_load_explicit(&g_ctx.stopping, memory_order_acquire)) {
        if (xSemaphoreTake(g_ctx.rx_cnt_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (atomic_load_explicit(&g_ctx.stopping, memory_order_acquire)) {
            break;
        }

        xSemaphoreTake(g_ctx.usb_tx_mutex, portMAX_DELAY);
        if (!atomic_load_explicit(&g_ctx.stopping, memory_order_acquire)) {
            adapter_frame_t *frame = frame_pool_slot(rx_pool, rx_pool->out_idx);
            frame_twai_to_gs(&frame->gs_frame, &frame->twai_frame, GS_HOST_FRAME_ECHO_ID_RX);
            if (frame->gs_frame.can_id & CAN_ERR_FLAG) {
                twai_node_status_t twai_status = {};
                if (twai_node_get_info(g_ctx.node_hdl, &twai_status, NULL) == ESP_OK) {
                    frame->gs_frame.data[6] = MIN(twai_status.tx_error_count, UINT8_MAX);
                    frame->gs_frame.data[7] = MIN(twai_status.rx_error_count, UINT8_MAX);
                }
            }

            usb_write_frame(&frame->gs_frame);
            rx_pool->out_idx++;
        }
        xSemaphoreGive(g_ctx.usb_tx_mutex);
    }

    xSemaphoreGive(g_ctx.task_exit_sem);
    vTaskDelete(NULL);
}

/* Queue one USB-originated frame to TWAI. The echo is sent from tx_echo_task after TX done. */
esp_err_t usb_twai_node_send(adapter_frame_t *frame)
{
    frame_gs_to_twai(&frame->twai_frame, &frame->gs_frame);
    return twai_node_transmit(g_ctx.node_hdl, &frame->twai_frame, 0);
}

// --------------- init and delete helpers ---------------
static void semaphore_delete_and_set_null(SemaphoreHandle_t *semaphore)
{
    if (*semaphore) {
        vSemaphoreDelete(*semaphore);
        *semaphore = NULL;
    }
}

static void runtime_resources_delete(void)
{
    semaphore_delete_and_set_null(&g_ctx.rx_cnt_sem);
    semaphore_delete_and_set_null(&g_ctx.tx_done_sem);
    semaphore_delete_and_set_null(&g_ctx.usb_in_done_sem);
    semaphore_delete_and_set_null(&g_ctx.task_exit_sem);
    semaphore_delete_and_set_null(&g_ctx.usb_tx_mutex);
    g_ctx.tx_pool.in_idx = 0;
    g_ctx.tx_pool.out_idx = 0;
    g_ctx.rx_pool.in_idx = 0;
    g_ctx.rx_pool.out_idx = 0;
}

static esp_err_t runtime_resources_create(void)
{
    g_ctx.rx_cnt_sem = xSemaphoreCreateCounting(FRAME_POOL_DEPTH, 0);
    /* Binary latch: TX-done ISR and transmit rejection signal "a frame finished",
     * tx_echo_task drains every finished frame from the pool head. */
    g_ctx.tx_done_sem = xSemaphoreCreateBinary();
    g_ctx.usb_in_done_sem = xSemaphoreCreateBinary();
    g_ctx.task_exit_sem = xSemaphoreCreateCounting(2, 0);
    g_ctx.usb_tx_mutex = xSemaphoreCreateMutex();
    if (g_ctx.usb_tx_mutex && g_ctx.rx_cnt_sem && g_ctx.tx_done_sem &&
            g_ctx.usb_in_done_sem && g_ctx.task_exit_sem) {
        return ESP_OK;
    }
    runtime_resources_delete();
    return ESP_ERR_NO_MEM;
}

esp_err_t usb_twai_node_start(void)
{
    esp_err_t ret = ESP_OK;

    g_ctx.saw_bus_off = false;
    atomic_store_explicit(&g_ctx.stopping, false, memory_order_relaxed);

    twai_onchip_node_config_t node_config = {
        .io_cfg = {
            .tx = TWAI_TX_GPIO,
            .rx = TWAI_RX_GPIO,
            .quanta_clk_out = GPIO_NUM_NC,
            .bus_off_indicator = GPIO_NUM_NC,
        },
        .bit_timing = {
            .bitrate = 500000,  // Just tmp bitrate for driver install, the usb will update the bitrate later.
        },
        .timestamp_resolution_hz = g_ctx.hw_timestamp ? 1000000 : 0,
        .tx_queue_depth = FRAME_POOL_DEPTH,
        .fail_retry_cnt = (g_ctx.requested_mode.flags & GS_CAN_MODE_ONE_SHOT) ? 0 : -1,
        .flags = {
            /* LOOP_BACK only feeds TX back to RX; another node must still ACK.
             * PRESUME_ACK is TWAI self-test: a missing ACK is not an error.
             * A single node needs both. A bus with other nodes needs only LOOP_BACK. */
            .enable_loopback = !!(g_ctx.requested_mode.flags & GS_CAN_MODE_LOOP_BACK),
            .enable_self_test = !!(g_ctx.requested_mode.flags & GS_CAN_MODE_PRESUME_ACK),
            .enable_listen_only = !!(g_ctx.requested_mode.flags & GS_CAN_MODE_LISTEN_ONLY),
        },
    };
    ESP_GOTO_ON_ERROR(runtime_resources_create(), err, USB_TWAI_TAG, "Failed to create runtime resources");
    ESP_GOTO_ON_ERROR(twai_new_node_onchip(&node_config, &g_ctx.node_hdl), err, USB_TWAI_TAG, "Failed to create TWAI node");

    twai_event_callbacks_t user_cbs = {
        .on_tx_done = twai_tx_done_callback,
        .on_rx_done = twai_rx_done_callback,
        .on_state_change = twai_state_change_callback,
    };
    ESP_GOTO_ON_ERROR(twai_node_register_event_callbacks(g_ctx.node_hdl, &user_cbs, NULL), err, USB_TWAI_TAG, "Failed to register TWAI callbacks");

    twai_timing_advanced_config_t btcfg = {}, *dbtcfg_ptr = NULL;
    timing_config_gs_to_twai(&btcfg, &g_ctx.requested_bittiming, false);
    // Classic TWAI maps non-zero ssp_offset to triple sampling; FD uses it as secondary sample point.
    if (g_ctx.requested_mode.flags & GS_CAN_MODE_TRIPLE_SAMPLE) {
        btcfg.ssp_offset = (uint8_t)(btcfg.prop_seg + btcfg.tseg_1);
    }
    ESP_LOGI(USB_TWAI_TAG, "btcfg brp %u prop %u seg1 %u seg2 %u sjw %u ssp %u", btcfg.brp, btcfg.prop_seg, btcfg.tseg_1, btcfg.tseg_2, btcfg.sjw, btcfg.ssp_offset);
#if SOC_HAS(TWAI_FD)
    twai_timing_advanced_config_t dbtcfg = {};
    if (g_ctx.requested_mode.flags & GS_CAN_MODE_FD) {
        timing_config_gs_to_twai(&dbtcfg, &g_ctx.requested_data_bittiming, true);
        dbtcfg_ptr = &dbtcfg;
        ESP_LOGI(USB_TWAI_TAG, "dbtcfg brp %u prop %u seg1 %u seg2 %u sjw %u", dbtcfg.brp, dbtcfg.prop_seg, dbtcfg.tseg_1, dbtcfg.tseg_2, dbtcfg.sjw);
    }
#endif
    ESP_GOTO_ON_ERROR(twai_node_reconfig_timing(g_ctx.node_hdl, &btcfg, dbtcfg_ptr), err, USB_TWAI_TAG, "Failed to reconfigure TWAI timing");

    ESP_GOTO_ON_ERROR(twai_node_enable(g_ctx.node_hdl), err, USB_TWAI_TAG, "Failed to enable TWAI node");

    ESP_GOTO_ON_FALSE(pdPASS == xTaskCreate(tx_echo_task, "tx_echo_task", 4096, NULL, 5, &g_ctx.tx_echo_task_handle),
                      ESP_ERR_NO_MEM, err, USB_TWAI_TAG, "Failed to create TX echo task");
    ESP_GOTO_ON_FALSE(pdPASS == xTaskCreate(twai_rx_task, "twai_rx_task", 4096, NULL, 5, &g_ctx.twai_rx_task_handle),
                      ESP_ERR_NO_MEM, err, USB_TWAI_TAG, "Failed to create TWAI RX task");

    return ESP_OK;

err:
    usb_twai_node_stop();
    return ret;
}

void usb_twai_node_stop(void)
{
    uint32_t tasks_to_wait = 0;

    atomic_store_explicit(&g_ctx.stopping, true, memory_order_release);
    if (g_ctx.node_hdl) {
        twai_node_disable(g_ctx.node_hdl);
    }
    if (g_ctx.tx_echo_task_handle) {
        tasks_to_wait++;
        g_ctx.tx_echo_task_handle = NULL;
        if (g_ctx.tx_done_sem) {
            xSemaphoreGive(g_ctx.tx_done_sem);
        }
    }
    if (g_ctx.twai_rx_task_handle) {
        tasks_to_wait++;
        g_ctx.twai_rx_task_handle = NULL;
        if (g_ctx.rx_cnt_sem) {
            xSemaphoreGive(g_ctx.rx_cnt_sem);
        }
    }
    if (g_ctx.usb_in_done_sem) {
        xSemaphoreGive(g_ctx.usb_in_done_sem);
    }
    while (tasks_to_wait > 0 && g_ctx.task_exit_sem) {
        xSemaphoreTake(g_ctx.task_exit_sem, portMAX_DELAY);
        tasks_to_wait--;
    }
    if (g_ctx.node_hdl) {
        twai_node_delete(g_ctx.node_hdl);
        g_ctx.node_hdl = NULL;
    }
    runtime_resources_delete();
}
