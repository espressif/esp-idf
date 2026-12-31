/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "sdkconfig.h"

#if CONFIG_I2S_ENABLE_DEBUG_LOG
// The local log level must be defined before including esp_log.h
// Set the maximum log level for this source file
#define LOG_LOCAL_LEVEL ESP_LOG_DEBUG
#endif
#include "esp_log.h"

#include "hal/i2s_periph.h"
#include "soc/soc_caps.h"
#include "hal/i2s_hal.h"
#include "hal/i2s_types.h"
#include "hal/hal_utils.h"
#include "hal/dma_types.h"

#if I2S_LL_GET(ADC_DAC_CAPABLE)
#include "hal/adc_ll.h"
#endif
#include "esp_private/i2s_platform.h"
#include "esp_private/esp_clk.h"
#if SOC_HAS(PAU)
#include "esp_private/sleep_retention.h"
#endif
#if SOC_GDMA_SUPPORTED
#include "hal/gdma_ll.h"
#endif

#include "driver/gpio.h"
#include "esp_private/gpio.h"
#include "driver/i2s_common.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#if SOC_I2S_SUPPORTS_PDM_TX || SOC_I2S_SUPPORTS_PDM_RX
#include "driver/i2s_pdm.h"
#endif
#include "i2s_private.h"

#if CONFIG_IDF_TARGET_ESP32
#include "esp_clock_output.h"
#endif

#include "esp_clk_tree.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_intr_alloc.h"
#include "esp_check.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_private/esp_cache_private.h"
#include "esp_private/mspi_mem_barrier.h"

#include "esp_rom_gpio.h"
#include "esp_memory_utils.h"

#define I2S_DMA_BUFFER_MAX_SIZE     DMA_DESCRIPTOR_BUFFER_MAX_SIZE
#define I2S_DMA_DEFAULT_BURST_SIZE  32

static const char *TAG = "i2s_common";

static uint32_t i2s_resolve_dma_burst_size(size_t requested)
{
    uint32_t burst_size = (uint32_t)requested;
    if (burst_size == 0) {
        burst_size = I2S_DMA_DEFAULT_BURST_SIZE;
        ESP_LOGD(TAG, "dma_burst_size is 0, using default %d", I2S_DMA_DEFAULT_BURST_SIZE);
    }

#if SOC_GDMA_SUPPORTED && !GDMA_LL_AHB_BURST_SIZE_ADJUSTABLE
    if (requested != 0) {
        ESP_LOGW(TAG, "chip does not support configurable DMA burst size, using default burst size instead");
    }
    burst_size = I2S_DMA_DEFAULT_BURST_SIZE;
#endif

    return burst_size;
}

#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
static void s_i2s_channel_update_tx_sync_callback(i2s_chan_handle_t tx_handle,
                                                  i2s_tx_fifo_sync_callback_t cb,
                                                  void *user_data);
#endif

FORCE_INLINE_ATTR void *i2s_dma_calloc(const i2s_dma_t *dma, size_t num, size_t size)
{
    uint32_t caps = dma->buffer_in_psram ?
                    (MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT) : I2S_DMA_ALLOC_CAPS;
    return heap_caps_aligned_calloc(dma->buf_alignment, num, size, caps);
}

FORCE_INLINE_ATTR void IRAM_ATTR i2s_dma_buf_sync(const i2s_dma_t *dma, void *buf, size_t size, int flags)
{
#if CONFIG_SPIRAM
    if ((flags & ESP_CACHE_MSYNC_FLAG_DIR_M2C) && dma->buffer_in_psram) {
        esp_psram_mspi_mb();
    }
#endif
    if (esp_cache_get_line_size_by_addr(buf) > 0) {
        esp_cache_msync(buf, size, flags);
    }
}

void i2s_dma_sync_buffers_for_start(const i2s_dma_t *dma)
{
    if (!dma || !dma->bufs) {
        return;
    }
    for (int i = 0; i < dma->desc_num; i++) {
        i2s_dma_buf_sync(dma, dma->bufs[i], dma->buf_size,
                         ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
}

/*
 * Control-plane lock hierarchy:
 * controller mutex -> clock-tree lock -> short peripheral spinlock.
 * The controller mutex protects the controller and the control-plane state of both of its channels.
 * HW v1 port migration is the only operation that also takes a target
 * controller mutex. It keeps the source controller locked, so the handle
 * remains valid until the binding update commits.
 */
i2s_controller_t *i2s_channel_lock(i2s_chan_handle_t handle)
{
    while (true) {
        /* Port migration can change this pointer before the controller mutex is
         * obtained. Snapshot it atomically, then validate it under the mutex. */
        portENTER_CRITICAL(&g_i2s.spinlock);
        i2s_controller_t *controller = handle->controller;
        portEXIT_CRITICAL(&g_i2s.spinlock);

        xSemaphoreTake(controller->mutex, portMAX_DELAY);
        if (controller == handle->controller) {
            return controller;
        }
        xSemaphoreGive(controller->mutex);
    }
}

void i2s_channel_unlock(i2s_controller_t *locked_controller)
{
    xSemaphoreGive(locked_controller->mutex);
}

/* Keep peer initialization from changing shared hardware while disable waits for its data path. */
esp_err_t i2s_channel_check_init_state(i2s_chan_handle_t handle)
{
    i2s_chan_handle_t peer = i2s_channel_get_peer(handle);
    ESP_RETURN_ON_FALSE(!peer || peer->state != I2S_CHAN_STATE_STOPPING,
                        ESP_ERR_INVALID_STATE, TAG, "the peer channel is still stopping");
    return ESP_OK;
}

/* Enforce the READY-state boundary for reconfiguration. A running duplex peer is
 * allowed; changes to clock resources shared with it are checked separately. */
esp_err_t i2s_channel_check_reconfig_state(i2s_chan_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, TAG,
                        "I2S channel must be disabled before reconfiguration");
    if (handle->controller->full_duplex) {
        i2s_chan_handle_t peer = i2s_channel_get_peer(handle);
        ESP_RETURN_ON_FALSE(peer && peer->state != I2S_CHAN_STATE_STOPPING, ESP_ERR_INVALID_STATE, TAG,
                            "the paired duplex channel is still stopping");
    }
    return ESP_OK;
}

/*---------------------------------------------------------------------------
                         Duplex Constitution Helpers
 ----------------------------------------------------------------------------
    Scope: This file only
 ----------------------------------------------------------------------------*/

/* Extract the duplex candidate from a fully-initialized channel's stored configuration.
 * @note Only valid for a channel that has reached the READY state, because the slot/clock/gpio
 *       information is read back from `handle->mode_info`. */
static esp_err_t s_i2s_extract_duplex_candidate(i2s_chan_handle_t handle, i2s_duplex_candidate_t *out)
{
    /* Only STD and TDM modes can constitute duplex, reject the others (e.g. PDM) up front */
#if SOC_I2S_SUPPORTS_TDM
    if (handle->mode != I2S_COMM_MODE_STD && handle->mode != I2S_COMM_MODE_TDM) {
#else
    if (handle->mode != I2S_COMM_MODE_STD) {
#endif
        return ESP_ERR_NOT_SUPPORTED;
    }

    memset(out, 0, sizeof(*out));

    /* The clk_cfg and gpio_cfg sub-structures share the same layout between STD and TDM modes
     * (only the slot_cfg differs), so resolve the mode-specific pointers here and fill the
     * candidate with the shared logic below. */
    i2s_std_clk_config_t *clk_cfg = NULL;
    i2s_std_gpio_config_t *gpio_cfg = NULL;
    uint32_t slot_bits = 0;
    if (handle->mode == I2S_COMM_MODE_STD) {
        i2s_std_config_t *cfg = (i2s_std_config_t *)handle->mode_info;
        clk_cfg = &cfg->clk_cfg;
        gpio_cfg = &cfg->gpio_cfg;
        slot_bits = cfg->slot_cfg.slot_bit_width;
    }
#if SOC_I2S_SUPPORTS_TDM
    else {
        i2s_tdm_config_t *cfg = (i2s_tdm_config_t *)handle->mode_info;
        clk_cfg = (i2s_std_clk_config_t *)&cfg->clk_cfg;
        gpio_cfg = (i2s_std_gpio_config_t *)&cfg->gpio_cfg;
        slot_bits = cfg->slot_cfg.slot_bit_width;
    }
#endif

    out->ws_pin = gpio_cfg->ws;
    out->bclk_pin = gpio_cfg->bclk;
    out->total_frame_bits = handle->total_slot * slot_bits;
    out->sample_rate_hz = clk_cfg->sample_rate_hz;
    out->clk_src = clk_cfg->clk_src;
    out->bclk_inv = gpio_cfg->invert_flags.bclk_inv;
    out->ws_inv = gpio_cfg->invert_flags.ws_inv;
    return ESP_OK;
}

/* Whether the shared BCLK/WS configurations of the two candidates are identical.
 * The slot layout and clock source are intentionally NOT compared here, only the
 * resulting frame timing (sample rate + total frame bits) and the shared BCLK/WS
 * settings are. */
static bool s_i2s_duplex_candidate_match(const i2s_duplex_candidate_t *a, const i2s_duplex_candidate_t *b)
{
    return a->ws_pin == b->ws_pin &&
           a->bclk_pin == b->bclk_pin &&
           a->sample_rate_hz == b->sample_rate_hz &&
           a->total_frame_bits == b->total_frame_bits &&
           a->bclk_inv == b->bclk_inv &&
           a->ws_inv == b->ws_inv;
}

void i2s_channel_try_to_constitute_duplex(i2s_chan_handle_t handle, const i2s_duplex_candidate_t *candidate)
{
    i2s_chan_handle_t another_handle = i2s_channel_get_peer(handle);

    /* The other direction channel must be registered and fully initialized to be compared with */
    if (!another_handle ||
            (another_handle->state != I2S_CHAN_STATE_READY &&
             another_handle->state != I2S_CHAN_STATE_RUNNING)) {
        return;
    }

    if (!handle->controller->full_duplex) {
        /* Sharing BCLK/WS requires valid (used) WS and BCK pins on the current channel */
        if (candidate->ws_pin < 0 || candidate->bclk_pin < 0) {
            ESP_LOGD(TAG, "%s channel on I2S%d: WS/BCK pins unused, cannot constitute duplex",
                     handle->dir == I2S_DIR_TX ? "tx" : "rx", handle->controller->id);
            return;
        }

        i2s_duplex_candidate_t another_candidate;
        if (s_i2s_extract_duplex_candidate(another_handle, &another_candidate) != ESP_OK) {
            return;
        }

        /* Constitute duplex only when the shared BCLK/WS configurations are identical and the frame
         * timing (sample rate + total frame bits) matches. The slot layout and clock config may differ. */
        if (!s_i2s_duplex_candidate_match(candidate, &another_candidate)) {
            ESP_LOGD(TAG, "%s channel on I2S%d: BCLK/WS/frame configurations don't match, cannot constitute duplex",
                     handle->dir == I2S_DIR_TX ? "tx" : "rx", handle->controller->id);
            return;
        }

        /* All conditions met, constitute duplex */
        handle->controller->full_duplex = true;
        ESP_LOGD(TAG, "Constitute full-duplex on port %d", handle->controller->id);
    }

    /* Handle slave role fallback when both channels are master.
     * The later initialized channel must be slave for full duplex */
    if (handle->controller->full_duplex &&
            handle->role == I2S_ROLE_MASTER &&
            another_handle->role == I2S_ROLE_MASTER) {
        handle->role = I2S_ROLE_SLAVE;
        handle->full_duplex_slave = true;
        ESP_LOGW(TAG, "the %s channel on I2S%d is switched from master to slave for full-duplex mode",
                 handle->dir == I2S_DIR_TX ? "tx" : "rx", handle->controller->id);
    }
}

/*---------------------------------------------------------------------------
                             I2S Static APIs
 ----------------------------------------------------------------------------
    Scope: This file only
 ----------------------------------------------------------------------------*/

#if I2S_USE_RETENTION_LINK
static esp_err_t s_i2s_create_sleep_retention_link_cb(void *arg)
{
    i2s_controller_t *i2s_obj = (i2s_controller_t *)arg;
    ESP_RETURN_ON_ERROR(sleep_retention_entries_create(i2s_reg_retention_info[i2s_obj->id].entry_array,
                                                       i2s_reg_retention_info[i2s_obj->id].array_size,
                                                       REGDMA_LINK_PRI_I2S, i2s_obj->slp_retention_mod),
                        TAG, "create retention link failed");
    return ESP_OK;
}

static void s_i2s_create_retention_module(i2s_controller_t *i2s_obj)
{
    sleep_retention_module_t module = i2s_obj->slp_retention_mod;

    xSemaphoreTake(i2s_obj->mutex, portMAX_DELAY);
    if (i2s_obj->retention_link_created == false) {
        if (sleep_retention_module_allocate(module) != ESP_OK) {
            // even though the sleep retention module create failed, I2S driver should still work, so just warning here
            ESP_LOGW(TAG, "create retention module failed, power domain can't turn off");
        } else {
            i2s_obj->retention_link_created = true;
            if (sleep_retention_module_attach(module) != ESP_OK) {
                ESP_LOGW(TAG, "attach retention module failed, power domain can't turn off");
            }
        }
    }
    xSemaphoreGive(i2s_obj->mutex);
}
#endif // I2S_USE_RETENTION_LINK

static void i2s_tx_channel_start(i2s_chan_handle_t handle)
{
    i2s_hal_tx_reset(&(handle->controller->hal));
#if SOC_GDMA_SUPPORTED
    if (handle->dma.dma_chan) {
        gdma_reset((handle->dma.dma_chan));
    }
#else
    i2s_hal_tx_reset_dma(&(handle->controller->hal));
#endif
    i2s_hal_tx_reset_fifo(&(handle->controller->hal));
    handle->dma.link_index = 0;
    /* Write back CPU updates (e.g. preload) then drop cache lines before DMA owns the buffers. */
    i2s_dma_sync_buffers_for_start(&handle->dma);
#if SOC_GDMA_SUPPORTED
    if (handle->dma.dma_chan) {
        gdma_start((handle->dma.dma_chan), gdma_link_get_head_addr(handle->dma.dma_link));
    }
#else
    esp_intr_enable(handle->dma.dma_chan);
    i2s_hal_tx_enable_intr(&(handle->controller->hal));
    i2s_hal_tx_enable_dma(&(handle->controller->hal));
    i2s_hal_tx_start_link(&(handle->controller->hal), gdma_link_get_head_addr(handle->dma.dma_link));
#endif
    if (!handle->is_etm_start) {
        i2s_hal_tx_start(&(handle->controller->hal));
    }
}

static void i2s_rx_channel_start(i2s_chan_handle_t handle)
{
    i2s_hal_rx_reset(&(handle->controller->hal));
#if SOC_GDMA_SUPPORTED
#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (I2S_CHANNEL_RX_RECOMB_ENABLED(handle)) {
        i2s_recomb_reset_dma(handle);
    } else
#endif
        if (handle->dma.dma_chan) {
            gdma_reset(handle->dma.dma_chan);
            handle->dma.link_index = 0;
        }
#else
    i2s_hal_rx_reset_dma(&(handle->controller->hal));
#endif
    i2s_hal_rx_reset_fifo(&(handle->controller->hal));
#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (I2S_CHANNEL_RX_RECOMB_ENABLED(handle)) {
        i2s_recomb_start_dma(handle);
    } else
#endif
    {
        handle->dma.link_index = 0;
        /* Flush dirty CPU lines then invalidate so DMA writes cannot be overwritten by later evictions. */
        i2s_dma_sync_buffers_for_start(&handle->dma);
#if SOC_GDMA_SUPPORTED
        if (handle->dma.dma_chan) {
            gdma_start(handle->dma.dma_chan, gdma_link_get_head_addr(handle->dma.dma_link));
        }
#else
        esp_intr_enable(handle->dma.dma_chan);
        i2s_hal_rx_enable_intr(&(handle->controller->hal));
        i2s_hal_rx_enable_dma(&(handle->controller->hal));
        i2s_hal_rx_start_link(&(handle->controller->hal), gdma_link_get_head_addr(handle->dma.dma_link));
#endif
    }
    if (!handle->is_etm_start) {
        i2s_hal_rx_start(&(handle->controller->hal));
    }
}

