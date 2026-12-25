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
#include "driver/gpio.h"
#include "driver/i2s_pdm.h"
#include "i2s_private.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_intr_alloc.h"
#include "esp_check.h"

static const char *TAG = "i2s_pdm";

/*---------------------------------------------------------------
                            PDM TX
  ---------------------------------------------------------------*/

#if SOC_I2S_SUPPORTS_PDM_TX
#define I2S_PDM_TX_BCLK_DIV_MIN    8  /*!< The minimum bclk_div for PDM TX mode */
/* Derive the PDM TX BCLK/MCLK requirements without acquiring a clock source or writing hardware. */
static esp_err_t i2s_pdm_tx_prepare_clock(i2s_chan_handle_t handle, const i2s_pdm_tx_clk_config_t *clk_cfg,
                                          i2s_hal_clock_info_t *clk_info)
{
    uint32_t rate = clk_cfg->sample_rate_hz;
    i2s_pdm_tx_clk_config_t *pdm_tx_clk = (i2s_pdm_tx_clk_config_t *)clk_cfg;

    // Over sampling ratio (integer, mostly should be 1 or 2)
    uint32_t over_sample_ratio = 0;
    clk_info->bclk_div = clk_cfg->bclk_div < I2S_PDM_TX_BCLK_DIV_MIN ? I2S_PDM_TX_BCLK_DIV_MIN : clk_cfg->bclk_div;
    if (!handle->is_raw_pdm) {
        over_sample_ratio = pdm_tx_clk->up_sample_fp / pdm_tx_clk->up_sample_fs;
        clk_info->bclk = rate * I2S_LL_PDM_BCK_FACTOR * over_sample_ratio;
    } else {
        /* Mainly warns the case when the user uses the raw PDM mode but set a PCM sample rate
         * The typical PDM over sample rate is several MHz (above 1 MHz),
         * but the typical PCM sample rate is less than 100 KHz */
        if (rate < 512000) {
            ESP_LOGW(TAG, "the over sample rate might be too small for the raw PDM mode");
        }
        clk_info->bclk = rate * 2;
    }
    clk_info->mclk = clk_info->bclk * clk_info->bclk_div;

    return ESP_OK;
}

