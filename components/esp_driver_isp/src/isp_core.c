/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <esp_types.h>
#include <sys/lock.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "esp_clk_tree.h"
#include "driver/isp_core.h"
#include "driver/isp_bf.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/mipi_csi_share_hw_ctrl.h"
#include "hal/hal_utils.h"
#include "hal/color_hal.h"
#include "hal/mipi_csi_brg_ll.h"
#include "soc/mipi_csi_bridge_struct.h"
#include "hal/isp_periph.h"
#include "soc/soc_caps.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_private/isp_private.h"

#define ISP_DIV_ROUND_UP(x, y)    (((x) + (y) - 1) / (y))
#define ISP_RECOVERABLE_ERROR_MASK    ISP_LL_EVENT_ASYNC_FIFO_OVF

typedef struct isp_platform_t {
    _lock_t         mutex;
    isp_processor_t *processors[ISP_LL_PERIPH_NUMS];
} isp_platform_t;

static const char *TAG = "ISP";
static isp_platform_t s_platform;

static esp_err_t s_isp_claim_processor(isp_processor_t *proc)
{
    assert(proc);

    _lock_acquire(&s_platform.mutex);
    bool found = false;
    for (int i = 0; i < ISP_LL_PERIPH_NUMS; i ++) {
        found = !s_platform.processors[i];
        if (found) {
            s_platform.processors[i] = proc;
            proc->proc_id = i;
            PERIPH_RCC_ATOMIC() {
                isp_ll_enable_module_clock(true);
                isp_ll_reset_module_clock();
            }
            break;
        }
    }
    _lock_release(&s_platform.mutex);

    if (!found) {
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

static esp_err_t s_isp_declaim_processor(isp_processor_t *proc)
{
    assert(proc);

    _lock_acquire(&s_platform.mutex);
    s_platform.processors[proc->proc_id] = NULL;
    PERIPH_RCC_ATOMIC() {
        isp_ll_enable_module_clock(false);
    }
    _lock_release(&s_platform.mutex);

    return ESP_OK;
}

esp_err_t esp_isp_new_processor(const esp_isp_processor_cfg_t *proc_config, isp_proc_handle_t *ret_proc)
{
    esp_err_t ret = ESP_FAIL;
    ESP_RETURN_ON_FALSE(proc_config && ret_proc, ESP_ERR_INVALID_ARG, TAG, "invalid argument: null pointer");
    ESP_RETURN_ON_FALSE(proc_config->h_res <= ISP_LL_HSIZE_MAX, ESP_ERR_INVALID_ARG, TAG, "invalid h_res");
    if (proc_config->input_data_source == ISP_INPUT_DATA_SOURCE_DWGDMA) {
        ESP_RETURN_ON_FALSE((proc_config->input_data_color_type == ISP_COLOR_RAW8) ||
                            (proc_config->input_data_color_type == ISP_COLOR_RAW10) ||
                            (proc_config->input_data_color_type == ISP_COLOR_RAW12),
                            ESP_ERR_INVALID_ARG, TAG, "dma input only supports RAW8/RAW10/RAW12");
        uint32_t in_bits_per_pixel = color_hal_pixel_format_fourcc_get_bit_depth(proc_config->input_data_color_type);
        uint64_t frame_bits = (uint64_t)proc_config->h_res * proc_config->v_res * in_bits_per_pixel;
        ESP_RETURN_ON_FALSE((frame_bits % 64) == 0, ESP_ERR_INVALID_ARG, TAG, "frame bits should be 64-bit aligned");
        ESP_RETURN_ON_FALSE((frame_bits / 64) <= ((1UL << 22) - 1), ESP_ERR_INVALID_ARG, TAG, "frame size exceeds hardware limit");
        ESP_RETURN_ON_FALSE(proc_config->dma_burst_size <= 16, ESP_ERR_INVALID_ARG, TAG, "dma burst size out of range");
    }
    if (proc_config->flags.bypass_isp) {
        ESP_RETURN_ON_FALSE(proc_config->input_data_color_type == proc_config->output_data_color_type, ESP_ERR_INVALID_ARG, TAG, "isp is bypassed, input and output data color type should be same");
    }

    // always allocate memory from internal memory because the driver object contains atomic variables
    isp_processor_t *proc = heap_caps_calloc(1, sizeof(isp_processor_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(proc, ESP_ERR_NO_MEM, TAG, "no mem");
    INIT_CRIT_SECTION_LOCK_RUNTIME(&proc->spinlock);

    //claim a processor, then do assignment
    ESP_GOTO_ON_ERROR(s_isp_claim_processor(proc), err, TAG, "no available isp processor");
#if SOC_ISP_SHARE_CSI_BRG
    ESP_GOTO_ON_ERROR(mipi_csi_brg_claim(MIPI_CSI_BRG_USER_SHARE, &proc->csi_brg_id), err, TAG, "csi bridge is in use already");
#endif

    ESP_GOTO_ON_ERROR(esp_isp_register_isr(proc, ISP_SUBMODULE_GENERAL), err, TAG, "fail to register ISR");

    isp_clk_src_t clk_src = !proc_config->clk_src ? ISP_CLK_SRC_DEFAULT : proc_config->clk_src;
    uint32_t clk_src_freq_hz = 0;
    ESP_GOTO_ON_ERROR(esp_clk_tree_src_get_freq_hz(clk_src, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &clk_src_freq_hz), err, TAG, "clock source setting fail");
    ESP_GOTO_ON_FALSE((proc_config->clk_hz > 0 && proc_config->clk_hz <= clk_src_freq_hz), ESP_ERR_INVALID_ARG, err, TAG, "clk hz not supported");

    proc->intr_priority = (proc_config->intr_priority > 0 && proc_config->intr_priority <= 3) ? BIT(proc_config->intr_priority) : ESP_INTR_FLAG_LOWMED;

    uint32_t out_clk_freq_hz = 0;
    hal_utils_clk_div_t clk_div = {};
    hal_utils_clk_info_t clk_info = {
        .src_freq_hz = clk_src_freq_hz,
        .exp_freq_hz = proc_config->clk_hz,
        .max_integ = ISP_LL_TX_MAX_CLK_INT_DIV,
        .min_integ = 1,
        .round_opt = HAL_DIV_ROUND,
    };
    out_clk_freq_hz = hal_utils_calc_clk_div_integer(&clk_info, &clk_div.integer);
    if (out_clk_freq_hz != proc_config->clk_hz) {
        ESP_LOGW(TAG, "precision loss, real output frequency: %"PRIu32"Hz", out_clk_freq_hz);
    }
    ESP_GOTO_ON_ERROR(esp_clk_tree_acquire_src((soc_module_clk_t)clk_src, NULL), err, TAG, "clock source enable failed");
    PERIPH_RCC_ATOMIC() {
        isp_ll_select_clk_source(clk_src);
        isp_ll_set_clock_div(&clk_div);
    }
    isp_hal_init(&proc->hal, proc->proc_id);

    proc->clk_src = clk_src;
    atomic_init(&proc->isp_fsm, ISP_FSM_INIT);
    atomic_init(&proc->bf_fsm, ISP_FSM_INIT);
    atomic_init(&proc->blc_fsm, ISP_FSM_INIT);
    atomic_init(&proc->ccm_fsm, ISP_FSM_INIT);
    atomic_init(&proc->color_fsm, ISP_FSM_INIT);
    atomic_init(&proc->demosaic_fsm, ISP_FSM_INIT);
    atomic_init(&proc->gamma_fsm, ISP_FSM_INIT);
    atomic_init(&proc->lsc_fsm, ISP_FSM_INIT);
    atomic_init(&proc->sharpen_fsm, ISP_FSM_INIT);
    atomic_init(&proc->wbg_fsm, ISP_FSM_INIT);
    atomic_init(&proc->dpc_fsm, ISP_FSM_INIT);

    //Input & Output color format
    isp_color_t in_color_format = proc_config->input_data_color_type;
    isp_color_t out_color_format = proc_config->output_data_color_type;

    int in_bits_per_pixel = color_hal_pixel_format_fourcc_get_bit_depth(in_color_format);

    if (!proc_config->flags.bypass_isp) {
        bool valid_format = false;
        valid_format = isp_ll_set_input_data_color_format(proc->hal.hw, in_color_format);
        ESP_GOTO_ON_FALSE(valid_format, ESP_ERR_INVALID_ARG, err, TAG, "invalid input color space config");

        valid_format = false;
        valid_format = isp_ll_set_output_data_color_format(proc->hal.hw, out_color_format);
        ESP_GOTO_ON_FALSE(valid_format, ESP_ERR_INVALID_ARG, err, TAG, "invalid output color space config");
    }

    isp_ll_clk_enable(proc->hal.hw, true);
    esp_os_enter_critical(&proc->spinlock);
    isp_ll_enable_intr(proc->hal.hw, ISP_LL_EVENT_ERROR_MASK, true);
    esp_os_exit_critical(&proc->spinlock);
    isp_ll_set_input_data_source(proc->hal.hw, proc_config->input_data_source);
    isp_ll_enable_line_start_packet_exist(proc->hal.hw, proc_config->has_line_start_packet);
    isp_ll_enable_line_end_packet_exist(proc->hal.hw, proc_config->has_line_end_packet);
    if (proc_config->flags.bypass_isp) {
        /**
         * When ISP bypass, input module is still working, input Hsize needs to be re-calculated
         * according to input bits per pixel and IDI32.
         * Hsize now stands for the number of 32-bit in one line.
         */
        isp_ll_set_intput_data_h_pixel_num(proc->hal.hw, ISP_DIV_ROUND_UP(proc_config->h_res * in_bits_per_pixel, 32));
    } else {
        isp_ll_set_intput_data_h_pixel_num(proc->hal.hw, proc_config->h_res);
    }
    isp_ll_set_intput_data_v_row_num(proc->hal.hw, proc_config->v_res);
    isp_ll_set_bayer_mode(proc->hal.hw, proc_config->bayer_order);
    isp_ll_yuv_set_std(proc->hal.hw, proc_config->yuv_std);
    if (out_color_format == ISP_COLOR_YUV422 || out_color_format == ISP_COLOR_YUV420) {
        isp_ll_yuv_set_range(proc->hal.hw, proc_config->yuv_range);
    }

    if ((out_color_format == ISP_COLOR_RGB888 || out_color_format == ISP_COLOR_RGB565) &&
            (proc_config->input_data_source == ISP_INPUT_DATA_SOURCE_DVP ||
             proc_config->input_data_source == ISP_INPUT_DATA_SOURCE_DWGDMA)) {
        // DIG-474 workaround: Color must be enabled for RGB output, so configure its neutral defaults before enabling
        // Disable shadow registers temporarily to apply the defaults directly, without leaving a pending Color update.
        isp_ll_shadow_set_mode(proc->hal.hw, ISP_SHADOW_MODE_DISABLE);
        isp_hal_color_config(&proc->hal, NULL);
        isp_ll_color_set_clk_ctrl_mode(proc->hal.hw, ISP_LL_PIPELINE_CLK_CTRL_AUTO);
        isp_ll_color_enable(proc->hal.hw, true);
    }
    if (proc_config->flags.byte_swap_en) {
        isp_ll_set_byte_swap(proc->hal.hw, true);
    }

    isp_ll_shadow_set_mode(proc->hal.hw, ISP_SHADOW_MODE_UPDATE_ONLY_NEXT_VSYNC);

    proc->in_color_format = in_color_format;
    proc->out_color_format = out_color_format;
    proc->input_data_source = proc_config->input_data_source;
    proc->h_res = proc_config->h_res;
    proc->v_res = proc_config->v_res;
    proc->bayer_order = proc_config->bayer_order;
    proc->bypass_isp = proc_config->flags.bypass_isp;
    proc->dma_out_burst_len = proc_config->dma_burst_size;
    if (proc->input_data_source == ISP_INPUT_DATA_SOURCE_DWGDMA) {
        ESP_GOTO_ON_ERROR(isp_dma_configure_input(proc), err, TAG, "configure dma input failed");
        ESP_GOTO_ON_ERROR(isp_dma_new_frame_ctx(proc), err, TAG, "create dma frame context failed");
    }

    *ret_proc = proc;

    return ESP_OK;

err:
    isp_dma_del_frame_ctx(proc);
    if (proc->intr_hdl) {
        esp_isp_deregister_isr(proc, ISP_SUBMODULE_GENERAL);
    }
    free(proc);

    return ret;
}

esp_err_t esp_isp_del_processor(isp_proc_handle_t proc)
{
    ESP_RETURN_ON_FALSE(proc, ESP_ERR_INVALID_ARG, TAG, "invalid argument: null pointer");
    ESP_RETURN_ON_FALSE(atomic_load(&proc->isp_fsm) == ISP_FSM_INIT, ESP_ERR_INVALID_STATE, TAG, "processor isn't in init state");

    isp_dma_del_frame_ctx(proc);

    //declaim first, then do free
    ESP_RETURN_ON_ERROR(s_isp_declaim_processor(proc), TAG, "declaim processor fail");
#if SOC_ISP_SHARE_CSI_BRG
    ESP_RETURN_ON_ERROR(mipi_csi_brg_declaim(proc->csi_brg_id), TAG, "declaim csi bridge fail");
#endif
    ESP_RETURN_ON_ERROR(esp_clk_tree_release_src((soc_module_clk_t)(proc->clk_src)), TAG, "clock source disable failed");
    if (proc->intr_hdl) {
        esp_isp_deregister_isr(proc, ISP_SUBMODULE_GENERAL);
    }
    free(proc);

    return ESP_OK;
}

esp_err_t esp_isp_register_event_callbacks(isp_proc_handle_t proc, const esp_isp_evt_cbs_t *cbs, void *user_data)
{
    ESP_RETURN_ON_FALSE(proc && cbs, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    ESP_RETURN_ON_FALSE(atomic_load(&proc->isp_fsm) == ISP_FSM_INIT, ESP_ERR_INVALID_STATE, TAG, "processor isn't in the init state");

#if CONFIG_ISP_ISR_IRAM_SAFE
    if (cbs->on_error) {
        ESP_RETURN_ON_FALSE(esp_ptr_in_iram(cbs->on_error), ESP_ERR_INVALID_ARG, TAG, "on_error callback not in IRAM");
    }
    if (cbs->on_sharpen_frame_done) {
        ESP_RETURN_ON_FALSE(esp_ptr_in_iram(cbs->on_sharpen_frame_done), ESP_ERR_INVALID_ARG, TAG, "on_sharpen_frame_done callback not in IRAM");
    }
    if (user_data) {
        ESP_RETURN_ON_FALSE(esp_ptr_internal(user_data), ESP_ERR_INVALID_ARG, TAG, "user context not in internal RAM");
    }
#endif
    proc->cbs.on_error = cbs->on_error;
    proc->cbs.on_sharpen_frame_done = cbs->on_sharpen_frame_done;
    proc->user_data = user_data;

    bool sharpen_isr_added;
    esp_os_enter_critical(&proc->spinlock);
    sharpen_isr_added = proc->isr_users.sharp_isr_added;
    esp_os_exit_critical(&proc->spinlock);

    if (cbs->on_sharpen_frame_done && !sharpen_isr_added) {
        ESP_RETURN_ON_ERROR(esp_isp_register_isr(proc, ISP_SUBMODULE_SHARPEN), TAG, "fail to register ISR");
    } else if (!cbs->on_sharpen_frame_done && sharpen_isr_added) {
        ESP_RETURN_ON_ERROR(esp_isp_deregister_isr(proc, ISP_SUBMODULE_SHARPEN), TAG, "fail to deregister ISR");
    }

    return ESP_OK;
}

esp_err_t esp_isp_recover_from_error(isp_proc_handle_t proc)
{
    ESP_RETURN_ON_FALSE(proc, ESP_ERR_INVALID_ARG, TAG, "invalid argument: null pointer");

    esp_os_enter_critical(&proc->spinlock);
    isp_ll_clear_intr(proc->hal.hw, ISP_RECOVERABLE_ERROR_MASK);
    isp_ll_enable_intr(proc->hal.hw, ISP_RECOVERABLE_ERROR_MASK, true);
    esp_os_exit_critical(&proc->spinlock);

    return ESP_OK;
}

esp_err_t esp_isp_enable(isp_proc_handle_t proc)
{
    ESP_RETURN_ON_FALSE(proc, ESP_ERR_INVALID_ARG, TAG, "invalid argument: null pointer");
    isp_fsm_t expected_fsm = ISP_FSM_INIT;
    ESP_RETURN_ON_FALSE(atomic_compare_exchange_strong(&proc->isp_fsm, &expected_fsm, ISP_FSM_ENABLE), ESP_ERR_INVALID_STATE, TAG, "processor isn't in init state");
    ESP_RETURN_ON_FALSE(proc->bypass_isp == false, ESP_ERR_INVALID_STATE, TAG, "processor is configured to be bypassed");

    isp_ll_enable(proc->hal.hw, true);

    return ESP_OK;
}

esp_err_t esp_isp_disable(isp_proc_handle_t proc)
{
    ESP_RETURN_ON_FALSE(proc, ESP_ERR_INVALID_ARG, TAG, "invalid argument: null pointer");
    isp_fsm_t expected_fsm = ISP_FSM_ENABLE;
    ESP_RETURN_ON_FALSE(atomic_compare_exchange_strong(&proc->isp_fsm, &expected_fsm, ISP_FSM_INIT), ESP_ERR_INVALID_STATE, TAG, "processor isn't in enable state");

    isp_ll_enable(proc->hal.hw, false);

    return ESP_OK;
}

/*---------------------------------------------------------------
                      INTR
---------------------------------------------------------------*/
static void IRAM_ATTR s_isp_isr_dispatcher(void *arg)
{
    isp_processor_t *proc = (isp_processor_t *)arg;
    bool need_yield = false;

    //Check and clear hw events
    uint32_t af_events = isp_hal_check_clear_intr_event(&proc->hal, ISP_LL_EVENT_AF_MASK);
    uint32_t awb_events = isp_hal_check_clear_intr_event(&proc->hal, ISP_LL_EVENT_AWB_MASK);
    uint32_t ae_events = isp_hal_check_clear_intr_event(&proc->hal, ISP_LL_EVENT_AE_MASK);
    uint32_t sharp_events = isp_hal_check_clear_intr_event(&proc->hal, ISP_LL_EVENT_SHARP_MASK);
    uint32_t hist_events = isp_hal_check_clear_intr_event(&proc->hal, ISP_LL_EVENT_HIST_MASK);
    uint32_t error_events = isp_hal_check_clear_intr_event(&proc->hal, ISP_LL_EVENT_ERROR_MASK);

    bool do_dispatch = false;
    //Deal with hw events
    if (af_events) {
        esp_os_enter_critical_isr(&proc->spinlock);
        do_dispatch = proc->isr_users.af_isr_added;
        esp_os_exit_critical_isr(&proc->spinlock);

        if (do_dispatch) {
            need_yield |= esp_isp_af_isr(proc, af_events);
        }
        do_dispatch = false;
    }
    if (awb_events) {
        esp_os_enter_critical_isr(&proc->spinlock);
        do_dispatch = proc->isr_users.awb_isr_added;
        esp_os_exit_critical_isr(&proc->spinlock);

        if (do_dispatch) {
            need_yield |= esp_isp_awb_isr(proc, awb_events);
        }
        do_dispatch = false;
    }
    if (ae_events) {
        esp_os_enter_critical_isr(&proc->spinlock);
        do_dispatch = proc->isr_users.ae_isr_added;
        esp_os_exit_critical_isr(&proc->spinlock);

        if (do_dispatch) {
            need_yield |= esp_isp_ae_isr(proc, ae_events);
        }
        do_dispatch = false;
    }
    if (sharp_events) {
        esp_os_enter_critical_isr(&proc->spinlock);
        do_dispatch = proc->isr_users.sharp_isr_added;
        esp_os_exit_critical_isr(&proc->spinlock);

        if (do_dispatch) {
            need_yield |= esp_isp_sharpen_isr(proc, sharp_events);
        }
        do_dispatch = false;
    }
    if (hist_events) {
        esp_os_enter_critical_isr(&proc->spinlock);
        do_dispatch = proc->isr_users.hist_isr_added;
        esp_os_exit_critical_isr(&proc->spinlock);

        if (do_dispatch) {
            need_yield |= esp_isp_hist_isr(proc, hist_events);
        }
        do_dispatch = false;
    }

    if (error_events) {
        uint32_t recoverable_error_events = error_events & ISP_RECOVERABLE_ERROR_MASK;
        if (recoverable_error_events) {
            esp_os_enter_critical_isr(&proc->spinlock);
            isp_ll_enable_intr(proc->hal.hw, recoverable_error_events, false);
            esp_os_exit_critical_isr(&proc->spinlock);

            if (proc->cbs.on_error) {
                esp_isp_error_evt_data_t edata = {
                    .error_type = ESP_ISP_ERROR_TYPE_ASYNC_FIFO_OVF,
                };
                need_yield |= proc->cbs.on_error(proc, &edata, proc->user_data);
            } else {
                ESP_EARLY_LOGE(TAG, "fifo overflow");
            }
        }
        if ((error_events & ISP_LL_EVENT_DATA_TYPE_ERR) || (error_events & ISP_LL_EVENT_DATA_TYPE_SETTING_ERR)) {
            ESP_EARLY_LOGE(TAG, "data type error");
        }
        if ((error_events & ISP_LL_EVENT_BUF_FULL)) {
            //This error does not affect the operation of the ISP
            ESP_EARLY_LOGD(TAG, "buffer full");
        }
        if ((error_events & ISP_LL_EVENT_HVNUM_SETTING_ERR) || (error_events & ISP_LL_EVENT_MIPI_HNUM_UNMATCH)) {
            ESP_EARLY_LOGE(TAG, "hnum / vnum setting error");
        }
        if (error_events & ISP_LL_EVENT_GAMMA_XCOORD_ERR) {
            ESP_EARLY_LOGE(TAG, "gamma xcoord error");
        }
        if (error_events & ISP_LL_EVENT_CROP_ERR) {
            ESP_EARLY_LOGE(TAG, "crop error");
        }
    }

    if (need_yield) {
        portYIELD_FROM_ISR();
    }
}

esp_err_t esp_isp_register_isr(isp_proc_handle_t proc, isp_submodule_t submodule)
{
    esp_err_t ret = ESP_FAIL;
    ESP_RETURN_ON_FALSE(proc, ESP_ERR_INVALID_ARG, TAG, "invalid argument: null pointer");

    bool do_alloc = false;
    esp_os_enter_critical(&proc->spinlock);
    proc->isr_ref_counts++;
    if (proc->isr_ref_counts == 1) {
        assert(!proc->intr_hdl);
        do_alloc = true;
    }

    switch (submodule) {
    case ISP_SUBMODULE_AF:
        proc->isr_users.af_isr_added = true;
        break;
    case ISP_SUBMODULE_AWB:
        proc->isr_users.awb_isr_added = true;
        break;
    case ISP_SUBMODULE_AE:
        proc->isr_users.ae_isr_added = true;
        break;
    case ISP_SUBMODULE_SHARPEN:
        proc->isr_users.sharp_isr_added = true;
        break;
    case ISP_SUBMODULE_HIST:
        proc->isr_users.hist_isr_added = true;
        break;
    default:
        break;
    }
    esp_os_exit_critical(&proc->spinlock);

    if (do_alloc) {
        ret = esp_intr_alloc(isp_hw_info.instances[proc->proc_id].irq, ISP_INTR_ALLOC_FLAGS | proc->intr_priority,
                             s_isp_isr_dispatcher, (void *)proc, &proc->intr_hdl);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "no intr source");
            return ret;
        }
        esp_intr_enable(proc->intr_hdl);
    }

    return ESP_OK;
}

esp_err_t esp_isp_deregister_isr(isp_proc_handle_t proc, isp_submodule_t submodule)
{
    esp_err_t ret = ESP_FAIL;
    ESP_RETURN_ON_FALSE(proc, ESP_ERR_INVALID_ARG, TAG, "invalid argument: null pointer");

    bool do_free = false;
    esp_os_enter_critical(&proc->spinlock);
    proc->isr_ref_counts--;
    assert(proc->isr_ref_counts >= 0);
    if (proc->isr_ref_counts == 0) {
        assert(proc->intr_hdl);
        do_free = true;
    }

    switch (submodule) {
    case ISP_SUBMODULE_AF:
        proc->isr_users.af_isr_added = false;
        break;
    case ISP_SUBMODULE_AWB:
        proc->isr_users.awb_isr_added = false;
        break;
    case ISP_SUBMODULE_AE:
        proc->isr_users.ae_isr_added = false;
        break;
    case ISP_SUBMODULE_SHARPEN:
        proc->isr_users.sharp_isr_added = false;
        break;
    case ISP_SUBMODULE_HIST:
        proc->isr_users.hist_isr_added = false;
        break;
    default:
        break;
    }
    esp_os_exit_critical(&proc->spinlock);

    if (do_free) {
        esp_intr_disable(proc->intr_hdl);
        ret = esp_intr_free(proc->intr_hdl);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    return ESP_OK;
}