static void i2s_tx_channel_stop(i2s_chan_handle_t handle)
{
    if (!handle->is_etm_stop) {
        i2s_hal_tx_stop(&(handle->controller->hal));
    }
#if SOC_GDMA_SUPPORTED
    if (handle->dma.dma_chan) {
        gdma_stop(handle->dma.dma_chan);
    }
#else
    i2s_hal_tx_stop_link(&(handle->controller->hal));
    i2s_hal_tx_disable_intr(&(handle->controller->hal));
    i2s_hal_tx_disable_dma(&(handle->controller->hal));
    esp_intr_disable(handle->dma.dma_chan);
#endif
}

static void i2s_rx_channel_stop(i2s_chan_handle_t handle)
{
    if (!handle->is_etm_stop) {
        i2s_hal_rx_stop(&(handle->controller->hal));
    }
#if SOC_GDMA_SUPPORTED
#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (I2S_CHANNEL_RX_RECOMB_ENABLED(handle)) {
        i2s_recomb_stop_dma(handle);
    } else
#endif
        if (handle->dma.dma_chan) {
            gdma_stop(handle->dma.dma_chan);
        }
#else
    i2s_hal_rx_stop_link(&(handle->controller->hal));
    i2s_hal_rx_disable_intr(&(handle->controller->hal));
    i2s_hal_rx_disable_dma(&(handle->controller->hal));
    esp_intr_disable(handle->dma.dma_chan);
#endif
}

static esp_err_t i2s_destroy_controller_obj(i2s_controller_t **i2s_obj)
{
    I2S_NULL_POINTER_CHECK(TAG, i2s_obj);
    I2S_NULL_POINTER_CHECK(TAG, *i2s_obj);
    ESP_RETURN_ON_FALSE(!(*i2s_obj)->rx_chan && !(*i2s_obj)->tx_chan,
                        ESP_ERR_INVALID_STATE, TAG,
                        "there still have channels under this i2s controller");
    int id = (*i2s_obj)->id;
#if CONFIG_IDF_TARGET_ESP32
    if ((*i2s_obj)->mclk_out_hdl) {
        esp_clock_output_stop((*i2s_obj)->mclk_out_hdl);
    }
#endif
#if SOC_I2S_HW_VERSION_1
    i2s_ll_enable_dma((*i2s_obj)->hal.dev, false);
#endif
#if I2S_USE_RETENTION_LINK
    if ((*i2s_obj)->slp_retention_mod) {
        if ((*i2s_obj)->retention_link_created) {
            sleep_retention_module_detach((*i2s_obj)->slp_retention_mod);
            sleep_retention_module_free((*i2s_obj)->slp_retention_mod);
        }
        sleep_retention_module_deinit((*i2s_obj)->slp_retention_mod);
    }
#endif  // I2S_USE_RETENTION_LINK
#if SOC_I2S_SUPPORTS_APLL
    if (i2s_apll_release_controller(*i2s_obj) != ESP_OK) {
        ESP_LOGE(TAG, "failed to release APLL state while destroying I2S controller");
    }
#endif
    vSemaphoreDeleteWithCaps((*i2s_obj)->mutex);
    free(*i2s_obj);
    *i2s_obj = NULL;
    return i2s_platform_release_occupation(I2S_CTLR_HP, id);
}

/**
 * @brief Acquire i2s controller object
 *
 * @param id        i2s port id
 * @param search_reverse   reverse the sequence of port acquirement
 *                  set false to acquire from I2S_NUM_0 first
 *                  set true to acquire from I2S_LL_GET(INST_NUM) - 1 first
 * @return
 *      - pointer of acquired i2s controller object
 */
static i2s_controller_t *i2s_acquire_controller_obj(int id)
{
    if (id < 0 || id >= I2S_LL_GET(INST_NUM)) {
        return NULL;
    }
    /* pre-alloc controller object */
    i2s_controller_t *pre_alloc = (i2s_controller_t *)heap_caps_calloc(1, sizeof(i2s_controller_t), I2S_MEM_ALLOC_CAPS);
    if (pre_alloc == NULL) {
        return NULL;
    }
    pre_alloc->mutex = xSemaphoreCreateMutexWithCaps(I2S_MEM_ALLOC_CAPS);
    if (pre_alloc->mutex == NULL) {
        free(pre_alloc);
        return NULL;
    }
    pre_alloc->id = id;
    i2s_hal_init(&pre_alloc->hal, id);
    pre_alloc->full_duplex = false;
    pre_alloc->tx_chan = NULL;
    pre_alloc->rx_chan = NULL;
    pre_alloc->mclk = I2S_GPIO_UNUSED;

    i2s_controller_t *i2s_obj = NULL;
    /* Try to occupy this i2s controller */
    if (i2s_platform_acquire_occupation(I2S_CTLR_HP, id, "i2s_driver") == ESP_OK) {
        portENTER_CRITICAL(&g_i2s.spinlock);
        i2s_obj = pre_alloc;
        g_i2s.controller[id] = i2s_obj;
        portEXIT_CRITICAL(&g_i2s.spinlock);
#if I2S_LL_GET(ADC_DAC_CAPABLE)
        if (id == I2S_NUM_0) {
            adc_ll_digi_set_data_source(0);
        }
#endif

#if I2S_USE_RETENTION_LINK
        sleep_retention_module_t module = i2s_reg_retention_info[id].retention_module;
        sleep_retention_module_init_param_t init_param = {
            .cbs = {
                .create = {
                    .handle = s_i2s_create_sleep_retention_link_cb,
                    .arg = i2s_obj,
                },
            },
            .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
            .depends = RETENTION_MODULE_BITMAP_INIT(CLOCK_SYSTEM)
        };
        if (sleep_retention_module_init(module, &init_param) == ESP_OK) {
            i2s_obj->slp_retention_mod = module;
        } else {
            // even the sleep retention module init failed, I2S driver should still work, so just warning here
            ESP_LOGW(TAG, "init sleep retention failed for I2S%d, power domain may be turned off during sleep", id);
        }
#endif  // I2S_USE_RETENTION_LINK
    } else {
        vSemaphoreDeleteWithCaps(pre_alloc->mutex);
        free(pre_alloc);
        portENTER_CRITICAL(&g_i2s.spinlock);
        if (g_i2s.controller[id]) {
            i2s_obj = g_i2s.controller[id];
        }
        portEXIT_CRITICAL(&g_i2s.spinlock);
        if (i2s_obj == NULL) {
            ESP_LOGE(TAG, "i2s%d might be occupied by other component", id);
        }
    }

    return i2s_obj;
}

static inline bool i2s_take_available_channel(i2s_controller_t *i2s_obj, int id, uint8_t chan_search_mask)
{
    bool is_available = false;

    portENTER_CRITICAL(&g_i2s.spinlock);
    if (g_i2s.controller[id] == i2s_obj && !(chan_search_mask & i2s_obj->chan_occupancy)) {
        i2s_obj->chan_occupancy |= chan_search_mask;
        is_available = true;
    }
    portEXIT_CRITICAL(&g_i2s.spinlock);
    return is_available;
}

esp_err_t i2s_channel_alloc_data_sync(i2s_chan_handle_t handle, uint32_t desc_num)
{
    esp_err_t ret = ESP_OK;
    handle->msg_queue = xQueueCreateWithCaps(desc_num - 1, sizeof(uint8_t *), I2S_MEM_ALLOC_CAPS);
    ESP_GOTO_ON_FALSE(handle->msg_queue, ESP_ERR_NO_MEM, err, TAG, "No memory for message queue");
    handle->binary = xSemaphoreCreateBinaryWithCaps(I2S_MEM_ALLOC_CAPS);
    ESP_GOTO_ON_FALSE(handle->binary, ESP_ERR_NO_MEM, err, TAG, "No memory for binary semaphore");
    return ESP_OK;
err:
    if (handle->msg_queue) {
        vQueueDeleteWithCaps(handle->msg_queue);
        handle->msg_queue = NULL;
    }
    if (handle->binary) {
        vSemaphoreDeleteWithCaps(handle->binary);
        handle->binary = NULL;
    }
    return ret;
}

void i2s_channel_free_data_resources(i2s_chan_handle_t handle)
{
    if (!handle) {
        return;
    }
#if SOC_GDMA_SUPPORTED
    if (handle->dma.dma_chan && handle->dma.connected) {
        gdma_disconnect(handle->dma.dma_chan);
        handle->dma.connected = false;
    }
#endif
    if (handle->dma.bufs || handle->dma.dma_link) {
        i2s_free_dma_resources(handle);
    }
    if (handle->msg_queue) {
        vQueueDeleteWithCaps(handle->msg_queue);
        handle->msg_queue = NULL;
    }
    if (handle->binary) {
        vSemaphoreDeleteWithCaps(handle->binary);
        handle->binary = NULL;
    }
    if (handle->dma.dma_chan) {
#if SOC_GDMA_SUPPORTED
        gdma_del_channel(handle->dma.dma_chan);
#else
        esp_intr_free(handle->dma.dma_chan);
#endif
        handle->dma.dma_chan = NULL;
    }
    memset(&handle->callbacks, 0, sizeof(handle->callbacks));
    handle->user_data = NULL;
}

static esp_err_t i2s_register_channel(i2s_controller_t *i2s_obj, i2s_dir_t dir, uint32_t desc_num, bool use_dma)
{
    I2S_NULL_POINTER_CHECK(TAG, i2s_obj);

    esp_err_t ret = ESP_OK;

    i2s_chan_handle_t new_chan = (i2s_chan_handle_t)heap_caps_calloc(1, sizeof(struct i2s_channel_obj_t), I2S_MEM_ALLOC_CAPS);
    ESP_RETURN_ON_FALSE(new_chan, ESP_ERR_NO_MEM, TAG, "No memory for new channel");
    new_chan->mode = I2S_COMM_MODE_NONE;
    new_chan->role = I2S_ROLE_MASTER; // Set default role to master
    new_chan->dir = dir;
    new_chan->state = I2S_CHAN_STATE_REGISTER;
    new_chan->mode_info = NULL;
    new_chan->controller = i2s_obj;
#if CONFIG_PM_ENABLE
    new_chan->pm_lock = NULL; // Init in i2s_set_clock according to clock source
#endif
    /* The message queue is only used to hand DMA buffer descriptors between the DMA ISR and
     * read/write/preload tasks. The binary semaphore is only used to block read/write while the
     * channel is disabled. Both are omitted when the data path does not use memory DMA, to save heap. */
    if (use_dma) {
        ESP_GOTO_ON_ERROR(i2s_channel_alloc_data_sync(new_chan, desc_num), err, TAG, "allocate data sync primitives failed");
    }

    new_chan->callbacks.on_recv = NULL;
    new_chan->callbacks.on_recv_q_ovf = NULL;
    new_chan->callbacks.on_sent = NULL;
    new_chan->callbacks.on_send_q_ovf = NULL;
    new_chan->dma.buf_alignment = 4;
    new_chan->dma.rw_pos = 0;
    new_chan->dma.curr_ptr = NULL;
    new_chan->start = NULL;
    new_chan->stop = NULL;
    new_chan->reserve_gpio_mask = 0;
#if SOC_I2S_SUPPORTS_RX_RECOMB
    new_chan->recomb_id = -1;
#endif

    if (dir == I2S_DIR_TX) {
        ESP_GOTO_ON_FALSE(!i2s_obj->tx_chan, ESP_ERR_INVALID_STATE, err, TAG,
                          "TX channel is already registered");
        i2s_obj->tx_chan = new_chan;

    } else {
        ESP_GOTO_ON_FALSE(!i2s_obj->rx_chan, ESP_ERR_INVALID_STATE, err, TAG,
                          "RX channel is already registered");
        i2s_obj->rx_chan = new_chan;
    }
    return ret;
err:
    if (new_chan->msg_queue) {
        vQueueDeleteWithCaps(new_chan->msg_queue);
    }
    if (new_chan->binary) {
        vSemaphoreDeleteWithCaps(new_chan->binary);
    }
    free(new_chan);

    return ret;
}

#if SOC_I2S_HW_VERSION_1
/* Move an uninitialized AUTO channel away from an incompatible HW v1 peer. */
esp_err_t i2s_channel_change_port(i2s_chan_handle_t handle, int id, i2s_controller_t **locked_controller)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, locked_controller);
    ESP_RETURN_ON_FALSE(id >= 0 && id < I2S_LL_GET(INST_NUM), ESP_ERR_INVALID_ARG, TAG, "invalid I2S port id");
    if (id == handle->controller->id) {
        return ESP_OK;
    }
    i2s_controller_t *old_i2s_obj = handle->controller;
    ESP_RETURN_ON_FALSE(*locked_controller == old_i2s_obj, ESP_ERR_INVALID_STATE, TAG,
                        "source controller is not locked");
    i2s_controller_t *i2s_obj = i2s_acquire_controller_obj(id);
    if (!i2s_obj || !i2s_take_available_channel(i2s_obj, id, handle->dir)) {
        return ESP_ERR_NOT_FOUND;
    }

    /* Keep the source controller locked while waiting for the target controller.
     * This pins the handle and blocks deletion throughout the binding transaction.
     * A migration target has the requested direction reserved, so it cannot
     * simultaneously be the source of a reverse migration and form a
     * controller-lock cycle. */
    xSemaphoreTake(i2s_obj->mutex, portMAX_DELAY);

    esp_err_t ret = ESP_OK;
    bool destroy_target = false;
    portENTER_CRITICAL(&g_i2s.spinlock);
    bool old_binding_valid = handle->controller == old_i2s_obj &&
                             ((handle->dir == I2S_DIR_TX && old_i2s_obj->tx_chan == handle) ||
                              (handle->dir == I2S_DIR_RX && old_i2s_obj->rx_chan == handle));
    bool target_available = (handle->dir == I2S_DIR_TX && !i2s_obj->tx_chan) ||
                            (handle->dir == I2S_DIR_RX && !i2s_obj->rx_chan);
    if (!old_binding_valid || !target_available || old_i2s_obj->full_duplex) {
        i2s_obj->chan_occupancy &= ~(uint32_t)handle->dir;
        ret = ESP_ERR_NOT_FOUND;
    } else if (handle->dir == I2S_DIR_TX) {
        i2s_obj->tx_chan = handle;
        i2s_obj->chan_occupancy |= I2S_DIR_TX;
        old_i2s_obj->tx_chan = NULL;
        old_i2s_obj->chan_occupancy &= ~I2S_DIR_TX;
    } else {
        i2s_obj->rx_chan = handle;
        i2s_obj->chan_occupancy |= I2S_DIR_RX;
        old_i2s_obj->rx_chan = NULL;
        old_i2s_obj->chan_occupancy &= ~I2S_DIR_RX;
    }
    if (ret == ESP_OK) {
        handle->controller = i2s_obj;
    } else if (i2s_obj->chan_occupancy == 0 && !i2s_obj->tx_chan && !i2s_obj->rx_chan) {
        g_i2s.controller[id] = NULL;
        destroy_target = true;
    }
    portEXIT_CRITICAL(&g_i2s.spinlock);
    if (ret == ESP_OK) {
        xSemaphoreGive(old_i2s_obj->mutex);
        *locked_controller = i2s_obj;
    } else {
        xSemaphoreGive(i2s_obj->mutex);
    }
    if (destroy_target) {
        i2s_destroy_controller_obj(&i2s_obj);
    }

    return ret;
}
#endif

