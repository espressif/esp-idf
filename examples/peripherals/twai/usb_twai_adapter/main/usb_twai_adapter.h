/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * USB-TWAI adapter internals. The wire format follows gs_usb.
 *
 * Control path: TinyUSB vendor control transfers (bit timing, start/stop, caps).
 * Data path: bulk OUT size follows the channel mode; bulk IN size follows each frame's FD flag.
 * The TX FIFO echoes completed and rejected frames in submission order, with
 * GS_CAN_FLAG_TX_FAILED set on failure. RX frames use echo_id = UINT32_MAX.
 */

#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "hal/twai_types.h"
#include "gs_usb.h"

#define USB_TWAI_TAG            "usb_twai"

/* sw_version: keep > 2 so Linux does not apply legacy device quirks; YYMMDD is fine.
 * hw_version: board/hardware revision, start from 1.
 */
#define GS_DEVICE_SW_VERSION     260715
#define GS_DEVICE_HW_VERSION     1
#define GS_DEVICE_CHANNEL_COUNT  1

#define TWAI_TX_GPIO           4
#define TWAI_RX_GPIO           5

/* Frame pool depth for each directional buffer (USB->TWAI and TWAI->USB), must be a power of 2. */
#define FRAME_POOL_DEPTH       256
_Static_assert((UINT32_MAX % FRAME_POOL_DEPTH) == (FRAME_POOL_DEPTH - 1), "invalid FRAME_POOL_DEPTH value");

enum {
    ITF_NUM_VENDOR = 0, /* TinyUSB vendor interface index for gs_usb bulk endpoints */
    ITF_NUM_TOTAL,      /* Number of USB interfaces in the configuration descriptor */
};

enum {
    BUS_TX_PENDING = 0, /* Accepted by the driver, still waiting for TX done. */
    BUS_TX_SENT = 1,    /* Controller reported the frame was transmitted. */
    BUS_TX_FAILED = 2, /* Controller finished the attempt and the frame was not sent, or the driver rejected the frame. */
};

/**
 * One pool slot: TWAI header + gs_usb wire frame.
 * twai_frame is first so a TX-done pointer to it is this struct.
 * twai_frame.buffer points at gs_frame.data so payload is zero-copied.
 */
typedef struct {
    twai_frame_t twai_frame;
    struct gs_host_frame gs_frame;
    atomic_uchar bus_tx_result; /* TX pool: BUS_TX_* */
} adapter_frame_t;
_Static_assert(offsetof(adapter_frame_t, twai_frame) == 0, "twai_frame must be first in adapter_frame_t");

/**
 * Ring of adapter frames for one direction.
 *
 * TX and RX use separate pools: USB->TWAI (tx_pool) and TWAI->USB (rx_pool) have
 * different producers/consumers and overflow rules (RX keeps one slot for error frames).
 * in_idx is the next free write slot; out_idx is the next slot to consume.
 */
typedef struct {
    adapter_frame_t frame[FRAME_POOL_DEPTH];
    _Atomic uint32_t in_idx;
    _Atomic uint32_t out_idx;
} adapter_frame_pool_t;

/* Shared runtime context for the USB-to-TWAI adapter tasks and state. */
typedef struct {
    adapter_frame_pool_t tx_pool;
    adapter_frame_pool_t rx_pool;
    SemaphoreHandle_t usb_tx_mutex;
    SemaphoreHandle_t usb_in_done_sem; /* Wake the writer when TinyUSB advances bulk IN. */
    SemaphoreHandle_t tx_done_sem;  /* Binary latch: a TX pool frame reached a terminal state (sent/failed) */
    SemaphoreHandle_t rx_cnt_sem;   /* One token per RX pool frame, in receive order */
    SemaphoreHandle_t task_exit_sem;   /* Counting semaphore signaled as worker tasks exit */

    TaskHandle_t twai_rx_task_handle;
    TaskHandle_t tx_echo_task_handle;
    atomic_bool stopping;

    struct gs_host_config host_config;
    struct gs_device_bt_const_extended gsdev_bt_const;
    struct gs_device_bittiming requested_bittiming;
    struct gs_device_bittiming requested_data_bittiming;
    struct gs_device_mode requested_mode;
    struct gs_device_state device_state;
    uint32_t device_timestamp_us;

    twai_node_handle_t node_hdl;
    /* The driver uses bus-off for the disabled node. The first bus-off -> active
     * edge is the node starting. Tracked for a driver fix in IDF-16835. */
    volatile bool saw_bus_off;
    uint32_t usb_rx_frame_size;     /* Host -> device bulk frame size (no timestamp) */
    bool hw_timestamp;             /* Active session's bulk IN timestamp setting */
    volatile uint32_t tud_rx_pending;
} adapter_ctx_t;

extern adapter_ctx_t g_ctx;

static inline adapter_frame_t *frame_pool_slot(adapter_frame_pool_t *pool, uint32_t idx)
{
    return &pool->frame[idx % FRAME_POOL_DEPTH];
}

static inline uint32_t frame_pool_count(const adapter_frame_pool_t *pool)
{
    uint32_t in = atomic_load_explicit(&pool->in_idx, memory_order_acquire);
    uint32_t out = atomic_load_explicit(&pool->out_idx, memory_order_acquire);
    return in - out;
}

static inline bool frame_pool_full_with_reserved(const adapter_frame_pool_t *pool, uint32_t reserved_slots)
{
    return frame_pool_count(pool) >= (FRAME_POOL_DEPTH - reserved_slots);
}

/* Populate GS-USB descriptors with the local TWAI hardware capabilities. */
void usb_twai_fetch_hw_caps(void);

/* Initialize the USB device stack used by the adapter. */
void usb_twai_init_usb(void);

/* Create and start the TWAI node used to exchange frames with the bus. */
esp_err_t usb_twai_node_start(void);

/* Send a frame to the TWAI driver. The driver rejects with
 * ESP_ERR_INVALID_STATE while the node is bus-off. */
esp_err_t usb_twai_node_send(adapter_frame_t *frame);

/* Stop TWAI traffic and tasks, and delete the TWAI node. */
void usb_twai_node_stop(void);