/* Prepare the source-clock transaction, validate its dividers, then apply and commit the PDM TX clocks. */
static esp_err_t i2s_pdm_tx_set_clock(i2s_chan_handle_t handle, const i2s_pdm_tx_clk_config_t *clk_cfg)
{
    esp_err_t ret = ESP_OK;
    i2s_pdm_tx_config_t *pdm_tx_cfg = (i2s_pdm_tx_config_t *)(handle->mode_info);
#if SOC_I2S_HW_VERSION_2
    ESP_RETURN_ON_FALSE(clk_cfg->clk_src != I2S_CLK_SRC_EXTERNAL, ESP_ERR_INVALID_ARG, TAG, "not support external clock source in pdm mode");
#endif
    ESP_RETURN_ON_FALSE(clk_cfg->up_sample_fs <= 480, ESP_ERR_INVALID_ARG, TAG, "up_sample_fs should be within 480");

    i2s_hal_clock_info_t clk_info = {};
    i2s_clock_src_transaction_t clock_transaction = {};

    // Calculate the requested clocks before acquiring or modifying the selected source
    ESP_GOTO_ON_ERROR(i2s_pdm_tx_prepare_clock(handle, clk_cfg, &clk_info),
                      err, TAG, "clock request calculation failed");
    bool clk_src_adjustable = !clk_cfg->flags.clk_src_fixed;
    ESP_GOTO_ON_ERROR(i2s_clock_src_acquire(handle, clk_cfg->clk_src,
                                            clk_src_adjustable, &clock_transaction),
                      err, TAG, "clock source acquire failed");
    ESP_GOTO_ON_ERROR(i2s_resolve_source_clk_freq(handle, clk_cfg->clk_src,
                                                  clk_src_adjustable, clk_info.mclk,
                                                  &clock_transaction, &clk_info.sclk),
                      err, TAG, "source clock frequency get failed");
    clk_info.mclk_div = clk_info.sclk / clk_info.mclk;
    ESP_GOTO_ON_FALSE((float)clk_info.sclk > clk_info.mclk * 1.99,
                      ESP_ERR_INVALID_ARG, err, TAG, "sample rate is too large");
    ESP_GOTO_ON_FALSE(clk_info.mclk_div < 256,
                      ESP_ERR_INVALID_ARG, err, TAG, "sample rate is too small");

    hal_utils_clk_div_t ret_mclk_div = {};
    i2s_hal_calc_mclk_precise_division(clk_info.sclk, clk_info.mclk, &ret_mclk_div);
    uint64_t tmp_div = (uint64_t)ret_mclk_div.integer * ret_mclk_div.denominator + ret_mclk_div.numerator;
    ESP_GOTO_ON_FALSE(tmp_div != 0 && ret_mclk_div.denominator != 0, ESP_ERR_INVALID_ARG, err, TAG, "invalid mclk division result");

#if SOC_I2S_SUPPORTS_PCM2PDM
    if (!handle->is_raw_pdm) {
        uint32_t over_sample_ratio = clk_cfg->up_sample_fp / clk_cfg->up_sample_fs;
        i2s_ll_tx_set_pdm_fpfs(handle->controller->hal.dev, clk_cfg->up_sample_fp, clk_cfg->up_sample_fs);
        i2s_ll_tx_set_pdm_over_sample_ratio(handle->controller->hal.dev, over_sample_ratio);
    }
#endif
    portENTER_CRITICAL(&g_i2s.spinlock);
    /* Set clock configurations in HAL*/
    PERIPH_RCC_ATOMIC() {
        i2s_hal_set_tx_clock(&handle->controller->hal, &clk_info, clk_cfg->clk_src, &ret_mclk_div);
    }
#if SOC_I2S_HW_VERSION_2
    /* Work around for PDM TX clock, overwrite the raw division directly to reduce the noise
     * This set of coefficients is a special division to reduce the background noise in PDM TX mode */
    i2s_ll_tx_set_raw_clk_div(handle->controller->hal.dev, clk_info.mclk_div, 1, 1, 0, 0);
#endif
    portEXIT_CRITICAL(&g_i2s.spinlock);

    /* Update the mode info: clock configuration */
    i2s_clock_src_commit(handle, &clock_transaction);
    memcpy(&(pdm_tx_cfg->clk_cfg), clk_cfg, sizeof(i2s_pdm_tx_clk_config_t));
    handle->clk_src = clk_cfg->clk_src;
    handle->sclk_hz = clk_info.sclk;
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

static esp_err_t i2s_pdm_tx_set_slot(i2s_chan_handle_t handle, const i2s_pdm_tx_slot_config_t *slot_cfg)
{
    ESP_RETURN_ON_FALSE(slot_cfg->data_fmt != I2S_PDM_DATA_FMT_PCM ||
                        i2s_ll_is_pcm2pdm_supported(handle->controller->id),
                        ESP_ERR_NOT_SUPPORTED, TAG, "PCM2PDM converter is not supported on selected port");
#if SOC_I2S_HW_VERSION_2
#if SOC_I2S_PDM_MAX_TX_LINES > 1
    int id = handle->controller->id;
    ESP_RETURN_ON_FALSE(slot_cfg->line_mode != I2S_PDM_TX_TWO_LINE_DAC ||
                        i2s_periph_signal[id].data_out_sigs[1] != (uint8_t) -1,
                        ESP_ERR_NOT_SUPPORTED, TAG, "PDM TX dual-line mode is not supported on selected port");
#else
    ESP_RETURN_ON_FALSE(slot_cfg->line_mode != I2S_PDM_TX_TWO_LINE_DAC,
                        ESP_ERR_NOT_SUPPORTED, TAG, "PDM TX dual-line mode is not supported");
#endif
#endif
    /* Update the total slot num and active slot num */
    handle->is_raw_pdm = slot_cfg->data_fmt == I2S_PDM_DATA_FMT_RAW;
    handle->total_slot = 2;
    handle->active_slot = slot_cfg->slot_mode == I2S_SLOT_MODE_MONO ? 1 : 2;

    uint32_t buf_size = i2s_get_buf_size(handle, slot_cfg->data_bit_width, handle->dma.frame_num);
    ESP_RETURN_ON_FALSE(buf_size != 0, ESP_ERR_INVALID_ARG, TAG, "invalid data_bit_width");
    /* The DMA buffer need to re-allocate if the buffer size changed.
     * Skip when GDMA is not the data path (e.g. Bluetooth destination), since the channel never owns a DMA buffer. */
    if (I2S_CHANNEL_USES_DMA(handle) && handle->dma.buf_size != buf_size) {
        ESP_RETURN_ON_ERROR(i2s_free_dma_resources(handle), TAG, "failed to free the old dma resources");
        ESP_RETURN_ON_ERROR(i2s_alloc_dma_resources(handle, buf_size),
                            TAG, "allocate dma resources failed");
    }
    /* PDM channels are always managed as simplex channels. */
    i2s_ll_share_bck_ws(handle->controller->hal.dev, false);

    /* Update the mode info: slot configuration */
    i2s_pdm_tx_config_t *pdm_tx_cfg = (i2s_pdm_tx_config_t *)handle->mode_info;
    memcpy(&(pdm_tx_cfg->slot_cfg), slot_cfg, sizeof(i2s_pdm_tx_slot_config_t));
    /* Update the slot bit width to the actual slot bit width */
    pdm_tx_cfg->slot_cfg.slot_bit_width = (int)pdm_tx_cfg->slot_cfg.slot_bit_width < (int)pdm_tx_cfg->slot_cfg.data_bit_width ?
                                          pdm_tx_cfg->slot_cfg.data_bit_width : pdm_tx_cfg->slot_cfg.slot_bit_width;

    portENTER_CRITICAL(&g_i2s.spinlock);
    /* Configure the hardware to apply PDM format */
    bool is_slave = handle->role == I2S_ROLE_SLAVE;
    i2s_hal_slot_config_t *slot_hal_cfg = (i2s_hal_slot_config_t *)(&(pdm_tx_cfg->slot_cfg));
#if SOC_I2S_HW_VERSION_2
    /* Times 10 to transform the float type to integer because we should avoid float type in hal */
    slot_hal_cfg->pdm_tx.hp_cut_off_freq_hzx10 = (uint32_t)(slot_cfg->hp_cut_off_freq_hz * 10);
#endif
    i2s_hal_pdm_set_tx_slot(&(handle->controller->hal), is_slave, slot_hal_cfg);
    portEXIT_CRITICAL(&g_i2s.spinlock);

    return ESP_OK;
}

static esp_err_t i2s_pdm_tx_check_data_line(gpio_num_t dout, gpio_num_t dout_neg, bool differential, uint64_t *used_mask)
{
    if (differential) {
        ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(dout) && GPIO_IS_VALID_OUTPUT_GPIO(dout_neg) && dout != dout_neg,
                            ESP_ERR_INVALID_ARG, TAG, "invalid differential output gpios");
        uint64_t pins = BIT64(dout) | BIT64(dout_neg);
        ESP_RETURN_ON_FALSE(!(pins & *used_mask), ESP_ERR_INVALID_ARG, TAG, "conflicting PDM output pins");
        *used_mask |= pins;
        return ESP_OK;
    }

    ESP_RETURN_ON_FALSE(dout == I2S_GPIO_UNUSED || GPIO_IS_VALID_GPIO(dout),
                        ESP_ERR_INVALID_ARG, TAG, "dout gpio is invalid");
    if (dout != I2S_GPIO_UNUSED) {
        ESP_RETURN_ON_FALSE(!(BIT64(dout) & *used_mask), ESP_ERR_INVALID_ARG, TAG, "conflicting PDM output pins");
        *used_mask |= BIT64(dout);
    }
    return ESP_OK;
}