#ifndef __cplusplus
/* To make sure the i2s_event_callbacks_t is same size as i2s_event_callbacks_internal_t */
_Static_assert(sizeof(i2s_event_callbacks_t) == sizeof(i2s_event_callbacks_internal_t), "Invalid size of i2s_event_callbacks_t structure");
#endif

esp_err_t i2s_channel_register_event_callback(i2s_chan_handle_t handle, const i2s_event_callbacks_t *callbacks, void *user_data)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, callbacks);

    /* DMA event callbacks are dispatched from the DMA ISR, only available on the DMA memory data path */
    bool dma_cb_supported = I2S_CHANNEL_USES_DMA(handle);
    bool has_dma_event_cb = callbacks->on_recv || callbacks->on_recv_q_ovf ||
                            callbacks->on_sent || callbacks->on_send_q_ovf;
    ESP_RETURN_ON_FALSE(!has_dma_event_cb || dma_cb_supported, ESP_ERR_NOT_SUPPORTED, TAG,
                        "DMA event callbacks require the DMA memory data path on this channel");
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    /* TX FIFO sync callback is dispatched from the I2S peripheral ISR, available on any TX channel regardless of the data path */
    bool sync_cb_supported = (handle->dir == I2S_DIR_TX);
    ESP_RETURN_ON_FALSE(!callbacks->on_tx_sync_evt || sync_cb_supported, ESP_ERR_NOT_SUPPORTED, TAG,
                        "TX FIFO sync callback requires a TX channel");
    bool sync_only_update = sync_cb_supported && !has_dma_event_cb;
    bool cb_supported = dma_cb_supported || sync_cb_supported;
#else
    bool sync_only_update = false;
    bool cb_supported = dma_cb_supported;
#endif
    ESP_RETURN_ON_FALSE(cb_supported, ESP_ERR_NOT_SUPPORTED, TAG,
                        "event callbacks are not supported on this channel");
#if CONFIG_I2S_ISR_IRAM_SAFE
    if (callbacks->on_recv) {
        ESP_RETURN_ON_FALSE(esp_ptr_in_iram(callbacks->on_recv), ESP_ERR_INVALID_ARG, TAG, "on_recv callback not in IRAM");
    }
    if (callbacks->on_recv_q_ovf) {
        ESP_RETURN_ON_FALSE(esp_ptr_in_iram(callbacks->on_recv_q_ovf), ESP_ERR_INVALID_ARG, TAG, "on_recv_q_ovf callback not in IRAM");
    }
    if (callbacks->on_sent) {
        ESP_RETURN_ON_FALSE(esp_ptr_in_iram(callbacks->on_sent), ESP_ERR_INVALID_ARG, TAG, "on_sent callback not in IRAM");
    }
    if (callbacks->on_send_q_ovf) {
        ESP_RETURN_ON_FALSE(esp_ptr_in_iram(callbacks->on_send_q_ovf), ESP_ERR_INVALID_ARG, TAG, "on_send_q_ovf callback not in IRAM");
    }
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    if (callbacks->on_tx_sync_evt) {
        ESP_RETURN_ON_FALSE(esp_ptr_in_iram(callbacks->on_tx_sync_evt), ESP_ERR_INVALID_ARG, TAG, "sync callback not in IRAM");
    }
#endif
    if (user_data) {
        ESP_RETURN_ON_FALSE(esp_ptr_internal(user_data), ESP_ERR_INVALID_ARG, TAG, "user context not in internal RAM");
    }

#endif

    esp_err_t ret = ESP_OK;
#if CONFIG_I2S_ISR_IRAM_SAFE
    if (handle->dma.buffer_in_psram && (callbacks->on_recv || callbacks->on_sent)) {
        ESP_LOGW(TAG, "DMA buffers are in PSRAM; callbacks must not access them while the cache is disabled");
    }
#endif
    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    i2s_chan_handle_t owner = i2s_recomb_get_owner(handle);
    bool update_dma_cbs = dma_cb_supported && !(sync_only_update && owner->state == I2S_CHAN_STATE_RUNNING);
    bool dma_cbs_can_update = owner->state == I2S_CHAN_STATE_REGISTER ||
                              owner->state == I2S_CHAN_STATE_READY;
    ESP_GOTO_ON_FALSE(!update_dma_cbs || dma_cbs_can_update,
                      ESP_ERR_INVALID_STATE, err, TAG,
                      "DMA event callbacks can't be changed while the channel is running or stopping");
    if (update_dma_cbs) {
        handle->callbacks.on_recv = callbacks->on_recv;
        handle->callbacks.on_recv_q_ovf = callbacks->on_recv_q_ovf;
        handle->callbacks.on_sent = callbacks->on_sent;
        handle->callbacks.on_send_q_ovf = callbacks->on_send_q_ovf;
        handle->user_data = user_data;
    }
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    if (sync_cb_supported) {
        s_i2s_channel_update_tx_sync_callback(handle, callbacks->on_tx_sync_evt, user_data);
    }
#endif
err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

uint32_t i2s_get_buf_size(i2s_chan_handle_t handle, uint32_t data_bit_width, uint32_t dma_frame_num)
{
    uint32_t active_chan = handle->active_slot;
#if CONFIG_IDF_TARGET_ESP32
    uint32_t bytes_per_sample = ((data_bit_width + 15) / 16) * 2;
#else
    uint32_t bytes_per_sample = (data_bit_width + 7) / 8;
#endif  // CONFIG_IDF_TARGET_ESP32
    uint32_t bytes_per_frame = bytes_per_sample * active_chan;
    if (bytes_per_frame == 0) {
        return 0;
    }
    size_t alignment = handle->dma.buf_alignment;
    uint32_t max_buf_size = I2S_DMA_BUFFER_MAX_SIZE & ~(alignment - 1);
    uint32_t aligned_frame_num = dma_frame_num;
    uint32_t bufsize = aligned_frame_num * bytes_per_frame;
    /* Prefer rounding the frame count up. If that would exceed one descriptor, round it down instead. */
    while (bufsize <= max_buf_size && bufsize % alignment != 0) {
        aligned_frame_num++;
        bufsize = aligned_frame_num * bytes_per_frame;
    }
    if (bufsize > max_buf_size) {
        aligned_frame_num = dma_frame_num < max_buf_size / bytes_per_frame ?
                            dma_frame_num : max_buf_size / bytes_per_frame;
        bufsize = aligned_frame_num * bytes_per_frame;
        while (aligned_frame_num > 0 && bufsize % alignment != 0) {
            aligned_frame_num--;
            bufsize = aligned_frame_num * bytes_per_frame;
        }
    }
    if (bufsize / bytes_per_frame != dma_frame_num) {
        ESP_LOGW(TAG, "dma frame num is adjusted to %"PRIu32" to align the dma buffer with %zu"
                 ", bufsize = %"PRIu32, bufsize / bytes_per_frame, alignment, bufsize);
    }
    return bufsize;
}

static void i2s_free_dma_buffers_impl(i2s_dma_t *dma)
{
    if (dma->bufs) {
        for (int i = 0; i < dma->desc_num; i++) {
            if (dma->bufs[i]) {
                free(dma->bufs[i]);
                dma->bufs[i] = NULL;
            }
        }
        free(dma->bufs);
        dma->bufs = NULL;
    }
}

