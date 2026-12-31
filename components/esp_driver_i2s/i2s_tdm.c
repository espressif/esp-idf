/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

#if CONFIG_I2S_ENABLE_DEBUG_LOG
// The local log level must be defined before including esp_log.h
// Set the maximum log level for this source file
#define LOG_LOCAL_LEVEL ESP_LOG_DEBUG
#endif

#include "hal/i2s_hal.h"
#include "hal/i2s_types.h"
#include "driver/gpio.h"
#include "driver/i2s_tdm.h"
#include "i2s_private.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_intr_alloc.h"
#include "esp_check.h"

const static char *TAG = "i2s_tdm";

/* Derive and validate the TDM BCLK/MCLK requirements without acquiring a clock source or writing hardware. */
static esp_err_t i2s_tdm_prepare_clock(i2s_chan_handle_t handle, const i2s_tdm_clk_config_t *clk_cfg,
                                       i2s_hal_clock_info_t *clk_info)
{
    uint32_t rate = clk_cfg->sample_rate_hz;
    i2s_tdm_slot_config_t *slot_cfg = &((i2s_tdm_config_t *)(handle->mode_info))->slot_cfg;
    uint32_t slot_bits = slot_cfg->slot_bit_width;
    uint64_t expected_bclk = (uint64_t)rate * handle->total_slot * slot_bits;
    ESP_RETURN_ON_FALSE(expected_bclk && expected_bclk <= UINT32_MAX, ESP_ERR_INVALID_ARG, TAG,
                        "BCLK frequency is out of range");
    clk_info->bclk = (uint32_t)expected_bclk;
    /* Calculate multiple
     * Fmclk = bck_div*fbck = fsclk/(mclk_div+b/a) */
    if (handle->role == I2S_ROLE_MASTER || handle->full_duplex_slave) {
        uint64_t expected_mclk = (uint64_t)rate * clk_cfg->mclk_multiple;
        ESP_RETURN_ON_FALSE(expected_mclk && expected_mclk <= UINT32_MAX, ESP_ERR_INVALID_ARG, TAG,
                            "MCLK frequency is out of range");
        clk_info->mclk = (uint32_t)expected_mclk;
        clk_info->bclk_div = clk_info->mclk / clk_info->bclk;
        /* While RECEIVING multiple slots, the data will go wrong if the bclk_div is equal or smaller than 2 */
        if (clk_info->bclk_div <= 2) {
            clk_info->bclk_div = 3;
            expected_mclk = (uint64_t)clk_info->bclk * clk_info->bclk_div;
            ESP_RETURN_ON_FALSE(expected_mclk <= UINT32_MAX, ESP_ERR_INVALID_ARG, TAG,
                                "adjusted MCLK frequency is out of range");
            clk_info->mclk = (uint32_t)expected_mclk;
            ESP_LOGW(TAG, "the current mclk multiple is too small, adjust the mclk multiple to %"PRIu32, clk_info->mclk / rate);
        }
        if (clk_info->mclk % clk_info->bclk != 0) {
            ESP_LOGW(TAG, "the current mclk multiple cannot perform integer division (slot_num: %"PRIu32", slot_bits: %"PRIu32")", handle->total_slot, slot_bits);
        }
        /* As an internal full-duplex slave, the BCLK/WS are looped back from the on-chip master, but the slave logic
         * still needs enough MCLK/BCLK ratio to sample correctly. Measured minimums: TX slave >= 6, RX slave >= 4. */
        if (handle->full_duplex_slave) {
            uint32_t min_bclk_div = handle->dir == I2S_DIR_TX ? 6 : 4;
            if (clk_info->bclk_div < min_bclk_div) {
                ESP_LOGW(TAG, "the mclk/bclk ratio %"PRIu32" is too small for the full-duplex %s slave (min %"PRIu32"), "
                         "data might be sampled incorrectly, please increase mclk_multiple",
                         clk_info->bclk_div, handle->dir == I2S_DIR_TX ? "tx" : "rx", min_bclk_div);
            }
        }
    } else {
        if (clk_cfg->bclk_div < 8) {
            ESP_LOGW(TAG, "the current bclk division is too small, adjust the bclk division to 8");
            clk_info->bclk_div = 8;
        } else {
            clk_info->bclk_div = clk_cfg->bclk_div;
        }
        uint64_t expected_mclk = (uint64_t)clk_info->bclk * clk_info->bclk_div;
        ESP_RETURN_ON_FALSE(expected_mclk && expected_mclk <= UINT32_MAX, ESP_ERR_INVALID_ARG, TAG,
                            "MCLK frequency is out of range");
        clk_info->mclk = (uint32_t)expected_mclk;
    }
    return ESP_OK;
}