static void i2s_pdm_tx_set_data_line(i2s_chan_handle_t handle, gpio_num_t dout, gpio_num_t dout_neg,
                                     bool differential, uint32_t signal)
{
    i2s_gpio_check_and_set(handle, dout, signal, false, false);
    if (differential) {
        i2s_gpio_check_and_set(handle, dout_neg, signal, false, true);
    }
}

static esp_err_t i2s_pdm_tx_prepare_gpio_reconfig(i2s_chan_handle_t handle, const i2s_pdm_tx_gpio_config_t *cfg)
{
    const i2s_pdm_tx_config_t *pdm_tx_cfg = handle->mode_info;
    const i2s_pdm_tx_gpio_config_t *prev = &pdm_tx_cfg->gpio_cfg;

    /* Releasing a GPIO reservation does not stop the pin from driving the signal. */
    if (prev->dout_differential && (!cfg->dout_differential || cfg->dout_neg != prev->dout_neg)) {
        ESP_RETURN_ON_ERROR(gpio_output_disable(prev->dout_neg), TAG, "disable dout_neg failed");
    }
#if SOC_I2S_PDM_MAX_TX_LINES > 1
    if (prev->dout2_differential && (!cfg->dout2_differential || cfg->dout2_neg != prev->dout2_neg)) {
        ESP_RETURN_ON_ERROR(gpio_output_disable(prev->dout2_neg), TAG, "disable dout2_neg failed");
    }
#endif
    i2s_output_gpio_revoke(handle, handle->reserve_gpio_mask);
    return ESP_OK;
}

static esp_err_t i2s_pdm_tx_set_gpio(i2s_chan_handle_t handle, const i2s_pdm_tx_gpio_config_t *gpio_cfg)
{
    int id = handle->controller->id;
    i2s_pdm_tx_config_t *pdm_tx_cfg = (i2s_pdm_tx_config_t *)handle->mode_info;
    i2s_pdm_tx_gpio_config_t cfg = *gpio_cfg;

    /* Validate all active pins before changing the current routing */
    ESP_RETURN_ON_FALSE(cfg.clk == I2S_GPIO_UNUSED || GPIO_IS_VALID_GPIO(cfg.clk),
                        ESP_ERR_INVALID_ARG, TAG, "clk gpio is invalid");
    uint64_t used_mask = cfg.clk == I2S_GPIO_UNUSED ? 0 : BIT64(cfg.clk);
    ESP_RETURN_ON_ERROR(i2s_pdm_tx_check_data_line(cfg.dout, cfg.dout_neg, cfg.dout_differential, &used_mask),
                        TAG, "invalid dout gpio configuration");
#if SOC_I2S_PDM_MAX_TX_LINES > 1
    bool dual_line = pdm_tx_cfg->slot_cfg.line_mode == I2S_PDM_TX_TWO_LINE_DAC;
    if (dual_line) {
        ESP_RETURN_ON_ERROR(i2s_pdm_tx_check_data_line(cfg.dout2, cfg.dout2_neg, cfg.dout2_differential, &used_mask),
                            TAG, "invalid dout2 gpio configuration");
    } else {
        cfg.dout2_differential = false;
    }
#endif

    if (handle->state == I2S_CHAN_STATE_READY && handle->reserve_gpio_mask) {
        ESP_RETURN_ON_ERROR(i2s_pdm_tx_prepare_gpio_reconfig(handle, &cfg), TAG, "prepare GPIO reconfiguration failed");
    }

    /* Set data output GPIO */
    i2s_pdm_tx_set_data_line(handle, cfg.dout, cfg.dout_neg, cfg.dout_differential, i2s_periph_signal[id].data_out_sig);
#if SOC_I2S_PDM_MAX_TX_LINES > 1
    if (dual_line) {
        i2s_pdm_tx_set_data_line(handle, cfg.dout2, cfg.dout2_neg, cfg.dout2_differential, i2s_periph_signal[id].data_out_sigs[1]);
    }
#endif

    if (handle->role == I2S_ROLE_SLAVE) {
        /* For "tx + slave" mode, select TX signal index for ws and bck */
        if (!handle->controller->full_duplex) {
            i2s_gpio_check_and_set(handle, cfg.clk, i2s_periph_signal[id].s_tx_ws_sig, true, cfg.invert_flags.clk_inv);
            /* For "tx + rx + slave" or "rx + slave" mode, select RX signal index for ws and bck */
        } else {
            i2s_gpio_check_and_set(handle, cfg.clk, i2s_periph_signal[id].s_rx_ws_sig, true, cfg.invert_flags.clk_inv);
        }
    } else {
        i2s_gpio_check_and_set(handle, cfg.clk, i2s_periph_signal[id].m_tx_ws_sig, false, cfg.invert_flags.clk_inv);
    }
#if SOC_I2S_HW_VERSION_2
    PERIPH_RCC_ATOMIC() {
        i2s_ll_mclk_bind_to_tx_clk(handle->controller->hal.dev);
    }
#endif
    /* Update the mode info: gpio configuration */
    pdm_tx_cfg->gpio_cfg = cfg;

    return ESP_OK;
}