static esp_err_t i2s_alloc_dma_buffers_impl(i2s_dma_t *dma, uint32_t bufsize)
{
    uint32_t num = dma->desc_num;
    dma->bufs = (uint8_t **)heap_caps_calloc(num, sizeof(uint8_t *), I2S_MEM_ALLOC_CAPS);
    ESP_RETURN_ON_FALSE(dma->bufs, ESP_ERR_NO_MEM, TAG, "create I2S DMA buffer array failed");
    for (int i = 0; i < num; i++) {
        dma->bufs[i] = (uint8_t *)i2s_dma_calloc(dma, 1, bufsize * sizeof(uint8_t));
        if (!dma->bufs[i]) {
            i2s_free_dma_buffers_impl(dma);
            ESP_LOGE(TAG, "allocate DMA buffer failed");
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

static esp_err_t i2s_mount_dma_link_impl(i2s_dma_t *dma, uint32_t bufsize)
{
    esp_err_t ret = ESP_OK;
    uint32_t num = dma->desc_num;
    gdma_link_list_config_t link_config = {
        .num_items = num,
        .item_alignment = 4,
    };
    ESP_RETURN_ON_ERROR(gdma_new_link_list(&link_config, &dma->dma_link), TAG, "create I2S DMA link failed");

    for (int i = 0; i < num; i++) {
        size_t buffer_alignment = 4;
#if SOC_GDMA_SUPPORTED
        buffer_alignment = gdma_get_buffer_alignment_constraint(dma->dma_chan, dma->bufs[i]);
#endif
        gdma_buffer_mount_config_t mount_config = {
            .buffer = dma->bufs[i],
            .buffer_alignment = buffer_alignment,
            .length = bufsize,
            .flags = {
                .mark_eof = true,
                .mark_final = (i == num - 1) ? GDMA_FINAL_LINK_TO_HEAD : GDMA_FINAL_LINK_TO_DEFAULT,
            },
        };
        ESP_GOTO_ON_ERROR(gdma_link_mount_buffers(dma->dma_link, i, &mount_config, 1, NULL),
                          err, TAG, "mount I2S DMA buffer failed");
        ESP_LOGV(TAG, "link item addr: %8p\tbuffer addr:%8p",
                 (void *)gdma_link_get_item_addr(dma->dma_link, i), dma->bufs[i]);
    }
    dma->link_index = 0;
    return ESP_OK;

err:
    if (dma->dma_link) {
        gdma_del_link_list(dma->dma_link);
        dma->dma_link = NULL;
    }
    return ret;
}

void i2s_reset_dma_state(i2s_chan_handle_t handle)
{
    if (!handle) {
        return;
    }
    if (handle->msg_queue) {
        xQueueReset(handle->msg_queue);
    }
    handle->dma.curr_ptr = NULL;
    handle->dma.rw_pos = 0;
}

void i2s_dma_release_buffers(i2s_dma_t *dma)
{
    if (!dma) {
        return;
    }
    if (dma->dma_link) {
        gdma_del_link_list(dma->dma_link);
        dma->dma_link = NULL;
        dma->link_index = 0;
    }
    i2s_free_dma_buffers_impl(dma);
    dma->buf_size = 0;
    dma->curr_ptr = NULL;
    dma->rw_pos = 0;
}

esp_err_t i2s_dma_setup_buffers(i2s_dma_t *dma, uint32_t bufsize)
{
    I2S_NULL_POINTER_CHECK(TAG, dma);
    esp_err_t ret = ESP_OK;
    size_t alignment = dma->buf_alignment;
    uint32_t max_buf_size = I2S_DMA_BUFFER_MAX_SIZE & ~(alignment - 1);
    ESP_RETURN_ON_FALSE(bufsize > 0 && bufsize <= max_buf_size && bufsize % alignment == 0,
                        ESP_ERR_INVALID_ARG, TAG,
                        "dma buffer must be aligned to %zu and no bigger than %"PRIu32, alignment, max_buf_size);
    dma->buf_size = bufsize;

    ESP_GOTO_ON_ERROR(i2s_alloc_dma_buffers_impl(dma, bufsize), err, TAG, "allocate I2S DMA buffers failed");
#if SOC_GDMA_SUPPORTED
    /* The initial link mount is deferred until the DMA channel has been configured. */
    if (dma->dma_chan) {
        ESP_GOTO_ON_ERROR(i2s_mount_dma_link_impl(dma, bufsize), err, TAG, "mount I2S DMA link failed");
    }
#else
    ESP_GOTO_ON_ERROR(i2s_mount_dma_link_impl(dma, bufsize), err, TAG, "mount I2S DMA link failed");
#endif
    return ESP_OK;
err:
    i2s_dma_release_buffers(dma);
    return ret;
}

esp_err_t i2s_free_dma_resources(i2s_chan_handle_t handle)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    i2s_dma_release_buffers(&handle->dma);
    i2s_reset_dma_state(handle);
    return ESP_OK;
}

esp_err_t i2s_alloc_dma_resources(i2s_chan_handle_t handle, uint32_t bufsize)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    ESP_RETURN_ON_ERROR(i2s_dma_setup_buffers(&handle->dma, bufsize), TAG, "setup I2S DMA buffers failed");
    if (handle->dir == I2S_DIR_RX) {
        i2s_ll_rx_set_eof_num(handle->controller->hal.dev, bufsize);
    }
    ESP_LOGD(TAG, "DMA malloc info: dma_desc_num = %"PRIu32", dma_desc_buf_size = dma_frame_num * slot_num * data_bit_width = %"PRIu32,
             handle->dma.desc_num, bufsize);
    return ESP_OK;
}

/* Acquire the target source before resolving its frequency and programming channel dividers. */
esp_err_t i2s_clock_src_acquire(i2s_chan_handle_t handle, i2s_clock_src_t clk_src,
                                bool clk_src_adjustable, i2s_clock_src_transaction_t *transaction)
{
    ESP_RETURN_ON_FALSE(handle && transaction, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    *transaction = (i2s_clock_src_transaction_t) {};
#ifdef I2S_LL_DEFAULT_CLK_SRC
    if (clk_src == I2S_CLK_SRC_DEFAULT) {
        clk_src = I2S_LL_DEFAULT_CLK_SRC;
    }
#endif
    transaction->clk_src = clk_src;

    bool reuse_source = false;
    const esp_clk_tree_src_config_t *resource_config = NULL;
#if SOC_I2S_SUPPORTS_APLL
    esp_clk_tree_src_config_t apll_resource_config = {
        .flags.adjustable = clk_src_adjustable,
    };
    if (clk_src == I2S_CLK_SRC_APLL) {
        bool controller_managed = clk_src_adjustable && i2s_apll_is_controller_managed(handle);
        if (controller_managed) {
            return i2s_apll_controller_operation_begin(handle, &transaction->apll);
        }
        reuse_source = handle->state != I2S_CHAN_STATE_REGISTER &&
                       handle->clk_src == I2S_CLK_SRC_APLL;
        resource_config = &apll_resource_config;
    }
#endif

    if (!reuse_source) {
        ESP_RETURN_ON_ERROR(esp_clk_tree_acquire_src((soc_module_clk_t)clk_src, resource_config),
                            TAG, "clock source acquire failed");
        transaction->source_acquired = true;
    }
    return ESP_OK;
}

#if CONFIG_PM_ENABLE
esp_pm_lock_type_t i2s_select_pm_lock_type(bool dma_buf_in_psram, i2s_clock_src_t clk_src)
{
    if (dma_buf_in_psram) {
        /* Keep the CPU at its maximum frequency to ensure PSRAM availability and
         * sufficient DMA bandwidth during DFS. */
        return ESP_PM_CPU_FREQ_MAX;
    }
#ifdef I2S_LL_DEFAULT_CLK_SRC
    if (clk_src == I2S_CLK_SRC_DEFAULT) {
        clk_src = I2S_LL_DEFAULT_CLK_SRC;
    }
#endif
    return i2s_clk_src_select_pm_lock(clk_src);
}
#endif

/* Dispatch source-frequency resolution and APLL policy for a prepared clock transaction. */
esp_err_t i2s_resolve_source_clk_freq(i2s_chan_handle_t handle, i2s_clock_src_t clk_src,
                                      bool clk_src_adjustable, uint32_t mclk_freq_hz,
                                      i2s_clock_src_transaction_t *transaction, uint32_t *clk_freq_hz)
{
    ESP_RETURN_ON_FALSE(handle && transaction && clk_freq_hz,
                        ESP_ERR_INVALID_ARG, TAG, "invalid argument");
#if SOC_I2S_SUPPORTS_APLL
    if (clk_src == I2S_CLK_SRC_APLL) {
        return i2s_apll_resolve_freq(handle, clk_src_adjustable, mclk_freq_hz,
                                     &transaction->apll, clk_freq_hz);
    }
#else
    (void)clk_src_adjustable;
#endif
#ifdef I2S_LL_DEFAULT_CLK_SRC
    if (clk_src == I2S_CLK_SRC_DEFAULT) {
        clk_src = I2S_LL_DEFAULT_CLK_SRC;
    }
#endif
    esp_clk_tree_src_get_freq_hz(clk_src, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, clk_freq_hz);
    ESP_RETURN_ON_FALSE(*clk_freq_hz, ESP_ERR_INVALID_STATE, TAG, "clock source has no configured frequency");
    return ESP_OK;
}

/* Commit APLL metadata and retain the acquired source as channel ownership. */
void i2s_clock_src_commit(i2s_chan_handle_t handle, i2s_clock_src_transaction_t *transaction)
{
    (void)handle;
#if SOC_I2S_SUPPORTS_APLL
    i2s_apll_operation_commit(handle, &transaction->apll);
#endif
    *transaction = (i2s_clock_src_transaction_t) {};
}

/* Roll back APLL metadata and release the source acquired by a failed transaction. */
esp_err_t i2s_clock_src_abort(i2s_chan_handle_t handle, i2s_clock_src_transaction_t *transaction)
{
    ESP_RETURN_ON_FALSE(handle && transaction, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
#if SOC_I2S_SUPPORTS_APLL
    i2s_apll_operation_abort(handle, &transaction->apll);
#endif
    esp_err_t ret = ESP_OK;
    if (transaction->source_acquired) {
        ret = esp_clk_tree_release_src((soc_module_clk_t)transaction->clk_src);
    }
    *transaction = (i2s_clock_src_transaction_t) {};
    return ret;
}

esp_err_t i2s_channel_release_clk_src(i2s_chan_handle_t handle, i2s_clock_src_t clk_src, bool apll_adjustable)
{
#ifdef I2S_LL_DEFAULT_CLK_SRC
    if (clk_src == I2S_CLK_SRC_DEFAULT) {
        clk_src = I2S_LL_DEFAULT_CLK_SRC;
    }
#endif
#if SOC_I2S_SUPPORTS_APLL
    if (clk_src == I2S_CLK_SRC_APLL && apll_adjustable && i2s_apll_is_controller_managed(handle)) {
        return i2s_apll_remove_logical_user(handle);
    }
#else
    (void)handle;
    (void)apll_adjustable;
#endif
    return esp_clk_tree_release_src((soc_module_clk_t)clk_src);
}

/* Every clock configuration acquires a non-APLL source again, while APLL keeps its existing ownership. */
esp_err_t i2s_channel_release_replaced_clk_src(i2s_chan_handle_t handle, i2s_clock_src_t old_clk_src, bool old_apll_adjustable)
{
#if SOC_I2S_SUPPORTS_APLL
    if (old_clk_src == I2S_CLK_SRC_APLL) {
        if (handle->clk_src == I2S_CLK_SRC_APLL) {
            return ESP_OK;
        }
        esp_err_t ret = i2s_channel_release_clk_src(handle, old_clk_src, old_apll_adjustable);
        if (ret == ESP_OK) {
            handle->apll_adjustable = false;
        }
        return ret;
    }
#endif
    return i2s_channel_release_clk_src(handle, old_clk_src, old_apll_adjustable);
}

#if SOC_GDMA_SUPPORTED
static bool i2s_dma_rx_callback(gdma_channel_handle_t dma_chan, gdma_event_data_t *event_data, void *user_data)
{
    i2s_chan_handle_t handle = (i2s_chan_handle_t)user_data;
    BaseType_t need_yield1 = 0;
    BaseType_t need_yield2 = 0;
    BaseType_t user_need_yield = 0;
    uint32_t dummy;
    uint32_t finish_index = handle->dma.link_index;
    void *finish_buf = gdma_link_get_buffer(handle->dma.dma_link, finish_index);

    (void)dma_chan;
    (void)event_data;
    handle->dma.link_index = (finish_index + 1) % handle->dma.desc_num;
    i2s_dma_buf_sync(&handle->dma, finish_buf, handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    i2s_event_data_t evt = {
        .dma_buf = finish_buf,
        .size = handle->dma.buf_size,
    };
    if (handle->callbacks.on_recv) {
        user_need_yield |= handle->callbacks.on_recv(handle, &evt, handle->user_data);
    }
    if (xQueueIsQueueFullFromISR(handle->msg_queue)) {
        xQueueReceiveFromISR(handle->msg_queue, &dummy, &need_yield1);
        if (handle->callbacks.on_recv_q_ovf) {
            user_need_yield |= handle->callbacks.on_recv_q_ovf(handle, &evt, handle->user_data);
        }
    }
    xQueueSendFromISR(handle->msg_queue, &finish_buf, &need_yield2);

    return need_yield1 | need_yield2 | user_need_yield;
}

static bool i2s_dma_tx_callback(gdma_channel_handle_t dma_chan, gdma_event_data_t *event_data, void *user_data)
{
    i2s_chan_handle_t handle = (i2s_chan_handle_t)user_data;
    BaseType_t need_yield1 = 0;
    BaseType_t need_yield2 = 0;
    BaseType_t user_need_yield = 0;
    uint32_t dummy;
    uint32_t finish_index = handle->dma.link_index;
    void *curr_buf = gdma_link_get_buffer(handle->dma.dma_link, finish_index);

    (void)dma_chan;
    (void)event_data;
    handle->dma.link_index = (finish_index + 1) % handle->dma.desc_num;
    i2s_event_data_t evt = {
        .dma_buf = curr_buf,
        .size = handle->dma.buf_size,
    };
    if (handle->dma.auto_clear_before_cb) {
        memset(curr_buf, 0, handle->dma.buf_size);
    }
    if (handle->callbacks.on_sent) {
        user_need_yield |= handle->callbacks.on_sent(handle, &evt, handle->user_data);
    }
    /* Sync buffer after the callback in case users update the buffer in the callback */
    if (handle->dma.auto_clear_before_cb || handle->callbacks.on_sent) {
        i2s_dma_buf_sync(&handle->dma, curr_buf, handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    }
    if (xQueueIsQueueFullFromISR(handle->msg_queue)) {
        xQueueReceiveFromISR(handle->msg_queue, &dummy, &need_yield1);
        if (handle->callbacks.on_send_q_ovf) {
            evt.dma_buf = NULL;
            user_need_yield |= handle->callbacks.on_send_q_ovf(handle, &evt, handle->user_data);
        }
    }
    if (handle->dma.auto_clear_after_cb) {
        memset(curr_buf, 0, handle->dma.buf_size);
        i2s_dma_buf_sync(&handle->dma, curr_buf, handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    }
    xQueueSendFromISR(handle->msg_queue, &curr_buf, &need_yield2);

    return need_yield1 | need_yield2 | user_need_yield;
}

#else

static void i2s_dma_rx_callback(void *arg)
{
    BaseType_t need_yield1 = 0;
    BaseType_t need_yield2 = 0;
    BaseType_t user_need_yield = 0;
    i2s_event_data_t evt;
    i2s_chan_handle_t handle = (i2s_chan_handle_t)arg;
    uint32_t dummy;

    /* Each shared handler clears only its own events, so the other direction stays pending for the dispatcher. */
    uint32_t status = i2s_hal_get_intr_status(&(handle->controller->hal)) & I2S_LL_RX_EVENT_MASK;
    i2s_hal_clear_intr_status(&(handle->controller->hal), status);
    if (!status) {
        return;
    }

    if (handle && (status & I2S_LL_EVENT_RX_EOF)) {
        uint32_t finish_index = handle->dma.link_index;
        void *finish_buf = gdma_link_get_buffer(handle->dma.dma_link, finish_index);
        handle->dma.link_index = (finish_index + 1) % handle->dma.desc_num;
        i2s_dma_buf_sync(&handle->dma, finish_buf, handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
        evt.dma_buf = finish_buf;
        evt.size = handle->dma.buf_size;
        if (handle->callbacks.on_recv) {
            user_need_yield |= handle->callbacks.on_recv(handle, &evt, handle->user_data);
        }
        if (xQueueIsQueueFullFromISR(handle->msg_queue)) {
            xQueueReceiveFromISR(handle->msg_queue, &dummy, &need_yield1);
            if (handle->callbacks.on_recv_q_ovf) {
                evt.dma_buf = NULL;
                user_need_yield |= handle->callbacks.on_recv_q_ovf(handle, &evt, handle->user_data);
            }
        }
        xQueueSendFromISR(handle->msg_queue, &finish_buf, &need_yield2);
    }

    if (need_yield1 || need_yield2 || user_need_yield) {
        portYIELD_FROM_ISR();
    }
}

static void i2s_dma_tx_callback(void *arg)
{
    BaseType_t need_yield1 = 0;
    BaseType_t need_yield2 = 0;
    BaseType_t user_need_yield = 0;
    i2s_event_data_t evt;
    i2s_chan_handle_t handle = (i2s_chan_handle_t)arg;
    uint32_t dummy;

    /* Each shared handler clears only its own events, so the other direction stays pending for the dispatcher. */
    uint32_t status = i2s_hal_get_intr_status(&(handle->controller->hal)) & I2S_LL_TX_EVENT_MASK;
    i2s_hal_clear_intr_status(&(handle->controller->hal), status);
    if (!status) {
        return;
    }

    if (handle && (status & I2S_LL_EVENT_TX_EOF)) {
        uint32_t finish_index = handle->dma.link_index;
        void *curr_buf = gdma_link_get_buffer(handle->dma.dma_link, finish_index);
        handle->dma.link_index = (finish_index + 1) % handle->dma.desc_num;
        evt.dma_buf = curr_buf;
        evt.size = handle->dma.buf_size;
        // Auto clear the dma buffer before data sent
        if (handle->dma.auto_clear_before_cb) {
            memset(curr_buf, 0, handle->dma.buf_size);
        }
        if (handle->callbacks.on_sent) {
            user_need_yield |= handle->callbacks.on_sent(handle, &evt, handle->user_data);
        }
        /* Sync buffer after the callback in case users update the buffer in the callback */
        if (handle->dma.auto_clear_before_cb || handle->callbacks.on_sent) {
            i2s_dma_buf_sync(&handle->dma, curr_buf, handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        }
        if (xQueueIsQueueFullFromISR(handle->msg_queue)) {
            xQueueReceiveFromISR(handle->msg_queue, &dummy, &need_yield1);
            if (handle->callbacks.on_send_q_ovf) {
                user_need_yield |= handle->callbacks.on_send_q_ovf(handle, &evt, handle->user_data);
            }
        }
        // Auto clear the dma buffer after data sent
        if (handle->dma.auto_clear_after_cb) {
            memset(curr_buf, 0, handle->dma.buf_size);
            i2s_dma_buf_sync(&handle->dma, curr_buf, handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        }
        xQueueSendFromISR(handle->msg_queue, &curr_buf, &need_yield2);
    }

    if (need_yield1 || need_yield2 || user_need_yield) {
        portYIELD_FROM_ISR();
    }
}
#endif

esp_err_t i2s_prepare_dma(i2s_chan_handle_t handle)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    if (handle->dma.dma_chan) {
        return ESP_OK;
    }

#if SOC_GDMA_SUPPORTED
    esp_err_t ret = ESP_OK;
    handle->dma.buf_alignment = 4;
    gdma_channel_alloc_config_t dma_cfg = {
#if CONFIG_I2S_ISR_IRAM_SAFE
        .flags.isr_cache_safe = true,
#endif  // CONFIG_I2S_ISR_IRAM_SAFE
    };
    if (handle->dir == I2S_DIR_TX) {
        ESP_RETURN_ON_ERROR(gdma_new_ahb_channel(&dma_cfg, &handle->dma.dma_chan, NULL),
                            TAG, "register tx dma channel error");
    } else {
        ESP_RETURN_ON_ERROR(gdma_new_ahb_channel(&dma_cfg, NULL, &handle->dma.dma_chan),
                            TAG, "register rx dma channel error");
    }

    gdma_transfer_config_t transfer_cfg = {
        .max_data_burst_size = handle->dma.burst_size,
        .access_ext_mem = handle->dma.buffer_in_psram,
    };
    ESP_GOTO_ON_ERROR(gdma_config_transfer(handle->dma.dma_chan, &transfer_cfg),
                      err, TAG, "config dma transfer error");
    gdma_channel_alignment_info_t alignment_info = {};
    ESP_GOTO_ON_ERROR(gdma_get_channel_alignment_constraints(handle->dma.dma_chan, &alignment_info),
                      err, TAG, "get DMA alignment constraints failed");
    handle->dma.buf_alignment = handle->dma.buffer_in_psram ?
                                alignment_info.ext_enc_mem_alignment : alignment_info.int_mem_alignment;

    size_t cache_line_size = 0;
    esp_cache_get_alignment(handle->dma.buffer_in_psram ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL, &cache_line_size);
    handle->dma.buf_alignment = MAX(handle->dma.buf_alignment, cache_line_size);
    return ESP_OK;

err:
    gdma_del_channel(handle->dma.dma_chan);
    handle->dma.dma_chan = NULL;
    return ret;
#else  // I2S dedicated DMA (ESP32 / ESP32-S2)
    handle->dma.buf_alignment = 4;
    if (handle->dma.buffer_in_psram) {
#if I2S_LL_SUPPORT(DMA_EXT_MEM)
        i2s_ll_dma_set_ext_mem_block_size(handle->controller->hal.dev, I2S_LL_DMA_EXT_MEM_ALIGNMENT);
        if (handle->dir == I2S_DIR_TX) {
            i2s_ll_dma_tx_enable_burst(handle->controller->hal.dev, true);
        } else {
            i2s_ll_dma_rx_enable_burst(handle->controller->hal.dev, true);
        }
        handle->dma.buf_alignment = I2S_LL_DMA_EXT_MEM_ALIGNMENT;
#else  // ESP32 cannot use external memory for DMA
        return ESP_ERR_NOT_SUPPORTED;
#endif  // I2S_LL_SUPPORT(DMA_EXT_MEM)
    }

    size_t cache_line_size = 0;
    esp_cache_get_alignment(handle->dma.buffer_in_psram ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL, &cache_line_size);
    handle->dma.buf_alignment = MAX(handle->dma.buf_alignment, cache_line_size);
    return ESP_OK;
#endif  // SOC_GDMA_SUPPORTED
}

#if SOC_GDMA_SUPPORTED
/**
 * @brief   I2S DMA interrupt initialization (implemented by I2S dedicated DMA)
 * @note    I2S will use GDMA if chip supports, and the interrupt is triggered by GDMA.
 *
 * @param   handle      I2S channel handle
 * @param   intr_flag   Interrupt allocation flag
 * @return
 *      - ESP_OK                    I2S DMA interrupt initialize success
 *      - ESP_ERR_NOT_FOUND         GDMA channel not found
 *      - ESP_ERR_INVALID_ARG       Invalid arguments
 *      - ESP_ERR_INVALID_STATE     GDMA state error
 */
esp_err_t i2s_init_dma_intr(i2s_chan_handle_t handle, int intr_flag)
{
    esp_err_t ret = ESP_OK;
    int port_id = handle->controller->id;
    ESP_RETURN_ON_FALSE((port_id >= 0) && (port_id < I2S_LL_GET(INST_NUM)), ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    /* Set GDMA trigger module */
    gdma_trigger_t trig = {0};

    switch (port_id) {
#if I2S_LL_SUPPORT(GDMA_RECOMB)
    case I2S_NUM_0: {
        static const gdma_trigger_t s_i2s0_trig[] = {
            GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S0CH, 0),
            GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S0CH, 1),
            GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S0CH, 2),
            GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S0CH, 3),
        };
        int ch_idx = 0;
#if SOC_I2S_SUPPORTS_RX_RECOMB
        if (handle->recomb_id >= 0) {
            ESP_RETURN_ON_FALSE(handle->recomb_id < (int)(sizeof(s_i2s0_trig) / sizeof(s_i2s0_trig[0])),
                                ESP_ERR_INVALID_ARG, TAG, "invalid recomb DMA channel index %d", handle->recomb_id);
            ch_idx = handle->recomb_id;
        }
#endif
        trig = s_i2s0_trig[ch_idx];
        break;
    }
    case I2S_NUM_1:
        trig = GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S1CH, 0);
        break;
#else
#if I2S_LL_GET(INST_NUM) > 2
    case I2S_NUM_2:
        trig = GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S, 2);
        break;
#endif
#if I2S_LL_GET(INST_NUM) > 1
    case I2S_NUM_1:
        trig = GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S, 1);
        break;
#endif
    case I2S_NUM_0:
        trig = GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_I2S, 0);
        break;
#endif
    default:
        ESP_LOGE(TAG, "Unsupported I2S port number");
        return ESP_ERR_NOT_SUPPORTED;
    }

    ESP_RETURN_ON_ERROR(gdma_connect(handle->dma.dma_chan, trig), TAG, "connect dma channel error");

    if (handle->dir == I2S_DIR_TX) {
        gdma_tx_event_callbacks_t cb = {.on_trans_eof = i2s_dma_tx_callback};
        /* Set callback function for GDMA, the interrupt is triggered by GDMA, then the GDMA ISR will call the  callback function */
        ESP_GOTO_ON_ERROR(gdma_register_tx_event_callbacks(handle->dma.dma_chan, &cb, handle),
                          err, TAG, "Register tx callback failed");
    } else {
        gdma_rx_event_callbacks_t cb = {.on_recv_eof = i2s_dma_rx_callback};
        /* Set callback function for GDMA, the interrupt is triggered by GDMA, then the GDMA ISR will call the  callback function */
        ESP_GOTO_ON_ERROR(gdma_register_rx_event_callbacks(handle->dma.dma_chan, &cb, handle),
                          err, TAG, "Register rx callback failed");
    }
    handle->dma.connected = true;
    return ret;

err:
    gdma_disconnect(handle->dma.dma_chan);
    return ret;
}
#else
/**
 * @brief   I2S DMA interrupt initialization (implemented by I2S dedicated DMA)
 * @note    I2S will use GDMA if chip supports, and the interrupt is triggered by GDMA.
 *
 * @param   handle      I2S channel handle
 * @param   intr_flag   Interrupt allocation flag
 * @return
 *      - ESP_OK                    I2S DMA interrupt initialize success
 *      - ESP_ERR_NOT_FOUND         GDMA channel not found
 *      - ESP_ERR_INVALID_ARG       Invalid arguments
 *      - ESP_ERR_INVALID_STATE     GDMA state error
 */
esp_err_t i2s_init_dma_intr(i2s_chan_handle_t handle, int intr_flag)
{
    esp_err_t ret = ESP_OK;
    int port_id = handle->controller->id;
    ESP_RETURN_ON_FALSE((port_id >= 0) && (port_id < I2S_LL_GET(INST_NUM)), ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    intr_flag |= handle->intr_prio_flags;
    /* Initialize I2S module interrupt */
    if (handle->dir == I2S_DIR_TX) {
        ESP_RETURN_ON_ERROR(esp_intr_alloc_intrstatus(i2s_periph_signal[port_id].irq, intr_flag,
                                                      (uint32_t)i2s_ll_get_interrupt_status_reg(handle->controller->hal.dev), I2S_LL_TX_EVENT_MASK,
                                                      i2s_dma_tx_callback, handle, &handle->dma.dma_chan), TAG, "Allocate tx dma channel failed");
    } else {
        ESP_RETURN_ON_ERROR(esp_intr_alloc_intrstatus(i2s_periph_signal[port_id].irq, intr_flag,
                                                      (uint32_t)i2s_ll_get_interrupt_status_reg(handle->controller->hal.dev), I2S_LL_RX_EVENT_MASK,
                                                      i2s_dma_rx_callback, handle, &handle->dma.dma_chan), TAG, "Allocate rx dma channel failed");
    }
    /* Start DMA */
    i2s_ll_enable_dma(handle->controller->hal.dev, true);
    return ret;
}
#endif  // SOC_GDMA_SUPPORTED

static uint64_t s_i2s_get_pair_chan_gpio_mask(i2s_chan_handle_t handle)
{
    i2s_chan_handle_t peer = i2s_channel_get_peer(handle);
    return peer ? peer->reserve_gpio_mask : 0;
}

static bool s_i2s_gpio_used_by_pair_chan(i2s_chan_handle_t handle, int gpio_num)
{
    if (!handle->controller->full_duplex) {
        return false;
    }
    return !!(s_i2s_get_pair_chan_gpio_mask(handle) & BIT64(gpio_num));
}

/**
 * @note Call before IO_MUX/matrix reconfiguration. Input pins are not added to the
 *       global GPIO reserve map (no esp_gpio_reserve), to avoid esp_gpio_revoke()
 *       clearing bits that MSPI or other subsystems already own.
 */
static void s_i2c_input_gpio_reserve_check(i2s_chan_handle_t handle, int gpio_num)
{
    if (s_i2s_gpio_used_by_pair_chan(handle, gpio_num)) {
        return;
    }
    if (esp_gpio_is_reserved(BIT64(gpio_num))) {
        ESP_LOGW(TAG, "GPIO %d is already reserved; selecting GPIO matrix input on this pin may conflict (e.g. MSPI/Flash)", gpio_num);
    }
}

void i2s_output_gpio_reserve(i2s_chan_handle_t handle, int gpio_num)
{
    /* Replaying a channel's GPIO configuration must not reserve its outputs twice. */
    if (handle->reserve_gpio_mask & BIT64(gpio_num)) {
        return;
    }
    /* If the gpio is used by the pair channel do not show warning for this case */
    if (s_i2s_gpio_used_by_pair_chan(handle, gpio_num)) {
        handle->reserve_gpio_mask |= BIT64(gpio_num);
        return;
    }
    /* reserve the GPIO output path, because we don't expect another peripheral to signal to the same GPIO */
    if (esp_gpio_reserve(BIT64(gpio_num)) & BIT64(gpio_num)) {
        ESP_LOGW(TAG, "GPIO %d is not usable, maybe conflict with others", gpio_num);
    }
    handle->reserve_gpio_mask |= BIT64(gpio_num);
}

void i2s_output_gpio_revoke(i2s_chan_handle_t handle, uint64_t gpio_mask)
{
    uint64_t revoke_mask = gpio_mask;
    /* If the gpio is used by the pair channel do not show warning for this case */
    if (handle->controller->full_duplex) {
        uint64_t pair_chan_gpio_mask = s_i2s_get_pair_chan_gpio_mask(handle);
        /* Only revoke the gpio which is not used by the pair channel */
        revoke_mask = (pair_chan_gpio_mask ^ gpio_mask) & gpio_mask;
    }
    esp_gpio_revoke(revoke_mask);
    handle->reserve_gpio_mask &= ~gpio_mask;
}

void i2s_gpio_check_and_set(i2s_chan_handle_t handle, int gpio, uint32_t signal_idx, bool is_input, bool is_invert)
{
    /* Ignore the pin if pin = I2S_GPIO_UNUSED */
    if (gpio != (int)I2S_GPIO_UNUSED) {
        /* Reserve / warn before IO_MUX changes so e.g. MSPI pads are not remuxed with no prior notice */
        if (is_input) {
            s_i2c_input_gpio_reserve_check(handle, gpio);
            gpio_func_sel(gpio, PIN_FUNC_GPIO);
            gpio_input_enable(gpio);
            esp_rom_gpio_connect_in_signal(gpio, signal_idx, is_invert);
        } else {
            i2s_output_gpio_reserve(handle, gpio);
            gpio_func_sel(gpio, PIN_FUNC_GPIO);
            esp_rom_gpio_connect_out_signal(gpio, signal_idx, is_invert, 0);
        }
    }
}

void i2s_gpio_loopback_set(i2s_chan_handle_t handle, int gpio, uint32_t out_sig_idx, uint32_t in_sig_idx)
{
    if (gpio != (int)I2S_GPIO_UNUSED) {
        i2s_output_gpio_reserve(handle,  gpio);
        gpio_func_sel(gpio, PIN_FUNC_GPIO);
        gpio_input_enable(gpio);
        esp_rom_gpio_connect_out_signal(gpio, out_sig_idx, 0, 0);
        esp_rom_gpio_connect_in_signal(gpio, in_sig_idx, 0);
    }
}

esp_err_t i2s_check_set_mclk(i2s_chan_handle_t handle, int id, int gpio_num, i2s_clock_src_t clk_src, bool is_invert)
{
    if (gpio_num == (int)I2S_GPIO_UNUSED) {
        return ESP_OK;
    }
#if CONFIG_IDF_TARGET_ESP32
    bool is_i2s0 = id == I2S_NUM_0;
    bool is_apll = clk_src == I2S_CLK_SRC_APLL;
    if (g_i2s.controller[id]->mclk_out_hdl == NULL) {
        i2s_output_gpio_reserve(handle, gpio_num);
        soc_clkout_sig_id_t clkout_sig = is_apll ? CLKOUT_SIG_APLL : (is_i2s0 ? CLKOUT_SIG_I2S0 : CLKOUT_SIG_I2S1);
        ESP_RETURN_ON_ERROR(esp_clock_output_start(clkout_sig, gpio_num, &(g_i2s.controller[id]->mclk_out_hdl)), TAG, "mclk configure failed, note: only gpio 0/1/3 are supported on esp32");
    } else {
        /* Transfer logical ownership when a duplex survivor is restored. The
         * controller-level clock output remains configured on the same pin. */
        handle->reserve_gpio_mask |= BIT64(gpio_num);
    }
#else
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_GPIO(gpio_num), ESP_ERR_INVALID_ARG, TAG, "mck_io_num invalid");
#if SOC_I2S_HW_VERSION_2
    if (clk_src == I2S_CLK_SRC_EXTERNAL) {
        i2s_gpio_check_and_set(handle, gpio_num, i2s_periph_signal[id].mck_in_sig, true, is_invert);
    } else
#endif  // SOC_I2S_HW_VERSION_2
    {
        i2s_gpio_check_and_set(handle, gpio_num, i2s_periph_signal[id].mck_out_sig, false, is_invert);
    }
#endif  // CONFIG_IDF_TARGET_ESP32
    ESP_LOGD(TAG, "MCLK is pinned to GPIO%d on I2S%d", gpio_num, id);
    return ESP_OK;
}

static esp_err_t i2s_setup_channel(i2s_controller_t *i2s_obj, i2s_dir_t dir,
                                   const i2s_chan_config_t *chan_cfg, uint32_t dma_burst_size,
                                   i2s_chan_handle_t *ret_handle)
{
    i2s_destination_t dest = (dir == I2S_DIR_TX) ? chan_cfg->tx_destination : chan_cfg->rx_destination;
    ESP_RETURN_ON_ERROR(i2s_register_channel(i2s_obj, dir, chan_cfg->dma_desc_num, dest == I2S_DESTINATION_DMA),
                        TAG, "register I2S %s channel failed", dir == I2S_DIR_TX ? "tx" : "rx");

    i2s_chan_handle_t chan = (dir == I2S_DIR_TX) ? i2s_obj->tx_chan : i2s_obj->rx_chan;
    chan->role = chan_cfg->role;
    chan->is_port_auto = chan_cfg->id == I2S_NUM_AUTO;
    chan->intr_prio_flags = chan_cfg->intr_priority ? BIT(chan_cfg->intr_priority) : ESP_INTR_FLAG_LOWMED;
    chan->dma.buffer_in_psram = chan_cfg->dma_buffer_in_psram;
    chan->dma.desc_num = chan_cfg->dma_desc_num;
    chan->dma.frame_num = chan_cfg->dma_frame_num;
    chan->dma.burst_size = dma_burst_size;
    chan->destination = dest;
    if (dir == I2S_DIR_TX) {
        chan->dma.auto_clear_after_cb = chan_cfg->auto_clear_after_cb;
        chan->dma.auto_clear_before_cb = chan_cfg->auto_clear_before_cb;
        chan->start = i2s_tx_channel_start;
        chan->stop = i2s_tx_channel_stop;
    } else {
        chan->start = i2s_rx_channel_start;
        chan->stop = i2s_rx_channel_stop;
    }
    *ret_handle = chan;
    ESP_LOGD(TAG, "%s channel is registered on I2S%d successfully", dir == I2S_DIR_TX ? "tx" : "rx", i2s_obj->id);
    return ESP_OK;
}

/*---------------------------------------------------------------------------
                            I2S bus Public APIs
 ----------------------------------------------------------------------------
    Scope: Public
 ----------------------------------------------------------------------------*/
esp_err_t i2s_new_channel(const i2s_chan_config_t *chan_cfg, i2s_chan_handle_t *tx_handle, i2s_chan_handle_t *rx_handle)
{
#if CONFIG_I2S_ENABLE_DEBUG_LOG
    esp_log_level_set(TAG, ESP_LOG_DEBUG);
#endif
    /* Parameter validity check */
    I2S_NULL_POINTER_CHECK(TAG, chan_cfg);
    I2S_NULL_POINTER_CHECK(TAG, tx_handle || rx_handle);
    ESP_RETURN_ON_FALSE((chan_cfg->id >= 0 && chan_cfg->id < I2S_LL_GET(INST_NUM)) || chan_cfg->id == I2S_NUM_AUTO, ESP_ERR_INVALID_ARG, TAG, "invalid I2S port id");
    ESP_RETURN_ON_FALSE(chan_cfg->dma_desc_num >= 2, ESP_ERR_INVALID_ARG, TAG, "there should be at least 2 DMA buffers");
    ESP_RETURN_ON_FALSE(chan_cfg->intr_priority >= 0 && chan_cfg->intr_priority <= 7, ESP_ERR_INVALID_ARG, TAG, "intr_priority should be within 0~7");
#if !(SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM)
    // Reject PSRAM DMA buffers when the I2S DMA cannot access PSRAM or PSRAM is not enabled.
    ESP_RETURN_ON_FALSE(!chan_cfg->dma_buffer_in_psram, ESP_ERR_NOT_SUPPORTED, TAG, "PSRAM DMA buffer is not supported");
#endif
#if CONFIG_I2S_ISR_IRAM_SAFE
    // Reject auto clear for PSRAM DMA buffers with IRAM-safe ISR
    ESP_RETURN_ON_FALSE(!(chan_cfg->dma_buffer_in_psram &&
                          (chan_cfg->auto_clear_before_cb || chan_cfg->auto_clear_after_cb)),
                        ESP_ERR_NOT_SUPPORTED, TAG, "auto clear is not supported for PSRAM DMA buffers with IRAM-safe ISR");
#endif
    uint32_t dma_burst_size = i2s_resolve_dma_burst_size(chan_cfg->dma_burst_size);
#if !SOC_HAS(PAU)
    ESP_RETURN_ON_FALSE(!chan_cfg->allow_pd, ESP_ERR_NOT_SUPPORTED, TAG, "register back up is not supported");
#endif

    int id = chan_cfg->id;
    if (tx_handle) {
        ESP_RETURN_ON_FALSE(chan_cfg->tx_destination == I2S_DESTINATION_DMA || chan_cfg->tx_destination == I2S_DESTINATION_BT,
                            ESP_ERR_INVALID_ARG, TAG, "invalid tx destination");
    }
    if (rx_handle) {
        ESP_RETURN_ON_FALSE(chan_cfg->rx_destination == I2S_DESTINATION_DMA || chan_cfg->rx_destination == I2S_DESTINATION_BT,
                            ESP_ERR_INVALID_ARG, TAG, "invalid rx destination");
    }
    if (id != I2S_NUM_AUTO) {
        ESP_RETURN_ON_FALSE(!tx_handle || i2s_ll_is_destination_supported(id, chan_cfg->tx_destination),
                            ESP_ERR_NOT_SUPPORTED, TAG, "tx destination is not supported on selected port");
        ESP_RETURN_ON_FALSE(!rx_handle || i2s_ll_is_destination_supported(id, chan_cfg->rx_destination),
                            ESP_ERR_NOT_SUPPORTED, TAG, "rx destination is not supported on selected port");
    }

    esp_err_t ret = ESP_OK;
    i2s_controller_t *i2s_obj = NULL;
    bool channel_found = false;
    bool controller_locked = false;
    bool tx_created = false;
    bool rx_created = false;
    uint8_t chan_search_mask = 0;
    chan_search_mask |= tx_handle ? I2S_DIR_TX : 0;
    chan_search_mask |= rx_handle ? I2S_DIR_RX : 0;

    /* Channel will be registered to one i2s port automatically if id is I2S_NUM_AUTO
     * Otherwise, the channel will be registered to the specific port. */
    if (id == I2S_NUM_AUTO) {
        bool has_supported_port = false;
        for (int i = 0; i < I2S_LL_GET(INST_NUM) && !channel_found; i++) {
            bool tx_dest_supported = !tx_handle || i2s_ll_is_destination_supported(i, chan_cfg->tx_destination);
            bool rx_dest_supported = !rx_handle || i2s_ll_is_destination_supported(i, chan_cfg->rx_destination);
            if (!tx_dest_supported || !rx_dest_supported) {
                continue;
            }
            has_supported_port = true;
            i2s_obj = i2s_acquire_controller_obj(i);
            if (!i2s_obj) {
                continue;
            }
            channel_found = i2s_take_available_channel(i2s_obj, i, chan_search_mask);
        }
        ESP_RETURN_ON_FALSE(has_supported_port, ESP_ERR_NOT_SUPPORTED, TAG, "requested destination is not supported");
        ESP_RETURN_ON_FALSE(i2s_obj, ESP_ERR_NOT_FOUND, TAG, "get i2s object failed");
    } else {
        i2s_obj = i2s_acquire_controller_obj(id);
        ESP_RETURN_ON_FALSE(i2s_obj, ESP_ERR_NOT_FOUND, TAG, "get i2s object failed");
        channel_found = i2s_take_available_channel(i2s_obj, id, chan_search_mask);
    }
    ESP_GOTO_ON_FALSE(channel_found, ESP_ERR_NOT_FOUND, err, TAG, "no available channel found");
    xSemaphoreTake(i2s_obj->mutex, portMAX_DELAY);
    controller_locked = true;
    if (tx_handle) {
        ESP_GOTO_ON_ERROR(i2s_setup_channel(i2s_obj, I2S_DIR_TX, chan_cfg, dma_burst_size, tx_handle),
                          err, TAG, "register I2S tx channel failed");
        tx_created = true;
    }
    if (rx_handle) {
        ESP_GOTO_ON_ERROR(i2s_setup_channel(i2s_obj, I2S_DIR_RX, chan_cfg, dma_burst_size, rx_handle),
                          err, TAG, "register I2S rx channel failed");
        rx_created = true;
    }
    if ((tx_handle != NULL) && (rx_handle != NULL)) {
        i2s_obj->full_duplex = true;
    }
    xSemaphoreGive(i2s_obj->mutex);
    controller_locked = false;

#if I2S_USE_RETENTION_LINK
    if (chan_cfg->allow_pd) {
        s_i2s_create_retention_module(i2s_obj);
    }
#endif

    return ESP_OK;
    /* i2s_obj allocated but register channel failed */
err:
    if (controller_locked) {
        xSemaphoreGive(i2s_obj->mutex);
    }
    if (i2s_obj) {
        portENTER_CRITICAL(&g_i2s.spinlock);
        if (tx_handle && !i2s_obj->tx_chan) {
            i2s_obj->chan_occupancy &= ~I2S_DIR_TX;
        }
        if (rx_handle && !i2s_obj->rx_chan) {
            i2s_obj->chan_occupancy &= ~I2S_DIR_RX;
        }
        portEXIT_CRITICAL(&g_i2s.spinlock);
    }
    if (rx_created) {
        i2s_chan_handle_t created_handle = *rx_handle;
        *rx_handle = NULL;
        i2s_del_channel(created_handle);
    }
    if (tx_created) {
        i2s_chan_handle_t created_handle = *tx_handle;
        *tx_handle = NULL;
        i2s_del_channel(created_handle);
    }
    if (tx_created || rx_created) {
        return ret;
    }
    i2s_controller_t *controller_to_destroy = NULL;
    if (i2s_obj) {
        portENTER_CRITICAL(&g_i2s.spinlock);
        if (g_i2s.controller[i2s_obj->id] == i2s_obj && i2s_obj->chan_occupancy == 0 &&
                !i2s_obj->rx_chan && !i2s_obj->tx_chan) {
            g_i2s.controller[i2s_obj->id] = NULL;
            controller_to_destroy = i2s_obj;
        }
        portEXIT_CRITICAL(&g_i2s.spinlock);
    }
    if (controller_to_destroy) {
        i2s_destroy_controller_obj(&controller_to_destroy);
    }
    return ret;
}

void i2s_channel_rollback_init(i2s_chan_handle_t handle, bool clock_configured, bool restore_simplex)
{
    i2s_controller_t *controller = handle->controller;
    i2s_deinit_channel_intr(handle);
    if (clock_configured) {
        i2s_channel_release_clk_src(handle, handle->clk_src, i2s_channel_is_apll_adjustable(handle));
    }
    if (restore_simplex) {
        controller->full_duplex = false;
        i2s_ll_share_bck_ws(controller->hal.dev, false);
    }
    if (handle->full_duplex_slave) {
        handle->role = I2S_ROLE_MASTER;
        handle->full_duplex_slave = false;
    }
    handle->mode = I2S_COMM_MODE_NONE;
    handle->clk_src = I2S_CLK_SRC_DEFAULT;
    handle->target_mclk_hz = 0;
}

esp_err_t i2s_del_channel(i2s_chan_handle_t handle)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    esp_err_t ret = ESP_OK;
    i2s_controller_t *i2s_obj = i2s_channel_lock(handle);
    i2s_chan_handle_t owner = i2s_recomb_get_owner(handle);
    ESP_GOTO_ON_FALSE(owner->state == I2S_CHAN_STATE_REGISTER ||
                      owner->state == I2S_CHAN_STATE_READY,
                      ESP_ERR_INVALID_STATE, err_unlock, TAG,
                      "the channel can't be deleted unless it is disabled");

#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (i2s_recomb_is_forked(handle)) {
        i2s_recomb_delete_forked(handle);
        i2s_channel_unlock(i2s_obj);
        return ESP_OK;
    }
    if (I2S_CHANNEL_RX_RECOMB_ENABLED(handle)) {
        ESP_GOTO_ON_FALSE(handle->recomb_group->endpoint_count == 1,
                          ESP_ERR_INVALID_STATE, err_unlock, TAG,
                          "delete all forked RX channels before deleting this channel");
    }
