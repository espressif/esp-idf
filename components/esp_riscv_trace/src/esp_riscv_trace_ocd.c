/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_attr.h"
#include "esp_macros.h"
#include "esp_memory_utils.h"
#include "esp_rom_sys.h"
#include "esp_dbg_stubs.h"
#include "esp_private/startup_internal.h"
#include "soc/soc_caps.h"
#include "hal/cache_hal.h"
#include "hal/riscv_trace_ll.h"
#include "riscv/rv_utils.h"
#include "esp_riscv_trace_priv.h"
#include "esp_riscv_trace_ocd.h"

#if CONFIG_ESP_RISCV_TRACE_OPENOCD_CONTROL
/* OpenOCD halts the application, then runs ocd_start() or ocd_stop() on one core.
 * Neither function takes locks, logs messages, or allocates heap memory.
 * They run from flash, so OpenOCD must call them with the flash cache enabled. */

bool esp_riscv_trace_ocd_capture_active(int core_id)
{
    uint8_t state = g_esp_riscv_trace_ocd.cores[core_id].state;
    return state != ESP_RISCV_TRACE_OCD_STATE_IDLE && state != ESP_RISCV_TRACE_OCD_STATE_STOPPED;
}

static bool core_is_traced(int core)
{
    return esp_riscv_trace_get_handle(core) != NULL;
}

static bool core_is_busy(int core)
{
    esp_riscv_trace_handle_t handle = esp_riscv_trace_get_handle(core);
    return handle != NULL && handle->busy;
}

static uint32_t core_mask_of(bool (*pred)(int core))
{
    uint32_t mask = 0;
    for (int core = 0; core < SOC_CPU_CORES_NUM; core++) {
        if (pred(core)) {
            mask |= BIT(core);
        }
    }
    return mask;
}

static bool core_is_switching_bank(int core)
{
    esp_riscv_trace_handle_t handle = esp_riscv_trace_get_handle(core);
    return handle != NULL && handle->stream_bank_switch_in_progress;
}

/* Zeroes the buffer and writes it back. OpenOCD treats nonzero data at or beyond the write pointer
 * as evidence that the loop buffer wrapped. */
static void clear_buffer(esp_riscv_trace_handle_t handle)
{
    memset(handle->buffer, 0, handle->buffer_size);
#if SOC_CACHE_WRITEBACK_SUPPORTED
    /* The encoder writes memory directly, so no dirty line may be written back over its data. */
    cache_hal_writeback_addr((uint32_t)handle->buffer, handle->buffer_size);
#endif
}

/* Sets the encoder write range to size bytes at start, with the end address on the last word. */
static IRAM_ATTR void set_mem_range(trace_dev_t *dev, uint32_t start, uint32_t size)
{
    riscv_trace_ll_set_mem_start_addr(dev, start);
    riscv_trace_ll_set_mem_end_addr(dev, start + size - sizeof(uint32_t));
}

static uint32_t stream_bank_size(esp_riscv_trace_handle_t handle)
{
    return ESP_ALIGN_DOWN(handle->buffer_size / ESP_RISCV_TRACE_OCD_BANK_COUNT, sizeof(uint32_t));
}

/* Splits the buffer into the stream banks, resets their fields and points the encoder at bank 0. */
static void setup_banks(esp_riscv_trace_handle_t handle, esp_riscv_trace_ocd_core_t *ocd)
{
    uint32_t bank_size = stream_bank_size(handle);
    uint32_t base = (uint32_t)handle->buffer;

    *ocd = (esp_riscv_trace_ocd_core_t) {
        .bank_addr = {base, base + bank_size},
        .bank_size = bank_size,
    };
    handle->stream_bank_switch_in_progress = false;
    handle->active_stream_bank_published = false;
    set_mem_range(handle->hal.dev, base, bank_size);
}

static void read_capture_cfg(trace_dev_t *dev, esp_riscv_trace_capture_cfg_t *cfg)
{
    cfg->mem_loop = riscv_trace_ll_get_mem_loop(dev);
    cfg->resync_mode = riscv_trace_ll_get_resync_mode(dev);
    cfg->resync_threshold = riscv_trace_ll_get_resync_threshold(dev);
}