esp_err_t i2s_channel_init_pdm_tx_mode(i2s_chan_handle_t handle, const i2s_pdm_tx_config_t *pdm_tx_cfg)
{
#if CONFIG_I2S_ENABLE_DEBUG_LOG
    esp_log_level_set(TAG, ESP_LOG_DEBUG);
#endif
    I2S_NULL_POINTER_CHECK(TAG, handle);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_TX, ESP_ERR_INVALID_ARG, TAG, "This channel handle is not a TX handle");

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    bool clock_configured = false;
    bool init_started = false;
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_REGISTER, ESP_ERR_INVALID_STATE, err, TAG, "the channel has initialized already");
    ESP_GOTO_ON_ERROR(i2s_channel_check_init_state(handle), err, TAG, "invalid peer state for initialization");
    init_started = true;
    handle->mode = I2S_COMM_MODE_PDM;
    /* Allocate memory for storing the configurations of PDM tx mode */
    if (handle->mode_info) {
        free(handle->mode_info);
    }
    handle->mode_info = calloc(1, sizeof(i2s_pdm_tx_config_t));
    ESP_GOTO_ON_FALSE(handle->mode_info, ESP_ERR_NO_MEM, err, TAG, "no memory for storing the configurations");
    if (I2S_CHANNEL_USES_DMA(handle)) {
        ESP_GOTO_ON_ERROR(i2s_prepare_dma(handle), err, TAG, "prepare dma failed");
    }
    /* i2s_set_pdm_tx_slot should be called before i2s_set_pdm_tx_clock and i2s_pdm_tx_set_gpio
     * while initializing, because clock and gpio is relay on the slot */
    ESP_GOTO_ON_ERROR(i2s_pdm_tx_set_slot(handle, &pdm_tx_cfg->slot_cfg), err, TAG, "initialize channel failed while setting slot");
    ESP_GOTO_ON_ERROR(i2s_pdm_tx_set_gpio(handle, &pdm_tx_cfg->gpio_cfg), err, TAG, "initialize channel failed while setting gpio pins");
    ESP_GOTO_ON_ERROR(i2s_pdm_tx_set_clock(handle, &pdm_tx_cfg->clk_cfg), err, TAG, "initialize channel failed while setting clock");
    clock_configured = true;
    if (I2S_CHANNEL_USES_DMA(handle)) {
        ESP_GOTO_ON_ERROR(i2s_init_dma_intr(handle, I2S_INTR_ALLOC_FLAGS), err, TAG, "initialize dma interrupt failed");
    }
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    ESP_GOTO_ON_ERROR(i2s_init_i2s_intr(handle), err, TAG, "initialize I2S interrupt failed");
#endif

    i2s_ll_tx_enable_pdm(handle->controller->hal.dev, pdm_tx_cfg->slot_cfg.data_fmt == I2S_PDM_DATA_FMT_PCM);
    i2s_ll_set_destination(handle->controller->hal.dev, handle->dir, handle->destination);

#ifdef CONFIG_PM_ENABLE
    esp_pm_lock_type_t pm_type = i2s_select_pm_lock_type(I2S_CHANNEL_USES_DMA(handle) && handle->dma.buffer_in_psram,
                                                         pdm_tx_cfg->clk_cfg.clk_src);
    ESP_GOTO_ON_ERROR(esp_pm_lock_create(pm_type, 0, "i2s_driver", &handle->pm_lock), err, TAG, "I2S pm lock create failed");
#endif

    /* Initialization finished, mark state as ready */
    handle->state = I2S_CHAN_STATE_READY;
    i2s_channel_unlock(locked_controller);
    ESP_LOGD(TAG, "The tx channel on I2S0 has been initialized to PDM TX mode successfully");
    return ret;

err:
    if (init_started) {
        i2s_channel_rollback_init(handle, clock_configured, false);
    }
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_reconfig_pdm_tx_clock(i2s_chan_handle_t handle, const i2s_pdm_tx_clk_config_t *clk_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, clk_cfg);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_TX, ESP_ERR_INVALID_ARG, TAG, "This channel handle is not a TX handle");

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_PDM, ESP_ERR_INVALID_ARG, err, TAG, "this handle is not working in standard mode");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err, TAG, "invalid state, I2S should be disabled before reconfiguring the clock");
    i2s_pdm_tx_config_t *pdm_tx_cfg = (i2s_pdm_tx_config_t *)handle->mode_info;
    ESP_GOTO_ON_FALSE(pdm_tx_cfg, ESP_ERR_INVALID_STATE, err, TAG, "initialization not complete");

    i2s_clock_src_t old_clk_src = pdm_tx_cfg->clk_cfg.clk_src;
    bool old_apll_adjustable = i2s_channel_is_apll_adjustable(handle);
    ESP_GOTO_ON_ERROR(i2s_pdm_tx_set_clock(handle, clk_cfg), err, TAG, "update clock failed");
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