#endif

    i2s_chan_handle_t survivor = i2s_channel_get_peer(handle);
    if (i2s_obj->full_duplex && survivor) {
        ESP_GOTO_ON_FALSE(survivor->state != I2S_CHAN_STATE_STOPPING,
                          ESP_ERR_INVALID_STATE, err_unlock, TAG,
                          "the paired duplex channel is still stopping");
    }

#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (I2S_CHANNEL_RX_RECOMB_ENABLED(handle)) {
        i2s_recomb_deinit_group(handle);
    }
#endif

    if (i2s_obj->full_duplex) {
        if (survivor) {
            survivor->full_duplex_slave = false;
        }
        i2s_obj->full_duplex = false;
        i2s_ll_share_bck_ws(i2s_obj->hal.dev, false);
    }

    int __attribute__((unused)) id = i2s_obj->id;
    i2s_dir_t __attribute__((unused)) dir = handle->dir;
    bool is_bound = true;

#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    if (handle->i2s_intr) {
        portENTER_CRITICAL(&g_i2s.spinlock);
        i2s_ll_tx_enable_hw_fifo_sync(handle->controller->hal.dev, false);
        i2s_ll_enable_interrupt(handle->controller->hal.dev, I2S_LL_TX_SYNC_INT_EVENT, false);
        i2s_ll_tx_update(handle->controller->hal.dev);
        handle->tx_fifo_sync_enabled = false;
        portEXIT_CRITICAL(&g_i2s.spinlock);
        esp_intr_disable(handle->i2s_intr);
        esp_intr_free(handle->i2s_intr);
        handle->i2s_intr = NULL;
    }