static void write_capture_cfg(trace_dev_t *dev, const esp_riscv_trace_capture_cfg_t *cfg)
{
    riscv_trace_ll_set_mem_loop(dev, cfg->mem_loop);
    riscv_trace_ll_set_resync_mode(dev, cfg->resync_mode);
    riscv_trace_ll_set_resync_threshold(dev, cfg->resync_threshold);
}

/* Marks the handle stopped and records the stop in the snapshot. The encoder is already off. */
static void record_capture_stopped(esp_riscv_trace_handle_t handle, int core_id)
{
    trace_dev_t *dev = handle->hal.dev;
    uint32_t head_offset;
    bool head_valid = esp_riscv_trace_head_offset(handle, riscv_trace_ll_get_mem_current_addr(dev), &head_offset);

    esp_riscv_trace_snapshot_stop_nolock(core_id, riscv_trace_ll_get_fifo_status(dev),
                                         riscv_trace_ll_get_intr_raw(dev), head_offset, head_valid);
    handle->state = ESP_RISCV_TRACE_STATE_STOPPED;
}

/* Publishes the bank the encoder wrote last. The encoder is off. */
static IRAM_ATTR void publish_active_bank(esp_riscv_trace_handle_t handle, esp_riscv_trace_ocd_core_t *ocd)
{
    uint8_t bank = ocd->active_bank;
    uint32_t current = riscv_trace_ll_get_mem_current_addr(handle->hal.dev);
    /* The write pointer stays on the last word after memory-full, so the overwritten word is left out. */
    esp_riscv_trace_ocd_publish(ocd, bank, current - ocd->bank_addr[bank]);
    handle->active_stream_bank_published = true;
}

/* Returns the error a stop reports for an encoder that is off. */
static uint8_t stop_error(trace_dev_t *dev, bool fifo_empty)
{
    if (!fifo_empty) {
        return ESP_RISCV_TRACE_OCD_ERR_FIFO_TIMEOUT;
    }
    bool overflowed = (riscv_trace_ll_get_intr_raw(dev) & RISCV_TRACE_INTR_FIFO_OVERFLOW) != 0;
    return overflowed ? ESP_RISCV_TRACE_OCD_ERR_FIFO_OVF : ESP_RISCV_TRACE_OCD_ERR_NONE;
}

/* Marks the capture on one core stopped for OpenOCD. An earlier error is kept. */
static void publish_ocd_stopped(esp_riscv_trace_ocd_core_t *ocd, uint8_t error)
{
    if (ocd->error == ESP_RISCV_TRACE_OCD_ERR_NONE) {
        ocd->error = error;
    }
    __atomic_store_n(&ocd->state, ESP_RISCV_TRACE_OCD_STATE_STOPPED, __ATOMIC_RELEASE);
}