/* Prepare the source-clock transaction, validate its dividers, then apply and commit the TDM clock configuration. */
static esp_err_t i2s_tdm_set_clock(i2s_chan_handle_t handle, const i2s_tdm_clk_config_t *clk_cfg)
{
    esp_err_t ret = ESP_OK;
    i2s_tdm_config_t *tdm_cfg = (i2s_tdm_config_t *)(handle->mode_info);

    i2s_hal_clock_info_t clk_info = {};
    i2s_clock_src_transaction_t clock_transaction = {};

    // Calculate the requested clocks before acquiring or modifying the selected source
    ESP_GOTO_ON_ERROR(i2s_tdm_prepare_clock(handle, clk_cfg, &clk_info),
                      err, TAG, "clock request calculation failed");
    bool clk_src_adjustable = !clk_cfg->flags.clk_src_fixed;
    ESP_GOTO_ON_ERROR(i2s_clock_src_acquire(handle, clk_cfg->clk_src,
                                            clk_src_adjustable, &clock_transaction),
                      err, TAG, "clock source acquire failed");
    handle->is_external = clk_cfg->clk_src == I2S_CLK_SRC_EXTERNAL;
    if (handle->is_external) {
        clk_info.sclk = clk_cfg->ext_clk_freq_hz;
    } else {
        ESP_GOTO_ON_ERROR(i2s_resolve_source_clk_freq(handle, clk_cfg->clk_src,
                                                      clk_src_adjustable, clk_info.mclk,
                                                      &clock_transaction, &clk_info.sclk),
                          err, TAG, "source clock frequency get failed");
    }
    float min_mclk_div = handle->is_external ? 0.99 : 1.99;
    clk_info.mclk_div = clk_info.sclk / clk_info.mclk;
    ESP_GOTO_ON_FALSE((float)clk_info.sclk > clk_info.mclk * min_mclk_div,
                      ESP_ERR_INVALID_ARG, err, TAG,
                      "sample rate is too large, sclk: %"PRIu32" Hz, mclk: %"PRIu32" Hz",
                      clk_info.sclk, clk_info.mclk);
    ESP_GOTO_ON_FALSE(clk_info.mclk_div < I2S_LL_CLK_FRAC_DIV_N_MAX,
                      ESP_ERR_INVALID_ARG, err, TAG, "sample rate is too small");

    hal_utils_clk_div_t ret_mclk_div = {};
    i2s_hal_calc_mclk_precise_division(clk_info.sclk, clk_info.mclk, &ret_mclk_div);
    uint64_t tmp_div = (uint64_t)ret_mclk_div.integer * ret_mclk_div.denominator + ret_mclk_div.numerator;
    ESP_GOTO_ON_FALSE(tmp_div != 0 && ret_mclk_div.denominator != 0, ESP_ERR_INVALID_ARG, err, TAG, "invalid mclk division result");

    portENTER_CRITICAL(&g_i2s.spinlock);
    /* Set clock configurations in HAL*/
    PERIPH_RCC_ATOMIC() {
        if (handle->dir == I2S_DIR_TX) {
            i2s_hal_set_tx_clock(&handle->controller->hal, &clk_info, clk_cfg->clk_src, &ret_mclk_div);
        } else {
            i2s_hal_set_rx_clock(&handle->controller->hal, &clk_info, clk_cfg->clk_src, &ret_mclk_div);
        }
    }
    portEXIT_CRITICAL(&g_i2s.spinlock);

    /* Update the mode info: clock configuration */
    i2s_clock_src_commit(handle, &clock_transaction);
    if (&(tdm_cfg->clk_cfg) != clk_cfg) {
        memcpy(&(tdm_cfg->clk_cfg), clk_cfg, sizeof(i2s_tdm_clk_config_t));
    }
    handle->clk_src = clk_cfg->clk_src;
    handle->sclk_hz = clk_info.sclk;
    handle->target_mclk_hz = clk_info.mclk;
    handle->origin_mclk_hz = ((uint64_t)clk_info.sclk * ret_mclk_div.denominator) / tmp_div;
    handle->curr_mclk_hz = handle->origin_mclk_hz;
    handle->bclk_hz = clk_info.bclk;

    ESP_LOGD(TAG, "Clock division info: [sclk] %"PRIu32" Hz [mdiv] %"PRIu32" %"PRIu32"/%"PRIu32" [mclk] %"PRIu32" Hz [bdiv] %d [bclk] %"PRIu32" Hz",
             clk_info.sclk, ret_mclk_div.integer, ret_mclk_div.numerator, ret_mclk_div.denominator, handle->origin_mclk_hz, clk_info.bclk_div, clk_info.bclk);

    return ret;

err: {
        esp_err_t abort_ret = i2s_clock_src_abort(handle, &clock_transaction);
        return abort_ret == ESP_OK ? ret : abort_ret;
    }
}