esp_err_t i2s_channel_reconfig_pdm_tx_slot(i2s_chan_handle_t handle, const i2s_pdm_tx_slot_config_t *slot_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, slot_cfg);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_TX, ESP_ERR_INVALID_ARG, TAG, "This channel handle is not a TX handle");

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_PDM, ESP_ERR_INVALID_ARG, err, TAG, "this handle is not working in standard mode");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err, TAG, "invalid state, I2S should be disabled before reconfiguring the slot");

    i2s_pdm_tx_config_t *pdm_tx_cfg = (i2s_pdm_tx_config_t *)handle->mode_info;
    ESP_GOTO_ON_FALSE(pdm_tx_cfg, ESP_ERR_INVALID_STATE, err, TAG, "initialization not complete");

    uint32_t old_slot_bit_width = pdm_tx_cfg->slot_cfg.slot_bit_width;

    ESP_GOTO_ON_ERROR(i2s_pdm_tx_set_slot(handle, slot_cfg), err, TAG, "set i2s standard slot failed");

    /* If the slot bit width changed, then need to update the clock */
    if (pdm_tx_cfg->slot_cfg.slot_bit_width != old_slot_bit_width) {
        i2s_clock_src_t old_clk_src = pdm_tx_cfg->clk_cfg.clk_src;
        bool old_apll_adjustable = i2s_channel_is_apll_adjustable(handle);
        ESP_GOTO_ON_ERROR(i2s_pdm_tx_set_clock(handle, &pdm_tx_cfg->clk_cfg), err, TAG, "update clock failed");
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

esp_err_t i2s_channel_reconfig_pdm_tx_gpio(i2s_chan_handle_t handle, const i2s_pdm_tx_gpio_config_t *gpio_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, gpio_cfg);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_TX, ESP_ERR_INVALID_ARG, TAG, "This channel handle is not a TX handle");

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_PDM, ESP_ERR_INVALID_ARG, err, TAG, "This handle is not working in standard mode");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err, TAG, "Invalid state, I2S should be disabled before reconfiguring the gpio");

    ESP_GOTO_ON_ERROR(i2s_pdm_tx_set_gpio(handle, gpio_cfg), err, TAG, "set PDM TX GPIO failed");
    i2s_channel_unlock(locked_controller);

    return ESP_OK;
err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

#endif

/*---------------------------------------------------------------
                            PDM RX
  ---------------------------------------------------------------*/

#if SOC_I2S_SUPPORTS_PDM_RX
#define I2S_PDM_RX_BCLK_DIV_MIN    8  /*!< The minimum bclk_div for PDM RX mode */
#define I2S_PDM_RX_CLK_LIMIT_COEFF 128  /*!< The coefficient for the clock limitation */
/* Derive the PDM RX BCLK/MCLK requirements without acquiring a clock source or writing hardware. */
static esp_err_t i2s_pdm_rx_prepare_clock(i2s_chan_handle_t handle, const i2s_pdm_rx_clk_config_t *clk_cfg,
                                          i2s_hal_clock_info_t *clk_info)
{
    uint32_t rate = clk_cfg->sample_rate_hz;
    i2s_pdm_rx_clk_config_t *pdm_rx_clk = (i2s_pdm_rx_clk_config_t *)clk_cfg;
    uint32_t dn_sample_factor = I2S_LL_PDM_BCK_FACTOR * (pdm_rx_clk->dn_sample_mode == I2S_PDM_DSR_16S ? 2 : 1);
    if (!handle->is_raw_pdm) {
        clk_info->bclk = rate * dn_sample_factor;
    } else {
        /* Mainly warns the case when the user uses the raw PDM mode but set a PCM sample rate
         * The typical PDM over sample rate is several MHz (above 1 MHz),
         * but the typical PCM sample rate is less than 100 KHz */
        if (rate < 512000) {
            ESP_LOGW(TAG, "the over sample rate might be too small for the raw PDM mode");
        }
        clk_info->bclk = rate * 2;
    }
    /* The minimum clock divider depends on the number of active RX slots. */
    uint32_t bclk_limit = (I2S_PDM_RX_CLK_LIMIT_COEFF * handle->active_slot + dn_sample_factor - 1) / dn_sample_factor;
    clk_info->bclk_div = MAX(MAX(bclk_limit, I2S_PDM_RX_BCLK_DIV_MIN), clk_cfg->bclk_div);
    clk_info->mclk = clk_info->bclk * clk_info->bclk_div;
    return ESP_OK;
}