/* Starts a capture in mode on one core. No previous OpenOCD capture owns this core. */
static esp_err_t start_core(int core_id, int mode)
{
    esp_riscv_trace_handle_t handle = esp_riscv_trace_get_handle(core_id);
    trace_dev_t *dev = handle->hal.dev;
    esp_riscv_trace_ocd_core_t *ocd = &g_esp_riscv_trace_ocd.cores[core_id];

    /* Stop a running app or autostart capture. Its data is discarded. */
    riscv_trace_ll_set_intr_ena(dev, 0);
    if (!esp_riscv_trace_stop_and_wait_fifo_empty(dev)) {
        /* Leftover FIFO data would land in the cleared buffer. Refuse and keep the app capture stopped. */
        if (handle->state == ESP_RISCV_TRACE_STATE_STARTED) {
            record_capture_stopped(handle, core_id);
        }
        ocd->error = ESP_RISCV_TRACE_OCD_ERR_FIFO_TIMEOUT;
        return ESP_ERR_TIMEOUT;
    }

    read_capture_cfg(dev, &handle->saved_cfg);
    esp_riscv_trace_capture_cfg_t cfg = handle->saved_cfg;
    bool stream = mode == ESP_RISCV_TRACE_OCD_MODE_STREAM;
    cfg.mem_loop = !stream;
    if (!stream && cfg.resync_mode == RISCV_TRACE_RESYNC_DISABLED) {
        /* A wrapped loop buffer is decodable only with periodic resync. */
        cfg.resync_mode = RISCV_TRACE_RESYNC_PACKET;
        cfg.resync_threshold = CONFIG_ESP_RISCV_TRACE_RESYNC_THRESHOLD;
    }

    clear_buffer(handle);
    write_capture_cfg(dev, &cfg);
    if (stream) {
        setup_banks(handle, ocd);
    }
    riscv_trace_ll_update_mem_current_addr(dev);
    riscv_trace_ll_clear_intr(dev, RISCV_TRACE_INTR_FIFO_OVERFLOW | RISCV_TRACE_INTR_MEM_FULL);
    /* Overflow stays a raw bit for stop to read. Only stream mode enables the memory-full interrupt,
     * for its bank switch. */
    if (stream) {
        riscv_trace_ll_set_intr_ena(dev, RISCV_TRACE_INTR_MEM_FULL);
    }
    /* Restart keeps the capture running after an overflow. */
    riscv_trace_ll_set_restart_ena(dev, true);

    handle->state = ESP_RISCV_TRACE_STATE_STARTED;
    ocd->mode = mode;
    ocd->state = stream ? ESP_RISCV_TRACE_OCD_STATE_STREAMING : ESP_RISCV_TRACE_OCD_STATE_LOOPING;
    ocd->error = ESP_RISCV_TRACE_OCD_ERR_NONE;
    esp_riscv_trace_snapshot_start_nolock(core_id, &cfg);

    riscv_trace_ll_trigger_on(dev);
    return ESP_OK;
}

/* Stops the OpenOCD capture on one core and gives the encoder back stopped. */
static esp_err_t stop_core(int core_id)
{
    esp_riscv_trace_handle_t handle = esp_riscv_trace_get_handle(core_id);
    trace_dev_t *dev = handle->hal.dev;
    esp_riscv_trace_ocd_core_t *ocd = &g_esp_riscv_trace_ocd.cores[core_id];

    riscv_trace_ll_set_intr_ena(dev, 0);
    bool fifo_empty = esp_riscv_trace_stop_and_wait_fifo_empty(dev);
    /* A stream ends with the bank in use, unless a switch already published it. */
    if (ocd->state == ESP_RISCV_TRACE_OCD_STATE_STREAMING && !handle->active_stream_bank_published) {
        publish_active_bank(handle, ocd);
    }
    uint8_t error = stop_error(dev, fifo_empty);
    record_capture_stopped(handle, core_id);

    /* Give the encoder back with the app configuration and range. It stays stopped. */
    write_capture_cfg(dev, &handle->saved_cfg);
    set_mem_range(dev, (uint32_t)handle->buffer, handle->buffer_size);
    /* Drop cached lines so an app read after this sees the encoder data. */
    cache_hal_invalidate_addr((uint32_t)handle->buffer, handle->buffer_size);

    /* A FIFO that did not empty is reported, but the encoder is still released. */
    publish_ocd_stopped(ocd, error);

    return fifo_empty ? ESP_OK : ESP_ERR_TIMEOUT;
}

static uint16_t IRAM_ATTR session_tag(void)
{
    return __atomic_load_n(&g_esp_riscv_trace_ocd.hdr.session_tag, __ATOMIC_ACQUIRE);
}

/* Leaves the encoder off and its interrupt masked for the rest of the stream. */
static void IRAM_ATTR end_switch(esp_riscv_trace_handle_t handle)
{
    riscv_trace_ll_set_intr_ena(handle->hal.dev, 0);
    handle->stream_bank_switch_in_progress = false;
}