static esp_err_t s_i2s_tdm_normalize_slot_config(const i2s_tdm_slot_config_t *slot_cfg, i2s_tdm_slot_config_t *normalized_slot_cfg)
{
    ESP_RETURN_ON_FALSE(slot_cfg->slot_mask, ESP_ERR_INVALID_ARG, TAG, "At least one channel should be enabled");

    *normalized_slot_cfg = *slot_cfg;
    /* 1. Normalize the slot bit width */
    normalized_slot_cfg->slot_bit_width = (int)normalized_slot_cfg->slot_bit_width < (int)normalized_slot_cfg->data_bit_width ?
                                          normalized_slot_cfg->data_bit_width : normalized_slot_cfg->slot_bit_width;

    /* 2. Normalize the total slot number */
    uint32_t max_slot_num = 32 - __builtin_clz(normalized_slot_cfg->slot_mask);
    normalized_slot_cfg->total_slot = normalized_slot_cfg->total_slot < max_slot_num ? max_slot_num : normalized_slot_cfg->total_slot;
    // At least two slots in a frame if not using PCM short format
    normalized_slot_cfg->total_slot = ((normalized_slot_cfg->total_slot < 2) && (normalized_slot_cfg->ws_width != 1)) ? 2 : normalized_slot_cfg->total_slot;

    /* 3. Normalize the ws width */
    normalized_slot_cfg->ws_width = normalized_slot_cfg->ws_width == I2S_TDM_AUTO_WS_WIDTH ?
                                    normalized_slot_cfg->total_slot * normalized_slot_cfg->slot_bit_width / 2 : normalized_slot_cfg->ws_width;

    return ESP_OK;
}

static esp_err_t i2s_tdm_validate_slot_config(const i2s_tdm_slot_config_t *slot_cfg,
                                              i2s_tdm_slot_config_t *norm_slot_cfg)
{
    ESP_RETURN_ON_ERROR(s_i2s_tdm_normalize_slot_config(slot_cfg, norm_slot_cfg), TAG, "invalid slot configuration");
    uint32_t slot_bits = norm_slot_cfg->slot_bit_width;
    ESP_RETURN_ON_FALSE(norm_slot_cfg->total_slot * slot_bits <= I2S_LL_SLOT_FRAME_BIT_MAX, ESP_ERR_INVALID_ARG, TAG,
                        "total slots(%"PRIu32") * slot_bit_width(%"PRIu32") exceeds the maximum %d",
                        norm_slot_cfg->total_slot, slot_bits, (int)I2S_LL_SLOT_FRAME_BIT_MAX);
    return ESP_OK;
}