#endif

#if SOC_I2S_SUPPORTS_APLL
    /* Must switch back to D2CLK on ESP32-S2,
    * because the clock of some registers are bound to APLL,
    * otherwise, once APLL is disabled, the registers can't be updated anymore
    * NOTE: even this limitation is only applicable to ESP32-S2, switch back to Default clock does not harm for other chips.
    * HW v1 shares the TX/RX clock source selector, so keep APLL selected while a surviving channel still uses it. */
    bool reset_clk_src = true;
#if SOC_I2S_HW_VERSION_1
    reset_clk_src = !survivor || survivor->clk_src != I2S_CLK_SRC_APLL;
#endif
    if (reset_clk_src) {
        PERIPH_RCC_ATOMIC() {
            if (handle->dir == I2S_DIR_TX) {
                i2s_ll_tx_clk_set_src(handle->controller->hal.dev, I2S_CLK_SRC_DEFAULT);
            } else {
                i2s_ll_rx_clk_set_src(handle->controller->hal.dev, I2S_CLK_SRC_DEFAULT);
            }
        }
    }
#endif

#if SOC_I2S_HW_VERSION_2
    PERIPH_RCC_ATOMIC() {
        if (dir == I2S_DIR_TX) {
            i2s_ll_tx_disable_clock(handle->controller->hal.dev);
        } else {
            i2s_ll_rx_disable_clock(handle->controller->hal.dev);
        }
    }
#endif

    // since the enum value of default clock on some chips may be 0, we use mode to check if the clock is enabled
    if (handle->mode != I2S_COMM_MODE_NONE) {
        esp_err_t release_ret = i2s_channel_release_clk_src(handle, handle->clk_src, i2s_channel_is_apll_adjustable(handle));
        if (release_ret != ESP_OK) {
            ESP_LOGE(TAG, "failed to release I2S clock source");
            ret = release_ret;
        }
    }

#if CONFIG_PM_ENABLE
    if (handle->pm_lock) {
        esp_pm_lock_delete(handle->pm_lock);
    }
#endif
    if (handle->reserve_gpio_mask) {
        uint64_t revoke_mask = handle->reserve_gpio_mask;
        if (survivor) {
            revoke_mask &= ~survivor->reserve_gpio_mask;
        }
        esp_gpio_revoke(revoke_mask);
        handle->reserve_gpio_mask = 0;
    }
    if (handle->mode_info) {
        free(handle->mode_info);
    }
    i2s_channel_free_data_resources(handle);
    bool destroy_controller = false;
    portENTER_CRITICAL(&g_i2s.spinlock);
    if (handle == i2s_obj->tx_chan) {
        i2s_obj->tx_chan = NULL;
    } else if (handle == i2s_obj->rx_chan) {
        i2s_obj->rx_chan = NULL;
    } else {
        is_bound = false;
    }
    if (is_bound) {
        i2s_obj->chan_occupancy &= ~(uint32_t)dir;
        destroy_controller = i2s_obj->chan_occupancy == 0 && !i2s_obj->tx_chan && !i2s_obj->rx_chan;
        if (destroy_controller) {
            g_i2s.controller[i2s_obj->id] = NULL;
        }
    }
    portEXIT_CRITICAL(&g_i2s.spinlock);
    free(handle);
    i2s_channel_unlock(i2s_obj);

    if (is_bound) {
        if (destroy_controller) {
            i2s_controller_t *controller_to_destroy = i2s_obj;
            i2s_destroy_controller_obj(&controller_to_destroy);
        }
        ESP_LOGD(TAG, "%s channel on I2S%d deleted", dir == I2S_DIR_TX ? "tx" : "rx", id);
    }

    return ret;

err_unlock:
    i2s_channel_unlock(i2s_obj);
    return ret;
}

esp_err_t i2s_channel_get_info(i2s_chan_handle_t handle, i2s_chan_info_t *chan_info)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, chan_info);

    /* A deleted handle is accepted by this query and must return ESP_ERR_NOT_FOUND.
     * Locate it by pointer value before dereferencing it. */
    i2s_controller_t *locked_controller = NULL;
    while (true) {
        portENTER_CRITICAL(&g_i2s.spinlock);
        for (int i = 0; i < I2S_LL_GET(INST_NUM); i++) {
            i2s_controller_t *controller = g_i2s.controller[i];
#if SOC_I2S_SUPPORTS_RX_RECOMB
            if (controller && i2s_recomb_find_registered_controller(controller, handle)) {
#else
            if (controller && (controller->tx_chan == handle || controller->rx_chan == handle)) {
#endif
                locked_controller = controller;
                break;
            }
        }
        portEXIT_CRITICAL(&g_i2s.spinlock);
        if (!locked_controller) {
            return ESP_ERR_NOT_FOUND;
        }

        xSemaphoreTake(locked_controller->mutex, portMAX_DELAY);
#if SOC_I2S_SUPPORTS_RX_RECOMB
        if (i2s_recomb_find_registered_controller(locked_controller, handle)) {
#else
        if (locked_controller->tx_chan == handle || locked_controller->rx_chan == handle) {
#endif
            break;
        }
        i2s_channel_unlock(locked_controller);
        locked_controller = NULL;
    }

    i2s_chan_handle_t owner = i2s_recomb_get_owner(handle);
    /* Assign the handle information */
    chan_info->id = owner->controller->id;
    chan_info->dir = owner->dir;
    chan_info->role = owner->role;
    chan_info->mode = owner->mode;
    chan_info->is_enabled = owner->state == I2S_CHAN_STATE_RUNNING ||
                            owner->state == I2S_CHAN_STATE_STOPPING;
    chan_info->clk_src = owner->clk_src;
    chan_info->sclk_hz = owner->sclk_hz;
    chan_info->mclk_hz = owner->curr_mclk_hz;
    chan_info->bclk_hz = owner->bclk_hz;
    chan_info->mode_cfg = owner->mode_info;
    chan_info->total_dma_buf_size = owner->state != I2S_CHAN_STATE_REGISTER ?
                                    handle->dma.desc_num * handle->dma.buf_size : 0;
    chan_info->pair_chan = owner->controller->full_duplex ? i2s_channel_get_peer(owner) : NULL;
    i2s_channel_unlock(locked_controller);

    return ESP_OK;
}

esp_err_t i2s_channel_enable(i2s_chan_handle_t handle)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(!i2s_recomb_is_forked(handle), ESP_ERR_INVALID_ARG, err, TAG,
                      "a forked RX channel cannot be enabled independently");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err, TAG,
                      "the channel has already enabled or not initialized");