/* Publishes the full bank and restarts the encoder on the other one, from the memory-full interrupt. */
bool IRAM_ATTR esp_riscv_trace_ocd_switch_bank(esp_riscv_trace_handle_t handle)
{
    trace_dev_t *dev = handle->hal.dev;
    esp_riscv_trace_ocd_core_t *ocd = &g_esp_riscv_trace_ocd.cores[handle->core_id];

    if (ocd->state != ESP_RISCV_TRACE_OCD_STATE_STREAMING) {
        return false;
    }
    handle->stream_bank_switch_in_progress = true;
    bool fifo_empty = esp_riscv_trace_stop_and_wait_fifo_empty(dev);

    uint8_t other = (ocd->active_bank + 1) % ESP_RISCV_TRACE_OCD_BANK_COUNT;
    publish_active_bank(handle, ocd);

    if (!fifo_empty) {
        /* The published length may miss the FIFO tail. */
        ocd->error = ESP_RISCV_TRACE_OCD_ERR_FIFO_TIMEOUT;
        __atomic_store_n(&ocd->state, ESP_RISCV_TRACE_OCD_STATE_ERROR, __ATOMIC_RELEASE);
        end_switch(handle);
        return true;
    }

    if (!esp_riscv_trace_ocd_bank_acked(ocd, other)) {
        /* Masking keeps higher-priority interrupts from running untraced while the encoder is off. */
        rv_utils_intr_global_disable();
        /* Only OpenOCD can release this wait. A timeout could not tell a slow host from a dead one,
         * so if OpenOCD disconnects this core keeps waiting until reset. */
        while (!esp_riscv_trace_ocd_bank_acked(ocd, other) && session_tag() != 0) {
        }
        rv_utils_intr_global_enable();
        if (!esp_riscv_trace_ocd_bank_acked(ocd, other)) {
            /* OpenOCD ended the stream and still owns the other bank. */
            end_switch(handle);
            return true;
        }
    }

    set_mem_range(dev, ocd->bank_addr[other], ocd->bank_size);
    riscv_trace_ll_update_mem_current_addr(dev);
    riscv_trace_ll_clear_intr(dev, RISCV_TRACE_INTR_MEM_FULL);
    ocd->active_bank = other;
    handle->active_stream_bank_published = false;
    /* Check the tag and state just before restarting. If OpenOCD clears the tag after this check,
     * this core can restart the encoder once. The stop path turns it off again. */
    if (session_tag() != 0 &&
            __atomic_load_n(&ocd->state, __ATOMIC_ACQUIRE) == ESP_RISCV_TRACE_OCD_STATE_STREAMING) {
        riscv_trace_ll_set_restart_ena(dev, true);
        riscv_trace_ll_trigger_on(dev);
    }
    handle->stream_bank_switch_in_progress = false;
    return true;
}

/* Publishes the bank in use at panic. A switch interrupted before it published that bank reports the bank lost. */
bool esp_riscv_trace_ocd_panic_finalize(esp_riscv_trace_handle_t handle, bool fifo_empty, uint8_t *error)
{
    esp_riscv_trace_ocd_core_t *ocd = &g_esp_riscv_trace_ocd.cores[handle->core_id];

    if (ocd->state != ESP_RISCV_TRACE_OCD_STATE_STREAMING) {
        return false;
    }
    if (!handle->active_stream_bank_published) {
        if (handle->stream_bank_switch_in_progress) {
            *error = ESP_RISCV_TRACE_OCD_ERR_BANK_LOST;
            return true;
        }
        publish_active_bank(handle, ocd);
    }
    *error = stop_error(handle->hal.dev, fifo_empty);
    return true;
}

void esp_riscv_trace_ocd_panic_publish_stopped(int core_id, uint8_t error)
{
    publish_ocd_stopped(&g_esp_riscv_trace_ocd.cores[core_id], error);
}

/* Stops the cores in core_mask and returns the first error. */
static esp_err_t stop_cores(uint32_t core_mask)
{
    esp_err_t ret = ESP_OK;
    for (int core = 0; core < SOC_CPU_CORES_NUM; core++) {
        if (core_mask & BIT(core)) {
            esp_err_t err = stop_core(core);
            if (ret == ESP_OK) {
                ret = err;
            }
        }
    }
    return ret;
}

static bool core_mask_is_valid(uint32_t core_mask)
{
    return core_mask != 0 && (core_mask & ~core_mask_of(core_is_traced)) == 0;
}

/* A stream needs the switch interrupt, a buffer in internal RAM, and banks that hold data. */
static bool core_can_stream(int core)
{
    esp_riscv_trace_handle_t handle = esp_riscv_trace_get_handle(core);
    const uint8_t *last = handle->buffer + handle->buffer_size - 1;
    bool internal = esp_ptr_internal(handle->buffer) && esp_ptr_internal(last);
    /* A full bank leaves out its last word, so each bank needs one more word. */
    bool banks_hold_data = stream_bank_size(handle) >= 2 * sizeof(uint32_t);
    return handle->intr_handle != NULL && internal && banks_hold_data;
}