static void i2s_tdm_apply_slot_hw(i2s_chan_handle_t handle, const i2s_tdm_slot_config_t *norm_slot_cfg)
{
    handle->active_slot = norm_slot_cfg->slot_mode == I2S_SLOT_MODE_MONO ? 1 : __builtin_popcount(norm_slot_cfg->slot_mask);
    handle->total_slot = norm_slot_cfg->total_slot;
    /* Share bck and ws signal in full-duplex mode */
    i2s_ll_share_bck_ws(handle->controller->hal.dev, handle->controller->full_duplex);
    bool is_slave = handle->role == I2S_ROLE_SLAVE;

    portENTER_CRITICAL(&g_i2s.spinlock);
    /* Configure the hardware to apply TDM format */
    if (handle->dir == I2S_DIR_TX) {
        i2s_hal_tdm_set_tx_slot(&(handle->controller->hal), is_slave, (i2s_hal_slot_config_t *)norm_slot_cfg);
    } else {
        i2s_hal_tdm_set_rx_slot(&(handle->controller->hal), is_slave, (i2s_hal_slot_config_t *)norm_slot_cfg);
    }
    portEXIT_CRITICAL(&g_i2s.spinlock);

    /* Update the mode info: slot configuration */
    i2s_tdm_config_t *tdm_cfg = (i2s_tdm_config_t *)(handle->mode_info);
    memcpy(&(tdm_cfg->slot_cfg), norm_slot_cfg, sizeof(i2s_tdm_slot_config_t));
}

static esp_err_t i2s_tdm_set_slot(i2s_chan_handle_t handle, const i2s_tdm_slot_config_t *slot_cfg)
{
    i2s_tdm_slot_config_t norm_slot_cfg = {};
    ESP_RETURN_ON_ERROR(i2s_tdm_validate_slot_config(slot_cfg, &norm_slot_cfg), TAG, "invalid slot configuration");
    /* i2s_get_buf_size() relies on handle->active_slot */
    handle->active_slot = norm_slot_cfg.slot_mode == I2S_SLOT_MODE_MONO ? 1 : __builtin_popcount(norm_slot_cfg.slot_mask);
    uint32_t buf_size = i2s_get_buf_size(handle, norm_slot_cfg.data_bit_width, handle->dma.frame_num);
    ESP_RETURN_ON_FALSE(buf_size != 0, ESP_ERR_INVALID_ARG, TAG, "invalid data_bit_width");
    /* The DMA buffer need to re-allocate if the buffer size changed.
     * Skip when GDMA is not the data path (e.g. Bluetooth destination), since the channel never owns a DMA buffer. */
    if (handle->destination == I2S_DESTINATION_DMA && handle->dma.buf_size != buf_size) {
        ESP_RETURN_ON_ERROR(i2s_free_dma_resources(handle), TAG, "failed to free the old dma resources");
        ESP_RETURN_ON_ERROR(i2s_alloc_dma_resources(handle, buf_size),
                            TAG, "allocate dma resources failed");
    }
    i2s_tdm_apply_slot_hw(handle, &norm_slot_cfg);
    return ESP_OK;
}