/* Prepare the source-clock transaction, validate its dividers, then apply and commit the PDM RX clocks. */
static esp_err_t i2s_pdm_rx_set_clock(i2s_chan_handle_t handle, const i2s_pdm_rx_clk_config_t *clk_cfg)
{
    esp_err_t ret = ESP_OK;
    i2s_pdm_rx_config_t *pdm_rx_cfg = (i2s_pdm_rx_config_t *)(handle->mode_info);
#if SOC_I2S_HW_VERSION_2
    ESP_RETURN_ON_FALSE(clk_cfg->clk_src != I2S_CLK_SRC_EXTERNAL, ESP_ERR_INVALID_ARG, TAG, "not support external clock source in pdm mode");
#endif

    i2s_hal_clock_info_t clk_info = {};
    i2s_clock_src_transaction_t clock_transaction = {};

    // Calculate the requested clocks before acquiring or modifying the selected source
    ESP_GOTO_ON_ERROR(i2s_pdm_rx_prepare_clock(handle, clk_cfg, &clk_info),
                      err, TAG, "clock request calculation failed");
    bool clk_src_adjustable = !clk_cfg->flags.clk_src_fixed;
    ESP_GOTO_ON_ERROR(i2s_clock_src_acquire(handle, clk_cfg->clk_src,
                                            clk_src_adjustable, &clock_transaction),
                      err, TAG, "clock source acquire failed");
    ESP_GOTO_ON_ERROR(i2s_resolve_source_clk_freq(handle, clk_cfg->clk_src,
                                                  clk_src_adjustable, clk_info.mclk,
                                                  &clock_transaction, &clk_info.sclk),
                      err, TAG, "source clock frequency get failed");
    clk_info.mclk_div = clk_info.sclk / clk_info.mclk;
    ESP_GOTO_ON_FALSE((float)clk_info.sclk > clk_info.mclk * 1.99,
                      ESP_ERR_INVALID_ARG, err, TAG, "sample rate is too large");
    ESP_GOTO_ON_FALSE(clk_info.mclk_div < I2S_LL_CLK_FRAC_DIV_N_MAX,
                      ESP_ERR_INVALID_ARG, err, TAG, "sample rate is too small");

    hal_utils_clk_div_t ret_mclk_div = {};
    i2s_hal_calc_mclk_precise_division(clk_info.sclk, clk_info.mclk, &ret_mclk_div);
    uint64_t tmp_div = (uint64_t)ret_mclk_div.integer * ret_mclk_div.denominator + ret_mclk_div.numerator;
    ESP_GOTO_ON_FALSE(tmp_div != 0 && ret_mclk_div.denominator != 0, ESP_ERR_INVALID_ARG, err, TAG, "invalid mclk division result");

#if SOC_I2S_SUPPORTS_PDM2PCM
    if (!handle->is_raw_pdm) {
        i2s_ll_rx_set_pdm_dsr(handle->controller->hal.dev, clk_cfg->dn_sample_mode);
    }
#endif
    portENTER_CRITICAL(&g_i2s.spinlock);
    /* Set clock configurations in HAL*/
    PERIPH_RCC_ATOMIC() {
        i2s_hal_set_rx_clock(&handle->controller->hal, &clk_info, clk_cfg->clk_src, &ret_mclk_div);
    }
    portEXIT_CRITICAL(&g_i2s.spinlock);

    /* Update the mode info: clock configuration */
    i2s_clock_src_commit(handle, &clock_transaction);
    memcpy(&(pdm_rx_cfg->clk_cfg), clk_cfg, sizeof(i2s_pdm_rx_clk_config_t));
    handle->clk_src = clk_cfg->clk_src;
    handle->sclk_hz = clk_info.sclk;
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

static esp_err_t i2s_pdm_rx_set_slot(i2s_chan_handle_t handle, const i2s_pdm_rx_slot_config_t *slot_cfg)
{
    ESP_RETURN_ON_FALSE(slot_cfg->data_fmt != I2S_PDM_DATA_FMT_PCM ||
                        i2s_ll_is_pdm2pcm_supported(handle->controller->id),
                        ESP_ERR_NOT_SUPPORTED, TAG, "PDM2PCM converter is not supported on selected port");
#if SOC_I2S_PDM_MAX_RX_LINES > 1
    /* A stereo mask confined to line 0 selects both slots, as in i2s_hal_pdm_set_rx_slot(). */
    uint32_t slot_mask = slot_cfg->slot_mask;
    if (slot_cfg->slot_mode == I2S_SLOT_MODE_STEREO && slot_mask <= I2S_PDM_SLOT_BOTH) {
        slot_mask = I2S_PDM_SLOT_BOTH;
    }
    ESP_RETURN_ON_FALSE(slot_mask && !(slot_mask & ~I2S_PDM_LINE_SLOT_ALL),
                        ESP_ERR_INVALID_ARG, TAG, "invalid PDM RX slot mask");
    int id = handle->controller->id;
    for (int i = 0; i < SOC_I2S_PDM_MAX_RX_LINES; i++) {
        if (slot_mask & (0x03 << (i * 2))) {
            ESP_RETURN_ON_FALSE(i2s_periph_signal[id].data_in_sigs[i] != (uint8_t) -1,
                                ESP_ERR_NOT_SUPPORTED, TAG, "PDM RX line %d is not supported on selected port", i);
        }
    }
    handle->active_slot = __builtin_popcount(slot_mask);
#else
    handle->active_slot = slot_cfg->slot_mode == I2S_SLOT_MODE_MONO ? 1 : 2;
#endif
    handle->is_raw_pdm = slot_cfg->data_fmt == I2S_PDM_DATA_FMT_RAW;
    handle->total_slot = 2;

    uint32_t buf_size = i2s_get_buf_size(handle, slot_cfg->data_bit_width, handle->dma.frame_num);
    ESP_RETURN_ON_FALSE(buf_size != 0, ESP_ERR_INVALID_ARG, TAG, "invalid data_bit_width");
    /* The DMA buffer need to re-allocate if the buffer size changed.
     * Skip when GDMA is not the data path (e.g. Bluetooth destination), since the channel never owns a DMA buffer. */
    if (I2S_CHANNEL_USES_DMA(handle) && handle->dma.buf_size != buf_size) {
        ESP_RETURN_ON_ERROR(i2s_free_dma_resources(handle), TAG, "failed to free the old dma resources");
        ESP_RETURN_ON_ERROR(i2s_alloc_dma_resources(handle, buf_size),
                            TAG, "allocate dma resources failed");
    }
    /* PDM channels are always managed as simplex channels. */
    i2s_ll_share_bck_ws(handle->controller->hal.dev, false);

    /* Update the mode info: slot configuration */
    i2s_pdm_rx_config_t *pdm_rx_cfg = (i2s_pdm_rx_config_t *)handle->mode_info;
    memcpy(&(pdm_rx_cfg->slot_cfg), slot_cfg, sizeof(i2s_pdm_rx_slot_config_t));
    /* Update the slot bit width to the actual slot bit width */
    pdm_rx_cfg->slot_cfg.slot_bit_width = (int)pdm_rx_cfg->slot_cfg.slot_bit_width < (int)pdm_rx_cfg->slot_cfg.data_bit_width ?
                                          pdm_rx_cfg->slot_cfg.data_bit_width : pdm_rx_cfg->slot_cfg.slot_bit_width;

    portENTER_CRITICAL(&g_i2s.spinlock);
    /* Configure the hardware to apply PDM format */
    bool is_slave = handle->role == I2S_ROLE_SLAVE;
    i2s_hal_slot_config_t *slot_hal_cfg = (i2s_hal_slot_config_t *)(&(pdm_rx_cfg->slot_cfg));
#if SOC_I2S_SUPPORTS_PDM_RX_HP_FILTER
    /* Times 10 to transform the float type to integer because we should avoid float type in hal */
    slot_hal_cfg->pdm_rx.hp_cut_off_freq_hzx10 = (uint32_t)(slot_cfg->hp_cut_off_freq_hz * 10);
#endif
    i2s_hal_pdm_set_rx_slot(&(handle->controller->hal), is_slave, slot_hal_cfg);
    portEXIT_CRITICAL(&g_i2s.spinlock);

    return ESP_OK;
}

static esp_err_t i2s_pdm_rx_set_gpio(i2s_chan_handle_t handle, const i2s_pdm_rx_gpio_config_t *gpio_cfg)
{
    int id = handle->controller->id;

    /* Check validity of selected pins */
    ESP_RETURN_ON_FALSE((gpio_cfg->clk == -1 || GPIO_IS_VALID_GPIO(gpio_cfg->clk)),
                        ESP_ERR_INVALID_ARG, TAG, "clk gpio is invalid");
    ESP_RETURN_ON_FALSE((gpio_cfg->din == -1 || GPIO_IS_VALID_GPIO(gpio_cfg->din)),
                        ESP_ERR_INVALID_ARG, TAG, "dout gpio is invalid");
    i2s_pdm_rx_config_t *pdm_rx_cfg = (i2s_pdm_rx_config_t *)handle->mode_info;
    /* Set data input GPIO */
#if SOC_I2S_PDM_MAX_RX_LINES > 1
    for (int i = 0; i < SOC_I2S_PDM_MAX_RX_LINES; i++) {
        if (pdm_rx_cfg->slot_cfg.slot_mask & (0x03 << (i * 2))) {
            i2s_gpio_check_and_set(handle, gpio_cfg->dins[i], i2s_periph_signal[id].data_in_sigs[i], true, false);
        }
    }
#else
    i2s_gpio_check_and_set(handle, gpio_cfg->din, i2s_periph_signal[id].data_in_sig, true, false);
#endif

    if (handle->role == I2S_ROLE_SLAVE) {
        /* For "tx + rx + slave" or "rx + slave" mode, select RX signal index for ws and bck */
        i2s_gpio_check_and_set(handle, gpio_cfg->clk, i2s_periph_signal[id].s_rx_ws_sig, true, gpio_cfg->invert_flags.clk_inv);
    } else {
        if (!handle->controller->full_duplex) {
            i2s_gpio_check_and_set(handle, gpio_cfg->clk, i2s_periph_signal[id].m_rx_ws_sig, false, gpio_cfg->invert_flags.clk_inv);
        } else {
            i2s_gpio_check_and_set(handle, gpio_cfg->clk, i2s_periph_signal[id].m_tx_ws_sig, false, gpio_cfg->invert_flags.clk_inv);
        }
    }
#if SOC_I2S_HW_VERSION_2
    PERIPH_RCC_ATOMIC() {
        i2s_ll_mclk_bind_to_rx_clk(handle->controller->hal.dev);
    }
#endif
    /* Update the mode info: gpio configuration */
    memcpy(&(pdm_rx_cfg->gpio_cfg), gpio_cfg, sizeof(i2s_pdm_rx_gpio_config_t));

    return ESP_OK;
}

esp_err_t i2s_channel_init_pdm_rx_mode(i2s_chan_handle_t handle, const i2s_pdm_rx_config_t *pdm_rx_cfg)
{
#if CONFIG_I2S_ENABLE_DEBUG_LOG
    esp_log_level_set(TAG, ESP_LOG_DEBUG);
#endif
    I2S_NULL_POINTER_CHECK(TAG, handle);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_RX, ESP_ERR_INVALID_ARG, TAG, "This channel handle is not a RX handle");

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    bool clock_configured = false;
    bool init_started = false;
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_REGISTER, ESP_ERR_INVALID_STATE, err, TAG, "the channel has initialized already");
    ESP_GOTO_ON_ERROR(i2s_channel_check_init_state(handle), err, TAG, "invalid peer state for initialization");
    init_started = true;
    handle->mode = I2S_COMM_MODE_PDM;
    /* Allocate memory for storing the configurations of PDM rx mode */
    if (handle->mode_info) {
        free(handle->mode_info);
    }
    handle->mode_info = calloc(1, sizeof(i2s_pdm_rx_config_t));
    ESP_GOTO_ON_FALSE(handle->mode_info, ESP_ERR_NO_MEM, err, TAG, "no memory for storing the configurations");
    if (I2S_CHANNEL_USES_DMA(handle)) {
        ESP_GOTO_ON_ERROR(i2s_prepare_dma(handle), err, TAG, "prepare dma failed");
    }
    /* i2s_set_pdm_rx_slot should be called before i2s_set_pdm_rx_clock and i2s_pdm_rx_set_gpio while initializing, because clock is relay on the slot */
    ESP_GOTO_ON_ERROR(i2s_pdm_rx_set_slot(handle, &pdm_rx_cfg->slot_cfg), err, TAG, "initialize channel failed while setting slot");
    ESP_GOTO_ON_ERROR(i2s_pdm_rx_set_gpio(handle, &pdm_rx_cfg->gpio_cfg), err, TAG, "initialize channel failed while setting gpio pins");
    ESP_GOTO_ON_ERROR(i2s_pdm_rx_set_clock(handle, &pdm_rx_cfg->clk_cfg), err, TAG, "initialize channel failed while setting clock");
    clock_configured = true;
    if (I2S_CHANNEL_USES_DMA(handle)) {
        ESP_GOTO_ON_ERROR(i2s_init_dma_intr(handle, I2S_INTR_ALLOC_FLAGS), err, TAG, "initialize dma interrupt failed");
    }

    i2s_ll_rx_enable_pdm(handle->controller->hal.dev, pdm_rx_cfg->slot_cfg.data_fmt == I2S_PDM_DATA_FMT_PCM);
    i2s_ll_set_destination(handle->controller->hal.dev, handle->dir, handle->destination);