static bool core_mask_can_stream(uint32_t core_mask)
{
    for (int core = 0; core < SOC_CPU_CORES_NUM; core++) {
        if ((core_mask & BIT(core)) && !core_can_stream(core)) {
            return false;
        }
    }
    return true;
}

/* Starts every core in core_mask. If one fails, stops the cores already started by this call. */
static esp_err_t ocd_start(uint32_t core_mask, int mode, uint32_t session_tag)
{
    if (!core_mask_is_valid(core_mask)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mode != ESP_RISCV_TRACE_OCD_MODE_LOOP && mode != ESP_RISCV_TRACE_OCD_MODE_STREAM) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (mode == ESP_RISCV_TRACE_OCD_MODE_STREAM) {
        if ((uint16_t)session_tag == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        if (!core_mask_can_stream(core_mask)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    /* Check every core. A new capture would overwrite the session tag even if the active core is outside core_mask. */
    if (core_mask_of(esp_riscv_trace_ocd_capture_active)) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Starting now could overwrite an app call's changes or interrupt a snapshot update.
     * Wait until both have finished. */
    if ((core_mask & core_mask_of(core_is_busy)) || esp_riscv_trace_snapshot_busy()) {
        return ESP_ERR_NOT_FINISHED;
    }

    /* The header field holds the low 16 bits. */
    g_esp_riscv_trace_ocd.hdr.session_tag = (uint16_t)session_tag;
    uint32_t started = 0;
    for (int core = 0; core < SOC_CPU_CORES_NUM; core++) {
        if (!(core_mask & BIT(core))) {
            continue;
        }
        esp_err_t err = start_core(core, mode);
        if (err != ESP_OK) {
            stop_cores(started);
            return err;
        }
        started |= BIT(core);
    }
    return ESP_OK;
}

/* Stops every OpenOCD capture in core_mask and returns the first error. */
static esp_err_t ocd_stop(uint32_t core_mask)
{
    if (!core_mask_is_valid(core_mask)) {
        return ESP_ERR_INVALID_ARG;
    }
    /* A core halted during a bank switch could restart the encoder when it resumes, and the stop
     * writes the snapshot without its lock. Stop only after the switch and any snapshot update
     * have finished. */
    if ((core_mask & core_mask_of(core_is_switching_bank)) || esp_riscv_trace_snapshot_busy()) {
        return ESP_ERR_NOT_FINISHED;
    }

    uint32_t active = core_mask & core_mask_of(esp_riscv_trace_ocd_capture_active);
    return active ? stop_cores(active) : ESP_ERR_INVALID_STATE;
}
#endif /* CONFIG_ESP_RISCV_TRACE_OPENOCD_CONTROL */

#if SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
/* The debugger reads SPM without a cache sync. */
#define OCD_DRAM_ATTR SPM_DRAM_ATTR
#else
#define OCD_DRAM_ATTR
#endif

OCD_DRAM_ATTR esp_riscv_trace_ocd_t g_esp_riscv_trace_ocd = {
    .hdr = {
        .magic = ESP_RISCV_TRACE_OCD_MAGIC,
        .abi_version = ESP_RISCV_TRACE_OCD_ABI_VERSION,
        .core_count = SOC_CPU_CORES_NUM,
        .snapshot = &g_esp_riscv_trace_snapshot,
#if CONFIG_ESP_RISCV_TRACE_OPENOCD_CONTROL
        .start = ocd_start,
        .stop = ocd_stop,
#endif
    },
};

/* Referenced with -u so the linker keeps this object. */
void esp_riscv_trace_include_ocd(void)
{
}

ESP_SYSTEM_INIT_FN(esp_riscv_trace_ocd_init, SECONDARY, BIT(0), 139)
{
    return esp_dbg_stub_entry_set(ESP_DBG_STUB_ENTRY_RISCV_TRACE, (uint32_t)&g_esp_riscv_trace_ocd);
}