static esp_err_t i2s_tdm_set_gpio(i2s_chan_handle_t handle, const i2s_tdm_gpio_config_t *gpio_cfg)
{
    int id = handle->controller->id;

    /* Check validity of selected pins */
    ESP_RETURN_ON_FALSE((gpio_cfg->bclk == -1 || GPIO_IS_VALID_GPIO(gpio_cfg->bclk)),
                        ESP_ERR_INVALID_ARG, TAG, "bclk invalid");
    ESP_RETURN_ON_FALSE((gpio_cfg->ws   == -1 || GPIO_IS_VALID_GPIO(gpio_cfg->ws)),
                        ESP_ERR_INVALID_ARG, TAG, "ws invalid");
    i2s_tdm_config_t *tdm_cfg = (i2s_tdm_config_t *)(handle->mode_info);
    /* Loopback if dout = din */
    if (gpio_cfg->dout != -1 &&
            gpio_cfg->dout == gpio_cfg->din) {
        i2s_gpio_loopback_set(handle, gpio_cfg->dout, i2s_periph_signal[id].data_out_sig, i2s_periph_signal[id].data_in_sig);
    } else if (handle->dir == I2S_DIR_TX) {
        /* Set data output GPIO */
        i2s_gpio_check_and_set(handle, gpio_cfg->dout, i2s_periph_signal[id].data_out_sig, false, false);
    } else {
        /* Set data input GPIO */
        i2s_gpio_check_and_set(handle, gpio_cfg->din, i2s_periph_signal[id].data_in_sig, true, false);
    }

    /* Set mclk pin */
    ESP_RETURN_ON_ERROR(i2s_check_set_mclk(handle, id, gpio_cfg->mclk, tdm_cfg->clk_cfg.clk_src, gpio_cfg->invert_flags.mclk_inv), TAG, "mclk config failed");

#if SOC_I2S_HW_VERSION_2
    /* Bind the MCLK signal to the TX or RX clock source */
    if (!handle->controller->full_duplex) {
        if (handle->dir == I2S_DIR_TX) {
            PERIPH_RCC_ATOMIC() {
                i2s_ll_mclk_bind_to_tx_clk(handle->controller->hal.dev);
            }
        } else {
            PERIPH_RCC_ATOMIC() {
                i2s_ll_mclk_bind_to_rx_clk(handle->controller->hal.dev);
            }
        }
    } else if (handle->role == I2S_ROLE_MASTER) {
        if (handle->dir == I2S_DIR_TX) {
            PERIPH_RCC_ATOMIC() {
                i2s_ll_mclk_bind_to_tx_clk(handle->controller->hal.dev);
            }
        } else {
            PERIPH_RCC_ATOMIC() {
                i2s_ll_mclk_bind_to_rx_clk(handle->controller->hal.dev);
            }
        }
    }
#endif

    uint32_t ws_sig = 0;
    uint32_t bck_sig = 0;
    bool is_input = handle->role == I2S_ROLE_SLAVE;
    if (handle->role == I2S_ROLE_SLAVE) {
        // Assign slave signals
        if (handle->dir == I2S_DIR_TX) {
            ws_sig = i2s_periph_signal[id].s_tx_ws_sig;
            bck_sig = i2s_periph_signal[id].s_tx_bck_sig;
        } else {
            ws_sig = i2s_periph_signal[id].s_rx_ws_sig;
            bck_sig = i2s_periph_signal[id].s_rx_bck_sig;
        }
    } else {
        // Assign master signals
        if (handle->dir == I2S_DIR_TX) {
            ws_sig = i2s_periph_signal[id].m_tx_ws_sig;
            bck_sig = i2s_periph_signal[id].m_tx_bck_sig;
        } else {
            ws_sig = i2s_periph_signal[id].m_rx_ws_sig;
            bck_sig = i2s_periph_signal[id].m_rx_bck_sig;
        }
    }
    i2s_gpio_check_and_set(handle, gpio_cfg->ws, ws_sig, is_input, gpio_cfg->invert_flags.ws_inv);
    i2s_gpio_check_and_set(handle, gpio_cfg->bclk, bck_sig, is_input, gpio_cfg->invert_flags.bclk_inv);

    /* Update the mode info: gpio configuration */
    memcpy(&(tdm_cfg->gpio_cfg), gpio_cfg, sizeof(i2s_tdm_gpio_config_t));

    return ESP_OK;
}

static esp_err_t s_i2s_channel_try_to_constitute_tdm_duplex(i2s_chan_handle_t handle, const i2s_tdm_config_t *tdm_cfg)
{
    /* Build the duplex candidate from the current channel's configuration */
    i2s_duplex_candidate_t candidate = {0};
    candidate.ws_pin = tdm_cfg->gpio_cfg.ws;
    candidate.bclk_pin = tdm_cfg->gpio_cfg.bclk;
    candidate.sample_rate_hz = tdm_cfg->clk_cfg.sample_rate_hz;
    candidate.clk_src = tdm_cfg->clk_cfg.clk_src;
    candidate.bclk_inv = tdm_cfg->gpio_cfg.invert_flags.bclk_inv;
    candidate.ws_inv = tdm_cfg->gpio_cfg.invert_flags.ws_inv;
    i2s_tdm_slot_config_t norm_slot = {};
    ESP_RETURN_ON_ERROR(s_i2s_tdm_normalize_slot_config(&tdm_cfg->slot_cfg, &norm_slot), TAG, "invalid slot configuration");
    candidate.total_frame_bits = norm_slot.total_slot * norm_slot.slot_bit_width;

    i2s_channel_try_to_constitute_duplex(handle, &candidate);
    return ESP_OK;
}