#ifdef CONFIG_PM_ENABLE
    esp_pm_lock_type_t pm_type = i2s_select_pm_lock_type(I2S_CHANNEL_USES_DMA(handle) && handle->dma.buffer_in_psram,
                                                         pdm_rx_cfg->clk_cfg.clk_src);
    ESP_GOTO_ON_ERROR(esp_pm_lock_create(pm_type, 0, "i2s_driver", &handle->pm_lock), err, TAG, "I2S pm lock create failed");
#endif

    /* Initialization finished, mark state as ready */
    handle->state = I2S_CHAN_STATE_READY;
    i2s_channel_unlock(locked_controller);
    ESP_LOGD(TAG, "The rx channel on I2S0 has been initialized to PDM RX mode successfully");
    return ret;

err:
    if (init_started) {
        i2s_channel_rollback_init(handle, clock_configured, false);
    }
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_reconfig_pdm_rx_clock(i2s_chan_handle_t handle, const i2s_pdm_rx_clk_config_t *clk_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, clk_cfg);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_RX, ESP_ERR_INVALID_ARG, TAG, "This channel handle is not a RX handle");

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_PDM, ESP_ERR_INVALID_ARG, err, TAG, "this handle is not working in standard mode");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err, TAG, "invalid state, I2S should be disabled before reconfiguring the clock");
    i2s_pdm_rx_config_t *pdm_rx_cfg = (i2s_pdm_rx_config_t *)handle->mode_info;
    ESP_GOTO_ON_FALSE(pdm_rx_cfg, ESP_ERR_INVALID_STATE, err, TAG, "initialization not complete");

    i2s_clock_src_t old_clk_src = pdm_rx_cfg->clk_cfg.clk_src;
    bool old_apll_adjustable = i2s_channel_is_apll_adjustable(handle);
    ESP_GOTO_ON_ERROR(i2s_pdm_rx_set_clock(handle, clk_cfg), err, TAG, "update clock failed");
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