#if SOC_I2S_SUPPORTS_APLL
    ESP_GOTO_ON_ERROR(i2s_apll_check_enable(handle), err, TAG, "APLL state is invalid");
#endif
#if SOC_I2S_SUPPORTS_RX_RECOMB
    bool is_recomb = I2S_CHANNEL_RX_RECOMB_ENABLED(handle);
    if (is_recomb) {
        ESP_GOTO_ON_FALSE(i2s_recomb_all_orders_valid(handle), ESP_ERR_INVALID_STATE, err, TAG,
                          "all recomb endpoints must have valid slot orders before enabling");
    }
#endif
#if CONFIG_PM_ENABLE
    esp_pm_lock_acquire(handle->pm_lock);
#endif
    SemaphoreHandle_t binaries[
#if SOC_I2S_SUPPORTS_RX_RECOMB
        SOC_I2S_RX_RECOMB_CHANNEL_NUM
#else
        1
#endif
    ] = { NULL };
    size_t binary_cnt = 0;
#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (is_recomb) {
        i2s_recomb_group_t *group = handle->recomb_group;
        for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
            i2s_chan_handle_t ep = group->endpoints[i];
            if (!ep) {
                continue;
            }
            if (ep->msg_queue) {
                xQueueReset(ep->msg_queue);
            }
            ep->dma.curr_ptr = NULL;
            ep->dma.rw_pos = 0;
            if (ep->binary) {
                binaries[binary_cnt++] = ep->binary;
            }
        }
    } else
#endif
    {
        if (handle->dir == I2S_DIR_RX && handle->msg_queue) {
            /* RX queue is reset when the channel is enabled
               In case legacy data received during disable process */
            xQueueReset(handle->msg_queue);
        }
        if (handle->binary) {
            binaries[binary_cnt++] = handle->binary;
        }
    }
    handle->start(handle);
    handle->state = I2S_CHAN_STATE_RUNNING;
    /* Give the binary semaphore(s) before releasing the control lock so readers/writers
     * and any subsequent disable see a consistent RUNNING state. */
    for (size_t i = 0; i < binary_cnt; i++) {
        xSemaphoreGive(binaries[i]);
    }
    i2s_channel_unlock(locked_controller);

    ESP_LOGD(TAG, "i2s %s channel enabled", handle->dir == I2S_DIR_TX ? "tx" : "rx");
    return ret;

err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_disable(i2s_chan_handle_t handle)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(!i2s_recomb_is_forked(handle), ESP_ERR_INVALID_ARG, err, TAG,
                      "a forked RX channel cannot be disabled independently");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_RUNNING, ESP_ERR_INVALID_STATE, err, TAG,
                      "the channel has not been enabled yet");
    /* Mark the transition before dropping the control-plane locks. This makes
     * read/write leave their RUNNING loop and rejects conflicting control calls. */
    handle->state = I2S_CHAN_STATE_STOPPING;
#if SOC_I2S_SUPPORTS_RX_RECOMB
    SemaphoreHandle_t recomb_binaries[SOC_I2S_RX_RECOMB_CHANNEL_NUM] = { NULL };
    size_t recomb_binary_cnt = 0;
    bool is_recomb = I2S_CHANNEL_RX_RECOMB_ENABLED(handle);
    if (is_recomb) {
        i2s_recomb_group_t *group = handle->recomb_group;
        for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
            i2s_chan_handle_t ep = group->endpoints[i];
            if (ep && ep->binary) {
                recomb_binaries[recomb_binary_cnt++] = ep->binary;
            }
        }
    }
#endif
    i2s_channel_unlock(locked_controller);

    /* Waiting for reading/writing operation quit
     * It should be acquired before assigning the pointer to NULL,
     * otherwise may cause NULL pointer panic while reading/writing threads haven't release the lock */
#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (is_recomb) {
        for (size_t i = 0; i < recomb_binary_cnt; i++) {
            xSemaphoreTake(recomb_binaries[i], portMAX_DELAY);
        }
    } else
#endif
        if (handle->binary) {
            xSemaphoreTake(handle->binary, portMAX_DELAY);
        }

    locked_controller = i2s_channel_lock(handle);
    /* Reset the descriptor pointer */
#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (is_recomb) {
        i2s_recomb_group_t *group = handle->recomb_group;
        for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
            i2s_chan_handle_t ep = group->endpoints[i];
            if (ep) {
                ep->dma.curr_ptr = NULL;
                ep->dma.rw_pos = 0;
            }
        }
    } else
#endif
    {
        handle->dma.curr_ptr = NULL;
        handle->dma.rw_pos = 0;
    }
    handle->stop(handle);
    if (handle->dir == I2S_DIR_TX && handle->msg_queue) {
        /* TX queue is reset when the channel is disabled
           In case the queue is wrongly reset after preload the data */
        xQueueReset(handle->msg_queue);
    }
#if CONFIG_PM_ENABLE
    esp_pm_lock_release(handle->pm_lock);
#endif
    handle->state = I2S_CHAN_STATE_READY;
    i2s_channel_unlock(locked_controller);
    ESP_LOGD(TAG, "i2s %s channel disabled", handle->dir == I2S_DIR_TX ? "tx" : "rx");
    return ret;

err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_preload_data(i2s_chan_handle_t tx_handle, const void *src, size_t size, size_t *bytes_loaded)
{
    I2S_NULL_POINTER_CHECK(TAG, tx_handle);
    ESP_RETURN_ON_FALSE(tx_handle->dir == I2S_DIR_TX, ESP_ERR_INVALID_ARG, TAG, "this channel is not tx channel");
    ESP_RETURN_ON_FALSE(I2S_CHANNEL_USES_DMA(tx_handle), ESP_ERR_NOT_SUPPORTED, TAG,
                        "preload requires the DMA memory data path on this channel");

    uint8_t *data_ptr = (uint8_t *)src;
    size_t remain_bytes = size;
    size_t total_loaded_bytes = 0;
    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(tx_handle);
    ESP_GOTO_ON_FALSE(tx_handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err,
                      TAG, "data can only be preloaded when the channel is READY");

    /* The pre-load data will be loaded from the first descriptor */
    if (tx_handle->dma.curr_ptr == NULL) {
        xQueueReset(tx_handle->msg_queue);
        /* Push the rest of descriptors to the queue */
        for (int i = 1; i < tx_handle->dma.desc_num; i++) {
            ESP_GOTO_ON_FALSE(xQueueSend(tx_handle->msg_queue, &tx_handle->dma.bufs[i], 0) == pdTRUE,
                              ESP_FAIL, err, TAG, "Failed to push the descriptor to the queue");
        }
        tx_handle->dma.curr_ptr = tx_handle->dma.bufs[0];
        tx_handle->dma.rw_pos = 0;
    }

    /* Loop until no bytes in source buff remain or the descriptors are full */
    while (remain_bytes) {
        if (tx_handle->dma.rw_pos == tx_handle->dma.buf_size) {
            if (xQueueReceive(tx_handle->msg_queue, &(tx_handle->dma.curr_ptr), 0) == pdFALSE) {
                break;
            }
            tx_handle->dma.rw_pos = 0;
        }
        size_t bytes_can_load = remain_bytes > (tx_handle->dma.buf_size - tx_handle->dma.rw_pos) ?
                                (tx_handle->dma.buf_size - tx_handle->dma.rw_pos) : remain_bytes;
        /* When all the descriptors has loaded data, no more bytes can be loaded, break directly */
        if (bytes_can_load == 0) {
            break;
        }
        /* Load the data from the last loaded position */
        memcpy((uint8_t *)(tx_handle->dma.curr_ptr + tx_handle->dma.rw_pos), data_ptr, bytes_can_load);
        i2s_dma_buf_sync(&tx_handle->dma, tx_handle->dma.curr_ptr, tx_handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        data_ptr += bytes_can_load;             // Move forward the data pointer
        total_loaded_bytes += bytes_can_load;   // Add to the total loaded bytes
        remain_bytes -= bytes_can_load;         // Update the remaining bytes to be loaded
        tx_handle->dma.rw_pos += bytes_can_load;   // Move forward the dma buffer position
    }
    *bytes_loaded = total_loaded_bytes;

err:
    i2s_channel_unlock(locked_controller);

    return ret;
}

esp_err_t i2s_channel_clear_data(i2s_chan_handle_t handle)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    ESP_RETURN_ON_FALSE(I2S_CHANNEL_USES_DMA(handle), ESP_ERR_NOT_SUPPORTED, TAG,
                        "clear data requires the DMA memory data path on this channel");

    esp_err_t ret = ESP_OK;
    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    i2s_chan_handle_t owner = i2s_recomb_get_owner(handle);
    ESP_GOTO_ON_FALSE(owner->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err,
                      TAG, "data can only be cleared when the channel is READY");
    ESP_GOTO_ON_FALSE(handle->dma.bufs != NULL, ESP_ERR_INVALID_STATE, err,
                      TAG, "DMA buffers have not been allocated");

    for (uint32_t i = 0; i < handle->dma.desc_num; i++) {
        memset(handle->dma.bufs[i], 0, handle->dma.buf_size);
        i2s_dma_buf_sync(&handle->dma, handle->dma.bufs[i], handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    }
    handle->dma.curr_ptr = NULL;
    handle->dma.rw_pos = 0;
    if (handle->msg_queue) {
        xQueueReset(handle->msg_queue);
    }

err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_write(i2s_chan_handle_t handle, const void *src, size_t size, size_t *bytes_written, uint32_t timeout_ms)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_TX, ESP_ERR_INVALID_ARG, TAG, "this channel is not tx channel");
    ESP_RETURN_ON_FALSE(I2S_CHANNEL_USES_DMA(handle), ESP_ERR_NOT_SUPPORTED, TAG,
                        "i2s_channel_write is unavailable when the DMA memory path is not selected");

    esp_err_t ret = ESP_OK;
    char *data_ptr;
    char *src_byte;
    size_t bytes_can_write;
    if (bytes_written) {
        *bytes_written = 0;
    }

    /* The binary semaphore can only be taken when the channel has been enabled and no other writing operation in progress */
    ESP_RETURN_ON_FALSE(xSemaphoreTake(handle->binary, pdMS_TO_TICKS(timeout_ms)) == pdTRUE, ESP_ERR_INVALID_STATE, TAG, "The channel is not enabled");
    src_byte = (char *)src;
    while (size > 0 && handle->state == I2S_CHAN_STATE_RUNNING) {
        /* Acquire the new DMA buffer while:
         * 1. The current buffer is fully filled
         * 2. The current buffer is not set
         * 3. The queue is almost full, i.e., the curr_ptr is nearly to be invalid
         */
        if (handle->dma.rw_pos == handle->dma.buf_size || handle->dma.curr_ptr == NULL || uxQueueSpacesAvailable(handle->msg_queue) <= 1) {
            if (xQueueReceive(handle->msg_queue, &(handle->dma.curr_ptr), pdMS_TO_TICKS(timeout_ms)) == pdFALSE) {
                ret = ESP_ERR_TIMEOUT;
                break;
            }
            handle->dma.rw_pos = 0;
        }
        data_ptr = (char *)handle->dma.curr_ptr;
        data_ptr += handle->dma.rw_pos;
        bytes_can_write = handle->dma.buf_size - handle->dma.rw_pos;
        if (bytes_can_write > size) {
            bytes_can_write = size;
        }
        memcpy(data_ptr, src_byte, bytes_can_write);
        i2s_dma_buf_sync(&handle->dma, handle->dma.curr_ptr, handle->dma.buf_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        size -= bytes_can_write;
        src_byte += bytes_can_write;
        handle->dma.rw_pos += bytes_can_write;
        if (bytes_written) {
            (*bytes_written) += bytes_can_write;
        }
    }
    xSemaphoreGive(handle->binary);

    return ret;
}

esp_err_t i2s_channel_read(i2s_chan_handle_t handle, void *dest, size_t size, size_t *bytes_read, uint32_t timeout_ms)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_RX, ESP_ERR_INVALID_ARG, TAG, "this channel is not rx channel");
    ESP_RETURN_ON_FALSE(I2S_CHANNEL_USES_DMA(handle), ESP_ERR_NOT_SUPPORTED, TAG,
                        "i2s_channel_read is unavailable when the DMA memory path is not selected");

    i2s_chan_handle_t owner = i2s_recomb_get_owner(handle);
    esp_err_t ret = ESP_OK;
    uint8_t *data_ptr;
    uint8_t *dest_byte;
    int bytes_can_read;
    if (bytes_read) {
        *bytes_read = 0;
    }
    dest_byte = (uint8_t *)dest;
    /* The binary semaphore can only be taken when the channel has been enabled and no other reading operation in progress */
    ESP_RETURN_ON_FALSE(xSemaphoreTake(handle->binary, pdMS_TO_TICKS(timeout_ms)) == pdTRUE, ESP_ERR_INVALID_STATE, TAG, "The channel is not enabled");
    while (size > 0 && *(volatile i2s_state_t *)&owner->state == I2S_CHAN_STATE_RUNNING) {
        /* Acquire the new DMA buffer while:
         * 1. The current buffer is fully read
         * 2. The current buffer is not set
         * 3. The queue is almost full, i.e., the curr_ptr is nearly to be invalid
         */
        if (handle->dma.rw_pos == handle->dma.buf_size || handle->dma.curr_ptr == NULL || uxQueueSpacesAvailable(handle->msg_queue) <= 1) {
            if (xQueueReceive(handle->msg_queue, &(handle->dma.curr_ptr), pdMS_TO_TICKS(timeout_ms)) == pdFALSE) {
                ret = ESP_ERR_TIMEOUT;
                break;
            }
            handle->dma.rw_pos = 0;
        }
        data_ptr = (uint8_t *)handle->dma.curr_ptr;
        data_ptr += handle->dma.rw_pos;
        bytes_can_read = handle->dma.buf_size - handle->dma.rw_pos;
        if (bytes_can_read > (int)size) {
            bytes_can_read = size;
        }
        memcpy(dest_byte, data_ptr, bytes_can_read);
        size -= bytes_can_read;
        dest_byte += bytes_can_read;
        handle->dma.rw_pos += bytes_can_read;
        if (bytes_read) {
            (*bytes_read) += bytes_can_read;
        }
    }
    xSemaphoreGive(handle->binary);

    return ret;
}