esp_err_t i2s_channel_init_tdm_mode(i2s_chan_handle_t handle, const i2s_tdm_config_t *tdm_cfg)
{
#if CONFIG_I2S_ENABLE_DEBUG_LOG
    esp_log_level_set(TAG, ESP_LOG_DEBUG);
#endif
    I2S_NULL_POINTER_CHECK(TAG, handle);
    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    bool clock_configured = false;
    bool init_started = false;
    bool was_full_duplex = handle->controller->full_duplex;
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_REGISTER, ESP_ERR_INVALID_STATE, err, TAG, "the channel has initialized already");
    ESP_GOTO_ON_ERROR(i2s_channel_check_init_state(handle), err, TAG, "invalid peer state for initialization");
    init_started = true;
    handle->mode = I2S_COMM_MODE_TDM;
    /* Allocate memory for storing the configurations of TDM mode */
    if (handle->mode_info) {
        free(handle->mode_info);
    }
    handle->mode_info = calloc(1, sizeof(i2s_tdm_config_t));
    ESP_GOTO_ON_FALSE(handle->mode_info, ESP_ERR_NO_MEM, err, TAG, "no memory for storing the configurations");
    /* Try to constitute full-duplex mode if the TDM configuration is totally same as another channel */
    ESP_GOTO_ON_ERROR(s_i2s_channel_try_to_constitute_tdm_duplex(handle, tdm_cfg), err, TAG, "failed to constitute full-duplex mode");
    /* DMA alignment must be known before allocating buffers in set_slot */
    if (I2S_CHANNEL_USES_DMA(handle)) {
        ESP_GOTO_ON_ERROR(i2s_prepare_dma(handle), err, TAG, "prepare dma failed");
    }
    /* i2s_set_tdm_slot should be called before i2s_set_tdm_clock while initializing, because clock is relay on the slot */
    ESP_GOTO_ON_ERROR(i2s_tdm_set_slot(handle, &tdm_cfg->slot_cfg), err, TAG, "initialize channel failed while setting slot");
    ESP_GOTO_ON_ERROR(i2s_tdm_set_clock(handle, &tdm_cfg->clk_cfg), err, TAG, "initialize channel failed while setting clock");
    clock_configured = true;
    /* i2s_tdm_set_gpio should be called after i2s_tdm_set_clock as mclk relies on the clock source */
    ESP_GOTO_ON_ERROR(i2s_tdm_set_gpio(handle, &tdm_cfg->gpio_cfg), err, TAG, "initialize channel failed while setting gpio pins");
    if (I2S_CHANNEL_USES_DMA(handle)) {
        ESP_GOTO_ON_ERROR(i2s_init_dma_intr(handle, I2S_INTR_ALLOC_FLAGS), err, TAG, "initialize dma interrupt failed");
    }
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    if (handle->dir == I2S_DIR_TX) {
        ESP_GOTO_ON_ERROR(i2s_init_i2s_intr(handle), err, TAG, "initialize I2S interrupt failed");
    }
#endif

#if SOC_I2S_HW_VERSION_2
    /* Enable clock to start outputting mclk signal. Some codecs will reset once mclk stop */
    if (handle->dir == I2S_DIR_TX) {
        i2s_ll_tx_enable_tdm(handle->controller->hal.dev);
    } else {
        i2s_ll_rx_enable_tdm(handle->controller->hal.dev);
    }
#endif
    i2s_ll_set_destination(handle->controller->hal.dev, handle->dir, handle->destination);
#ifdef CONFIG_PM_ENABLE
    esp_pm_lock_type_t pm_type = i2s_select_pm_lock_type(I2S_CHANNEL_USES_DMA(handle) && handle->dma.buffer_in_psram,
                                                         tdm_cfg->clk_cfg.clk_src);
    ESP_GOTO_ON_ERROR(esp_pm_lock_create(pm_type, 0, "i2s_driver", &handle->pm_lock), err, TAG, "I2S pm lock create failed");