esp_err_t i2s_channel_reconfig_pdm_rx_slot(i2s_chan_handle_t handle, const i2s_pdm_rx_slot_config_t *slot_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, slot_cfg);
    ESP_RETURN_ON_FALSE(handle->dir == I2S_DIR_RX, ESP_ERR_INVALID_ARG, TAG, "This channel handle is not a RX handle");

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_PDM, ESP_ERR_INVALID_ARG, err, TAG, "this handle is not working in standard mode");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err, TAG, "invalid state, I2S should be disabled before reconfiguring the slot");

    i2s_pdm_rx_config_t *pdm_rx_cfg = (i2s_pdm_rx_config_t *)handle->mode_info;
    ESP_GOTO_ON_FALSE(pdm_rx_cfg, ESP_ERR_INVALID_STATE, err, TAG, "initialization not complete");

    uint32_t old_slot_bit_width = pdm_rx_cfg->slot_cfg.slot_bit_width;
    uint32_t old_active_slot = handle->active_slot;

    ESP_GOTO_ON_ERROR(i2s_pdm_rx_set_slot(handle, slot_cfg), err, TAG, "set i2s standard slot failed");

    if (pdm_rx_cfg->slot_cfg.slot_bit_width != old_slot_bit_width ||
            (SOC_I2S_PDM_MAX_RX_LINES > 1 && handle->active_slot != old_active_slot)) {
        i2s_clock_src_t old_clk_src = pdm_rx_cfg->clk_cfg.clk_src;
        bool old_apll_adjustable = i2s_channel_is_apll_adjustable(handle);
        ESP_GOTO_ON_ERROR(i2s_pdm_rx_set_clock(handle, &pdm_rx_cfg->clk_cfg), err, TAG, "update clock failed");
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

esp_err_t i2s_channel_reconfig_pdm_rx_gpio(i2s_chan_handle_t handle, const i2s_pdm_rx_gpio_config_t *gpio_cfg)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, gpio_cfg);

    esp_err_t ret = ESP_OK;

    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    ESP_GOTO_ON_FALSE(handle->mode == I2S_COMM_MODE_PDM, ESP_ERR_INVALID_ARG, err, TAG, "This handle is not working in standard mode");
    ESP_GOTO_ON_FALSE(handle->state == I2S_CHAN_STATE_READY, ESP_ERR_INVALID_STATE, err, TAG, "Invalid state, I2S should be disabled before reconfiguring the gpio");

    if (handle->reserve_gpio_mask) {
        i2s_output_gpio_revoke(handle, handle->reserve_gpio_mask);
    }
    ESP_GOTO_ON_ERROR(i2s_pdm_rx_set_gpio(handle, gpio_cfg), err, TAG, "set i2s standard slot failed");
    i2s_channel_unlock(locked_controller);

    return ESP_OK;
err:
    i2s_channel_unlock(locked_controller);
    return ret;
}

#endif // SOC_I2S_SUPPORTS_PDM_RX