esp_err_t i2s_channel_tune_rate(i2s_chan_handle_t handle, const i2s_tuning_config_t *tune_cfg, i2s_tuning_info_t *tune_info)
{
    esp_err_t ret = ESP_OK;

    /** We tune the sample rate via the MCLK clock.
     *  Because the sample rate is decided by MCLK eventually,
     *  and MCLK has a higher resolution which can be tuned more precisely.
     */

    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "NULL pointer");
    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    i2s_chan_handle_t owner = i2s_recomb_get_owner(handle);
    ESP_GOTO_ON_FALSE(!owner->is_external, ESP_ERR_NOT_SUPPORTED, err_unlock,
                      TAG, "Not support to tune rate for external mclk");

    /* If no tuning configuration given, just return the current information */
    if (tune_cfg == NULL) {
        goto result;
    }
    ESP_GOTO_ON_FALSE(!i2s_recomb_is_forked(handle), ESP_ERR_INVALID_ARG, err_unlock,
                      TAG, "rate tuning is not supported on a forked RX channel");
    ESP_GOTO_ON_ERROR(i2s_channel_check_reconfig_state(handle), err_unlock, TAG,
                      "invalid state for rate tuning");
    ESP_GOTO_ON_FALSE(tune_cfg->max_delta_mclk >= tune_cfg->min_delta_mclk,
                      ESP_ERR_INVALID_ARG, err_unlock, TAG, "invalid range");

    uint32_t new_mclk = 0;

    /* Get the new MCLK according to the tuning operation */
    switch (tune_cfg->tune_mode) {
    case I2S_TUNING_MODE_ADDSUB:
        new_mclk = handle->curr_mclk_hz + tune_cfg->tune_mclk_val;
        break;
    case I2S_TUNING_MODE_SET:
        new_mclk = tune_cfg->tune_mclk_val;
        break;
    case I2S_TUNING_MODE_RESET:
        new_mclk = handle->origin_mclk_hz;
        break;
    default:
        ret = ESP_ERR_INVALID_ARG;
        goto err_unlock;
    }
    /* Check if the tuned mclk is within the supposed range */
    if ((int32_t)new_mclk - (int32_t)handle->origin_mclk_hz > tune_cfg->max_delta_mclk) {
        new_mclk = handle->origin_mclk_hz + tune_cfg->max_delta_mclk;
    } else if ((int32_t)new_mclk - (int32_t)handle->origin_mclk_hz < tune_cfg->min_delta_mclk) {
        new_mclk = handle->origin_mclk_hz + tune_cfg->min_delta_mclk;
    }
    uint32_t new_sclk_hz = handle->sclk_hz;
#if SOC_I2S_SUPPORTS_APLL
    i2s_apll_operation_t apll_operation = {};
#endif
    bool duplex_slave = handle->controller->full_duplex && handle->role == I2S_ROLE_SLAVE;
    if (duplex_slave) {
#if SOC_I2S_HW_VERSION_1
        ESP_LOGW(TAG, "tuning a duplex slave also changes the MCLK of its master because HW v1 shares the MCLK divider");
#else
        ESP_LOGW(TAG, "tuning a duplex slave only changes its local divider and does not change shared BCLK/WS");
#endif
    }
#if SOC_I2S_SUPPORTS_APLL
    if (handle->clk_src == I2S_CLK_SRC_APLL) {
        if (!duplex_slave) {
            if (handle->apll_adjustable && i2s_apll_is_controller_managed(handle)) {
                ESP_GOTO_ON_ERROR(i2s_apll_controller_operation_begin(handle, &apll_operation),
                                  err, TAG, "APLL operation prepare failed");
                apll_operation.keep_divider = true;
            }
            ESP_GOTO_ON_ERROR(i2s_apll_resolve_freq(handle, handle->apll_adjustable, new_mclk,
                                                    &apll_operation, &new_sclk_hz),
                              err, TAG, "APLL frequency update failed");
        }
    }
#endif
    /* Calculate the new divider */
    hal_utils_clk_div_t mclk_div = {};
    i2s_hal_calc_mclk_precise_division(new_sclk_hz, new_mclk, &mclk_div);
    /* mclk_div = sclk / mclk >= 2 */
    if (mclk_div.integer < 2) {
        ret = ESP_ERR_INVALID_ARG;
        goto err;
    }
    /* Set the new divider for MCLK */
    PERIPH_RCC_ATOMIC() {
        if (handle->dir == I2S_DIR_TX) {
            i2s_ll_tx_set_mclk(handle->controller->hal.dev, &mclk_div);
#if SOC_I2S_HW_VERSION_2
            i2s_ll_tx_update(handle->controller->hal.dev);
#endif
        } else {
            i2s_ll_rx_set_mclk(handle->controller->hal.dev, &mclk_div);
#if SOC_I2S_HW_VERSION_2
            i2s_ll_rx_update(handle->controller->hal.dev);
#endif
        }
    }
    /* Save the current mclk frequency */
    handle->sclk_hz = new_sclk_hz;
#if SOC_I2S_SUPPORTS_APLL
    if (handle->clk_src == I2S_CLK_SRC_APLL) {
        i2s_apll_operation_commit(handle, &apll_operation);
    }
#endif
    handle->curr_mclk_hz = (uint32_t)(((uint64_t)new_sclk_hz * mclk_div.denominator) /
                                      (mclk_div.integer * mclk_div.denominator + mclk_div.numerator));
#if SOC_I2S_HW_VERSION_1
    /* TX and RX share the MCLK divider on HW v1 */
    if (handle->controller->full_duplex) {
        i2s_channel_get_peer(handle)->curr_mclk_hz = handle->curr_mclk_hz;
    }
#endif
result:
    /* Assign the information if needed */
    if (tune_info) {
        tune_info->curr_mclk_hz = owner->curr_mclk_hz;
        tune_info->delta_mclk_hz = (int32_t)owner->curr_mclk_hz - (int32_t)owner->origin_mclk_hz;
        /* water_mark reflects DMA buffer occupancy of the specified channel handle. */
        if (I2S_CHANNEL_USES_DMA(handle) && handle->dma.buf_size > 0 && handle->msg_queue) {
            uint32_t tot_size = handle->dma.buf_size * handle->dma.desc_num;
            uint32_t used_size = 0;
            if (handle->dir == I2S_DIR_TX) {
                used_size = uxQueueSpacesAvailable(handle->msg_queue) * handle->dma.buf_size + handle->dma.rw_pos;
            } else {
                used_size = uxQueueMessagesWaiting(handle->msg_queue) * handle->dma.buf_size + handle->dma.buf_size - handle->dma.rw_pos;
            }
            tune_info->water_mark = used_size * 100 / tot_size;
        } else {
            tune_info->water_mark = 0;
        }
    }
    i2s_channel_unlock(locked_controller);
    return ret;

err:
#if SOC_I2S_SUPPORTS_APLL
    i2s_apll_operation_abort(handle, &apll_operation);
#endif
err_unlock:
    i2s_channel_unlock(locked_controller);
    return ret;
}

/* Undo interrupt connections made by an initialization attempt that did not commit. */
void i2s_deinit_channel_intr(i2s_chan_handle_t handle)
{
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    if (handle->i2s_intr) {
        esp_intr_disable(handle->i2s_intr);
        esp_intr_free(handle->i2s_intr);
        handle->i2s_intr = NULL;
        handle->tx_fifo_sync_enabled = false;
    }
#endif
#if SOC_GDMA_SUPPORTED
    if (handle->dma.dma_chan && handle->dma.connected) {
        gdma_disconnect(handle->dma.dma_chan);
        handle->dma.connected = false;
    }
#else
    if (handle->dma.dma_chan) {
        esp_intr_free(handle->dma.dma_chan);
        handle->dma.dma_chan = NULL;
    }
#endif
}

#if SOC_I2S_SUPPORTS_TX_SYNC_CNT
__attribute__((always_inline))
static inline esp_err_t i2s_check_tx_handle(i2s_chan_handle_t tx_handle)
{
    I2S_NULL_POINTER_CHECK(TAG, tx_handle);
    ESP_RETURN_ON_FALSE(tx_handle->dir == I2S_DIR_TX, ESP_ERR_INVALID_ARG, TAG, "channel is not TX");
    return ESP_OK;
}

#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
__attribute__((always_inline))
static inline int32_t i2s_sign_extend_sync_diff(uint32_t diff)
{
    return (diff & BIT(30)) ? (int32_t)(diff | BIT(31)) : (int32_t)diff;
}
#endif

esp_err_t i2s_channel_get_sync_count(i2s_chan_handle_t tx_handle, i2s_sync_count_t *count, bool reset)
{
    ESP_RETURN_ON_ERROR(i2s_check_tx_handle(tx_handle), TAG, "invalid TX handle");
    I2S_NULL_POINTER_CHECK(TAG, count);
    i2s_dev_t *hw = tx_handle->controller->hal.dev;
    count->bclk_count = i2s_ll_tx_get_bclk_sync_count(hw);
    count->fifo_count = i2s_ll_tx_get_fifo_sync_count(hw);
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    count->diff_count = i2s_sign_extend_sync_diff(i2s_ll_tx_get_fifo_sync_diff_count(hw));
#endif
    if (reset) {
        i2s_ll_tx_reset_bclk_sync_counter(hw);
        i2s_ll_tx_reset_fifo_sync_counter(hw);
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
        i2s_ll_tx_reset_fifo_sync_diff_counter(hw);
#endif
    }
    return ESP_OK;
}

#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
#if CONFIG_I2S_ISR_IRAM_SAFE
#define I2S_ISR_HANDLER_ATTR    IRAM_ATTR
#else
#define I2S_ISR_HANDLER_ATTR
#endif

static I2S_ISR_HANDLER_ATTR void i2s_isr_handler(void *args)
{
    i2s_chan_handle_t handle = (i2s_chan_handle_t)args;
    i2s_dev_t *hw = handle->controller->hal.dev;

    if (i2s_ll_get_interrupt_status(hw, I2S_LL_TX_SYNC_INT_EVENT)) {
        i2s_sync_event_data_t evt = {
            .diff_count = i2s_sign_extend_sync_diff(i2s_ll_tx_get_fifo_sync_diff_count(hw)),
        };
        i2s_ll_tx_reset_fifo_sync_diff_counter(hw);
        i2s_ll_clear_interrupt_status(hw, I2S_LL_TX_SYNC_INT_EVENT);

        if (handle->on_tx_sync && handle->on_tx_sync(handle, &evt, handle->sync_user_data)) {
            portYIELD_FROM_ISR();
        }
    }
}

static void s_i2s_channel_update_tx_sync_callback(i2s_chan_handle_t tx_handle,
                                                  i2s_tx_fifo_sync_callback_t cb,
                                                  void *user_data)
{
    portENTER_CRITICAL(&g_i2s.spinlock);
    if (cb) {
        tx_handle->on_tx_sync = cb;
        tx_handle->sync_user_data = user_data;
    } else {
        tx_handle->on_tx_sync = NULL;
        tx_handle->sync_user_data = NULL;
    }
    portEXIT_CRITICAL(&g_i2s.spinlock);
}

esp_err_t i2s_init_i2s_intr(i2s_chan_handle_t handle)
{
    esp_err_t ret = ESP_OK;
    ESP_RETURN_ON_ERROR(i2s_check_tx_handle(handle), TAG, "invalid TX handle");
    if (handle->i2s_intr) {
        return ESP_OK;
    }

    i2s_dev_t *hw = handle->controller->hal.dev;
    int port_id = handle->controller->id;
    int intr_flag = handle->intr_prio_flags;
#if CONFIG_I2S_ISR_IRAM_SAFE
    intr_flag |= ESP_INTR_FLAG_IRAM;
#endif

    i2s_ll_enable_interrupt(hw, I2S_LL_TX_SYNC_INT_EVENT, false);
    i2s_ll_clear_interrupt_status(hw, I2S_LL_TX_SYNC_INT_EVENT);
    ret = esp_intr_alloc_intrstatus(i2s_periph_signal[port_id].irq, intr_flag,
                                    (uint32_t)i2s_ll_get_interrupt_status_reg(hw),
                                    I2S_LL_TX_SYNC_INT_EVENT, i2s_isr_handler, handle,
                                    &handle->i2s_intr);
    ESP_RETURN_ON_ERROR(ret, TAG, "allocate I2S interrupt failed");
    ret = esp_intr_enable(handle->i2s_intr);
    if (ret != ESP_OK) {
        esp_intr_free(handle->i2s_intr);
        handle->i2s_intr = NULL;
        return ret;
    }
    return ESP_OK;
}

esp_err_t i2s_channel_config_tx_fifo_sync(i2s_chan_handle_t tx_handle, const i2s_tx_fifo_sync_config_t *config)
{
    esp_err_t ret = ESP_OK;
    ESP_RETURN_ON_ERROR(i2s_check_tx_handle(tx_handle), TAG, "invalid TX handle");
    I2S_NULL_POINTER_CHECK(TAG, config);
    ESP_RETURN_ON_FALSE(config->auto_suppl_thresh < config->manual_suppl_thresh,
                        ESP_ERR_INVALID_ARG, TAG,
                        "auto_suppl_thresh must be smaller than manual_suppl_thresh");

    i2s_controller_t *locked_controller = i2s_channel_lock(tx_handle);
    i2s_dev_t *hw = locked_controller->hal.dev;
    portENTER_CRITICAL(&g_i2s.spinlock);
    if (tx_handle->tx_fifo_sync_enabled) {
        portEXIT_CRITICAL(&g_i2s.spinlock);
        ESP_LOGE(TAG, "TX FIFO sync is enabled");
        ret = ESP_ERR_INVALID_STATE;
        goto err;
    }
    i2s_ll_tx_set_etm_sync_ideal_cnt(hw, config->ideal_cnt);
    i2s_ll_tx_set_fifo_sync_diff_counter_manual_threshold(hw, config->manual_suppl_thresh);
    i2s_ll_tx_set_fifo_sync_diff_counter_auto_threshold(hw, config->auto_suppl_thresh);
    i2s_ll_tx_set_hw_fifo_sync_suppl_mode(hw, config->suppl_mode);
    if (config->suppl_mode == I2S_TX_FIFO_SYNC_SUPPL_MODE_STATIC_DATA) {
        i2s_ll_tx_set_hw_fifo_sync_static_suppl_data(hw, config->suppl_data);
    }
    i2s_ll_tx_enable_hw_fifo_sync(hw, false);
    i2s_ll_tx_update(hw);
    tx_handle->tx_fifo_sync_configured = true;
    portEXIT_CRITICAL(&g_i2s.spinlock);
err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_enable_tx_fifo_sync(i2s_chan_handle_t tx_handle, bool enable)
{
    ESP_RETURN_ON_ERROR(i2s_check_tx_handle(tx_handle), TAG, "invalid TX handle");
    ESP_RETURN_ON_FALSE(tx_handle->tx_fifo_sync_configured, ESP_ERR_INVALID_STATE, TAG, "TX FIFO sync not configured");
    ESP_RETURN_ON_FALSE(tx_handle->i2s_intr, ESP_ERR_INVALID_STATE, TAG, "TX FIFO sync interrupt not initialized");

    i2s_dev_t *hw = tx_handle->controller->hal.dev;
    portENTER_CRITICAL(&g_i2s.spinlock);
    i2s_ll_tx_enable_hw_fifo_sync(hw, enable);
    if (enable) {
        i2s_ll_tx_reset_fifo_sync_counter(hw);
        i2s_ll_tx_reset_bclk_sync_counter(hw);
        i2s_ll_tx_reset_fifo_sync_diff_counter(hw);
        i2s_ll_clear_interrupt_status(hw, I2S_LL_TX_SYNC_INT_EVENT);
        i2s_ll_enable_interrupt(hw, I2S_LL_TX_SYNC_INT_EVENT, true);
    } else {
        i2s_ll_enable_interrupt(hw, I2S_LL_TX_SYNC_INT_EVENT, false);
    }
    i2s_ll_tx_update(hw);
    tx_handle->tx_fifo_sync_enabled = enable;
    portEXIT_CRITICAL(&g_i2s.spinlock);
    return ESP_OK;
}

#endif // SOC_I2S_SUPPORTS_TX_FIFO_SYNC
#endif // SOC_I2S_SUPPORTS_TX_SYNC_CNT