#endif

    /* Initialization finished, mark state as ready */
    handle->state = I2S_CHAN_STATE_READY;
    i2s_channel_unlock(locked_controller);
    ESP_LOGD(TAG, "The %s channel on I2S%d has been initialized to TDM mode successfully",
             handle->dir == I2S_DIR_TX ? "tx" : "rx", handle->controller->id);
    return ret;

err:
    if (init_started) {
        i2s_channel_rollback_init(handle, clock_configured, !was_full_duplex);
    }
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_reconfig_tdm_clock(i2s_chan_handle_t handle, const i2s_tdm_clk_config_t *clk_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, clk_cfg);

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(!i2s_recomb_is_forked(handle), ESP_ERR_INVALID_ARG, err, TAG,
                      "clock reconfiguration is not supported on a forked RX channel");
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_TDM, ESP_ERR_INVALID_ARG, err, TAG, "this handle is not working in TDM mode");
    ESP_GOTO_ON_ERROR(i2s_channel_check_reconfig_state(handle), err, TAG, "invalid state for clock reconfiguration");
    i2s_tdm_config_t *tdm_cfg = (i2s_tdm_config_t *)handle->mode_info;
    ESP_GOTO_ON_FALSE(tdm_cfg, ESP_ERR_INVALID_STATE, err, TAG, "initialization not complete");

    i2s_clock_src_t old_clk_src = tdm_cfg->clk_cfg.clk_src;
    bool old_apll_adjustable = i2s_channel_is_apll_adjustable(handle);
    ESP_GOTO_ON_ERROR(i2s_tdm_set_clock(handle, clk_cfg), err, TAG, "update clock failed");
    ESP_GOTO_ON_ERROR(i2s_channel_release_replaced_clk_src(handle, old_clk_src, old_apll_adjustable),
                      err, TAG, "clock source disable failed");

#ifdef CONFIG_PM_ENABLE
    // Create/Re-create power management lock
    if (old_clk_src != clk_cfg->clk_src) {
        ESP_GOTO_ON_ERROR(esp_pm_lock_delete(handle->pm_lock), err, TAG, "I2S delete old pm lock failed");
        esp_pm_lock_type_t pm_type = i2s_select_pm_lock_type(I2S_CHANNEL_USES_DMA(handle) && handle->dma.buffer_in_psram,
                                                             clk_cfg->clk_src);
        ESP_GOTO_ON_ERROR(esp_pm_lock_create(pm_type, 0, "i2s_driver", &handle->pm_lock), err, TAG, "I2S pm lock create failed");
    }
#endif //CONFIG_PM_ENABLE

    i2s_channel_unlock(locked_controller);

    return ESP_OK;
err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_reconfig_tdm_slot(i2s_chan_handle_t handle, const i2s_tdm_slot_config_t *slot_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, slot_cfg);

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(!i2s_recomb_is_forked(handle), ESP_ERR_INVALID_ARG, err, TAG,
                      "TDM slot reconfiguration is not supported on a forked RX channel");
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_TDM, ESP_ERR_INVALID_ARG, err, TAG, "this handle is not working in TDM mode");
    ESP_GOTO_ON_ERROR(i2s_channel_check_reconfig_state(handle), err, TAG, "invalid state for slot reconfiguration");

    i2s_tdm_config_t *tdm_cfg = (i2s_tdm_config_t *)handle->mode_info;
    ESP_GOTO_ON_FALSE(tdm_cfg, ESP_ERR_INVALID_STATE, err, TAG, "initialization not complete");

    uint32_t old_total_slot = handle->total_slot;
    uint32_t old_slot_bit_width = tdm_cfg->slot_cfg.slot_bit_width;

#if SOC_I2S_SUPPORTS_RX_RECOMB
    if (I2S_CHANNEL_RX_RECOMB_ENABLED(handle)) {
        i2s_tdm_slot_config_t norm_slot_cfg = {};
        i2s_recomb_buf_txn_t *recomb_txn = NULL;
        ESP_GOTO_ON_ERROR(i2s_tdm_validate_slot_config(slot_cfg, &norm_slot_cfg), err, TAG, "invalid slot configuration");
        ESP_GOTO_ON_ERROR(i2s_recomb_slot_reconfig_begin(handle, norm_slot_cfg.slot_mode,
                                                         (uint32_t)norm_slot_cfg.slot_mask,
                                                         norm_slot_cfg.data_bit_width, &recomb_txn),
                          err, TAG, "prepare RX recomb slot reconfiguration failed");
        if (old_total_slot * old_slot_bit_width != norm_slot_cfg.total_slot * norm_slot_cfg.slot_bit_width) {
            i2s_clock_src_t old_clk_src = tdm_cfg->clk_cfg.clk_src;
            bool old_apll_adjustable = i2s_channel_is_apll_adjustable(handle);
            handle->total_slot = norm_slot_cfg.total_slot;
            tdm_cfg->slot_cfg.slot_bit_width = norm_slot_cfg.slot_bit_width;
            ret = i2s_tdm_set_clock(handle, &tdm_cfg->clk_cfg);
            if (ret != ESP_OK) {
                handle->total_slot = old_total_slot;
                tdm_cfg->slot_cfg.slot_bit_width = old_slot_bit_width;
                i2s_recomb_slot_reconfig_abort(recomb_txn);
                ESP_LOGE(TAG, "update clock failed");
                goto err;
            }
            esp_err_t release_ret = i2s_channel_release_replaced_clk_src(handle, old_clk_src, old_apll_adjustable);
            if (release_ret != ESP_OK) {
                ESP_LOGE(TAG, "clock source disable failed");
                ret = release_ret;
            }
        }
        bool slot_mask_changed = (norm_slot_cfg.slot_mask != tdm_cfg->slot_cfg.slot_mask);
        i2s_tdm_apply_slot_hw(handle, &norm_slot_cfg);
        i2s_recomb_slot_reconfig_commit(handle, recomb_txn, handle->active_slot, slot_mask_changed);
        i2s_channel_unlock(locked_controller);
        return ret;
    }
#endif

    ESP_GOTO_ON_ERROR(i2s_tdm_set_slot(handle, slot_cfg), err, TAG, "set i2s TDM slot failed");

    /* If the total frame bits changed, then need to update the clock */
    if (old_total_slot * old_slot_bit_width != handle->total_slot * tdm_cfg->slot_cfg.slot_bit_width) {
        i2s_clock_src_t old_clk_src = tdm_cfg->clk_cfg.clk_src;
        bool old_apll_adjustable = i2s_channel_is_apll_adjustable(handle);
        ESP_GOTO_ON_ERROR(i2s_tdm_set_clock(handle, &tdm_cfg->clk_cfg), err, TAG, "update clock failed");
        ESP_GOTO_ON_ERROR(i2s_channel_release_replaced_clk_src(handle, old_clk_src, old_apll_adjustable),
                          err, TAG, "clock source disable failed");
    }

    /* Reset the message queue and DMA pointer state to stay consistent with the reconfigured slot */
    i2s_reset_dma_state(handle);

    i2s_channel_unlock(locked_controller);

    return ESP_OK;
err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_reconfig_tdm_gpio(i2s_chan_handle_t handle, const i2s_tdm_gpio_config_t *gpio_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, gpio_cfg);

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(!i2s_recomb_is_forked(handle), ESP_ERR_INVALID_ARG, err, TAG,
                      "GPIO reconfiguration is not supported on a forked RX channel");
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_TDM, ESP_ERR_INVALID_ARG, err, TAG, "This handle is not working in TDM mode");
    ESP_GOTO_ON_ERROR(i2s_channel_check_reconfig_state(handle), err, TAG, "invalid state for GPIO reconfiguration");

    if (handle->reserve_gpio_mask) {
        i2s_output_gpio_revoke(handle, handle->reserve_gpio_mask);
    }
    ESP_GOTO_ON_ERROR(i2s_tdm_set_gpio(handle, gpio_cfg), err, TAG, "set i2s TDM gpio failed");
    i2s_channel_unlock(locked_controller);

    return ESP_OK;
err:
    i2s_channel_unlock(locked_controller);
    return ret;
}
