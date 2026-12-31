/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <string.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "esp_check.h"
#include "esp_log.h"
#include "hal/dma_types.h"
#include "hal/hal_utils.h"
#include "hal/i2s_ll.h"
#include "driver/i2s_common.h"
#include "driver/i2s_tdm.h"
#include "i2s_private.h"

#define TAG                         "i2s_recomb"
#define I2S_RECOMB_EOF_NUM_MAX      0xFFFFU

struct i2s_recomb_buf_txn_t {
    i2s_chan_handle_t endpoints[SOC_I2S_RX_RECOMB_CHANNEL_NUM];
    i2s_dma_t prepared[SOC_I2S_RX_RECOMB_CHANNEL_NUM];
    bool has_prepared[SOC_I2S_RX_RECOMB_CHANNEL_NUM];
};

static esp_err_t recomb_check_slot_constraints(i2s_slot_mode_t slot_mode, uint32_t slot_mask,
                                               uint32_t *out_active_slots)
{
    ESP_RETURN_ON_FALSE(slot_mode != I2S_SLOT_MODE_MONO, ESP_ERR_NOT_SUPPORTED, TAG,
                        "RX recomb does not support mono slot mode");
    uint32_t active_slots = (uint32_t)__builtin_popcount(slot_mask);
    ESP_RETURN_ON_FALSE(active_slots >= 1 && active_slots <= SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN,
                        ESP_ERR_NOT_SUPPORTED, TAG,
                        "RX recomb requires 1..%d enabled TDM slots, got %"PRIu32,
                        SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN, active_slots);
    if (out_active_slots) {
        *out_active_slots = active_slots;
    }
    return ESP_OK;
}

static esp_err_t recomb_check_prereqs(i2s_chan_handle_t owner, i2s_tdm_config_t **out_tdm_cfg, uint32_t *out_active_slots)
{
    ESP_RETURN_ON_FALSE(owner->dir == I2S_DIR_RX, ESP_ERR_INVALID_ARG, TAG,
                        "RX recomb requires an RX channel");
    ESP_RETURN_ON_ERROR(i2s_channel_check_reconfig_state(owner), TAG,
                        "invalid state for RX recomb operation");
    ESP_RETURN_ON_FALSE(owner->mode == I2S_COMM_MODE_TDM, ESP_ERR_NOT_SUPPORTED, TAG,
                        "RX recomb requires TDM mode");
    ESP_RETURN_ON_FALSE(owner->controller->id == I2S_NUM_0, ESP_ERR_NOT_SUPPORTED, TAG,
                        "RX recomb is only supported on I2S0");
    ESP_RETURN_ON_FALSE(I2S_CHANNEL_USES_DMA(owner), ESP_ERR_NOT_SUPPORTED, TAG,
                        "RX recomb requires the DMA memory path");

    i2s_tdm_config_t *tdm_cfg = (i2s_tdm_config_t *)owner->mode_info;
    ESP_RETURN_ON_FALSE(tdm_cfg, ESP_ERR_INVALID_STATE, TAG, "initialization not complete");
    ESP_RETURN_ON_ERROR(recomb_check_slot_constraints(tdm_cfg->slot_cfg.slot_mode,
                                                      (uint32_t)tdm_cfg->slot_cfg.slot_mask,
                                                      out_active_slots),
                        TAG, "unsupported TDM slot configuration for RX recomb");
    *out_tdm_cfg = tdm_cfg;
    return ESP_OK;
}

static esp_err_t recomb_parse_order(uint32_t slot_mask, const uint8_t *slot_order, size_t slot_num,
                                    uint32_t *parsed_slot_num, uint32_t *style, uint32_t *order_reg)
{
    ESP_RETURN_ON_FALSE(slot_order, ESP_ERR_INVALID_ARG, TAG, "recomb slot_order is NULL");
    ESP_RETURN_ON_FALSE(slot_num > 0 && slot_num <= SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN,
                        ESP_ERR_INVALID_ARG, TAG, "invalid recomb slot_num %zu", slot_num);

    int input_of_slot[16];
    int input_num = 0;
    for (int slot = 0; slot < 16; slot++) {
        if (slot_mask & (1U << slot)) {
            input_of_slot[slot] = input_num++;
        } else {
            input_of_slot[slot] = -1;
        }
    }

    uint32_t style_val = 0;
    uint32_t order_val = 0;
    bool used_input[SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN] = { 0 };
    for (size_t i = 0; i < slot_num; i++) {
        uint8_t slot = slot_order[i];
        ESP_RETURN_ON_FALSE(slot < 16 && input_of_slot[slot] >= 0, ESP_ERR_INVALID_ARG, TAG,
                            "recomb slot %u is not enabled in TDM slot_mask", (unsigned)slot);
        int input_ch = input_of_slot[slot];
        ESP_RETURN_ON_FALSE(input_ch < SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN && !used_input[input_ch],
                            ESP_ERR_INVALID_ARG, TAG,
                            "recomb order duplicates slot %u", (unsigned)slot);
        used_input[input_ch] = true;
        style_val |= 1U << input_ch;
        order_val |= ((uint32_t)input_ch & 0x3U) << (i * 2);
    }
    *parsed_slot_num = (uint32_t)slot_num;
    *style = style_val;
    *order_reg = order_val;
    return ESP_OK;
}

static esp_err_t recomb_build_default_order(uint32_t slot_mask, uint8_t out_slots[SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN],
                                            uint32_t *out_slot_num, uint32_t *out_style, uint32_t *out_order)
{
    size_t count = 0;
    memset(out_slots, 0, SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN);
    for (int slot = 0; slot < 16 && count < SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN; slot++) {
        if (slot_mask & (1U << slot)) {
            out_slots[count++] = (uint8_t)slot;
        }
    }
    return recomb_parse_order(slot_mask, out_slots, count, out_slot_num, out_style, out_order);
}

static esp_err_t recomb_create_group(i2s_chan_handle_t owner, uint32_t slot_mask, i2s_recomb_group_t **out_group)
{
    i2s_recomb_group_t *group = heap_caps_calloc(1, sizeof(*group), I2S_MEM_ALLOC_CAPS);
    ESP_RETURN_ON_FALSE(group, ESP_ERR_NO_MEM, TAG, "no memory for RX recomb group");

    uint8_t default_slots[SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN] = { 0 };
    uint32_t slot_num = 0;
    uint32_t style = 0;
    uint32_t order = 0;
    esp_err_t ret = recomb_build_default_order(slot_mask, default_slots, &slot_num, &style, &order);
    if (ret != ESP_OK) {
        free(group);
        return ret;
    }

    group->endpoints[0] = owner;
    group->endpoint_count = 1;
    group->slot_mask_generation = 1;

    memcpy(owner->recomb_slot_order, default_slots, sizeof(owner->recomb_slot_order));
    owner->recomb_slot_num = slot_num;
    owner->recomb_style = style;
    owner->recomb_order = order;
    owner->recomb_order_generation = group->slot_mask_generation;
    owner->recomb_id = 0;

    *out_group = group;
    return ESP_OK;
}

static void recomb_rollback_new_group(i2s_chan_handle_t owner, i2s_recomb_group_t *group)
{
    if (!group) {
        return;
    }
    portENTER_CRITICAL(&g_i2s.spinlock);
    owner->recomb_group = NULL;
    owner->recomb_id = -1;
    portEXIT_CRITICAL(&g_i2s.spinlock);
    owner->recomb_slot_num = 0;
    owner->recomb_style = 0;
    owner->recomb_order = 0;
    owner->recomb_order_generation = 0;
    memset(owner->recomb_slot_order, 0, sizeof(owner->recomb_slot_order));
    free(group);
}

bool i2s_recomb_find_registered_controller(const i2s_controller_t *controller, i2s_chan_handle_t handle)
{
    if (!controller) {
        return false;
    }
    if (controller->tx_chan == handle) {
        return true;
    }
    if (controller->rx_chan) {
        i2s_recomb_group_t *group = controller->rx_chan->recomb_group;
        if (group) {
            for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
                if (group->endpoints[i] == handle) {
                    return true;
                }
            }
            return false;
        }
        return controller->rx_chan == handle;
    }
    return false;
}

bool i2s_recomb_all_orders_valid(i2s_chan_handle_t owner)
{
    i2s_recomb_group_t *group = owner ? owner->recomb_group : NULL;
    if (!group || group->endpoint_count == 0) {
        return false;
    }
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_chan_handle_t ep = group->endpoints[i];
        if (!ep) {
            continue;
        }
        if (ep->recomb_order_generation != group->slot_mask_generation) {
            return false;
        }
    }
    return true;
}

static void recomb_hw_deinit(i2s_dev_t *dev)
{
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_ll_rx_set_recomb_dma_ch(dev, i, false, 0, 0, 0);
    }
    i2s_ll_rx_enable_recomb(dev, false);
    i2s_ll_rx_recomb_update(dev);
}

static void recomb_sync_hw_channels(i2s_chan_handle_t owner)
{
    i2s_recomb_group_t *group = owner->recomb_group;
    i2s_dev_t *hw = owner->controller->hal.dev;
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_chan_handle_t ep = group->endpoints[i];
        if (ep && ep->recomb_order_generation == group->slot_mask_generation) {
            i2s_ll_rx_set_recomb_dma_ch(hw, i, true, ep->recomb_style, ep->recomb_order, ep->dma.buf_size);
        } else {
            i2s_ll_rx_set_recomb_dma_ch(hw, i, false, 0, 0, 0);
        }
    }
    i2s_ll_rx_recomb_update(hw);
}

static void recomb_invalidate_orders(i2s_chan_handle_t owner)
{
    i2s_recomb_group_t *group = owner->recomb_group;
    i2s_dev_t *hw = owner->controller->hal.dev;
    group->slot_mask_generation++;
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_ll_rx_set_recomb_dma_ch(hw, i, false, 0, 0, 0);
    }
    i2s_ll_rx_recomb_update(hw);
    ESP_LOGW(TAG, "TDM RX slot_mask changed; reconfigure slot order on all RX recomb endpoints before enabling");
}

void i2s_recomb_reset_dma(i2s_chan_handle_t owner)
{
    i2s_recomb_group_t *group = owner->recomb_group;
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_chan_handle_t ep = group->endpoints[i];
        if (!ep || !ep->dma.dma_chan) {
            continue;
        }
        gdma_reset(ep->dma.dma_chan);
        ep->dma.link_index = 0;
    }
}

void i2s_recomb_start_dma(i2s_chan_handle_t owner)
{
    i2s_recomb_group_t *group = owner->recomb_group;
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_chan_handle_t ep = group->endpoints[i];
        if (!ep || !ep->dma.dma_chan) {
            continue;
        }
        i2s_dma_sync_buffers_for_start(&ep->dma);
        gdma_start(ep->dma.dma_chan, gdma_link_get_head_addr(ep->dma.dma_link));
    }
}

void i2s_recomb_stop_dma(i2s_chan_handle_t owner)
{
    i2s_recomb_group_t *group = owner->recomb_group;
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_chan_handle_t ep = group->endpoints[i];
        if (ep && ep->dma.dma_chan) {
            gdma_stop(ep->dma.dma_chan);
        }
    }
}

static void recomb_abort_buffers(i2s_recomb_buf_txn_t *txn)
{
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        if (txn->has_prepared[i]) {
            i2s_dma_release_buffers(&txn->prepared[i]);
            txn->has_prepared[i] = false;
        }
    }
}

static esp_err_t recomb_prepare_buffers(i2s_recomb_group_t *group, uint32_t data_bit_width,
                                        i2s_chan_handle_t extra_ep, i2s_chan_handle_t override_ep,
                                        uint32_t override_slot_num, i2s_recomb_buf_txn_t *txn)
{
    esp_err_t ret = ESP_OK;
    memset(txn, 0, sizeof(*txn));

    uint32_t bytes_per_sample = (data_bit_width + 7) / 8;
    uint32_t requested_frame_num = group->endpoints[0]->dma.frame_num;
    ESP_RETURN_ON_FALSE(bytes_per_sample > 0 && requested_frame_num > 0, ESP_ERR_INVALID_ARG, TAG,
                        "invalid data_bit_width or dma_frame_num");

    size_t common_align = 4;
    uint32_t max_slot_num = 0;
    uint32_t slot_nums[SOC_I2S_RX_RECOMB_CHANNEL_NUM] = { 0 };
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_chan_handle_t ep = group->endpoints[i];
        if (!ep && extra_ep && extra_ep->recomb_id == i) {
            ep = extra_ep;
        }
        txn->endpoints[i] = ep;
        if (!ep) {
            continue;
        }
        uint32_t slot_num = (ep == override_ep) ? override_slot_num : ep->recomb_slot_num;
        slot_nums[i] = slot_num;
        if (ep->dma.buf_alignment > common_align) {
            common_align = ep->dma.buf_alignment;
        }
        if (slot_num > max_slot_num) {
            max_slot_num = slot_num;
        }
    }
    ESP_RETURN_ON_FALSE(max_slot_num > 0, ESP_ERR_INVALID_ARG, TAG, "no active recomb endpoint");

    uint32_t step_q = (uint32_t)common_align / hal_utils_gcd((uint32_t)common_align, bytes_per_sample);
    uint32_t max_buf_size = MIN((uint32_t)DMA_DESCRIPTOR_BUFFER_MAX_SIZE, I2S_RECOMB_EOF_NUM_MAX) &
                            ~((uint32_t)common_align - 1);
    uint32_t max_frame_num = max_buf_size / (bytes_per_sample * max_slot_num);
    uint64_t up_frame_num = (((uint64_t)requested_frame_num + step_q - 1) / step_q) * step_q;

    uint32_t effective_frame_num = 0;
    if (up_frame_num <= max_frame_num) {
        effective_frame_num = (uint32_t)up_frame_num;
        if (effective_frame_num != requested_frame_num) {
            ESP_LOGI(TAG, "recomb effective_frame_num rounded up from %"PRIu32" to %"PRIu32" (align=%zu)",
                     requested_frame_num, effective_frame_num, common_align);
        }
    } else {
        uint32_t limit = MIN(requested_frame_num, max_frame_num);
        effective_frame_num = (limit / step_q) * step_q;
        ESP_RETURN_ON_FALSE(effective_frame_num > 0, ESP_ERR_INVALID_ARG, TAG,
                            "cannot find valid aligned recomb frame count (max_buf=%"PRIu32", align=%zu, max_slots=%"PRIu32")",
                            max_buf_size, common_align, max_slot_num);
        ESP_LOGW(TAG, "recomb effective_frame_num reduced from %"PRIu32" to %"PRIu32" (align=%zu, max_slots=%"PRIu32")",
                 requested_frame_num, effective_frame_num, common_align, max_slot_num);
    }

    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        i2s_chan_handle_t ep = txn->endpoints[i];
        if (!ep) {
            continue;
        }
        uint32_t target_buf_size = effective_frame_num * bytes_per_sample * slot_nums[i];
        if (ep->dma.bufs != NULL && ep->dma.buf_size == target_buf_size) {
            continue;
        }
        txn->prepared[i] = ep->dma;
        txn->prepared[i].bufs = NULL;
        txn->prepared[i].dma_link = NULL;
        txn->prepared[i].curr_ptr = NULL;
        txn->prepared[i].rw_pos = 0;
        txn->prepared[i].link_index = 0;
        txn->prepared[i].buf_size = 0;
        ESP_GOTO_ON_ERROR(i2s_dma_setup_buffers(&txn->prepared[i], target_buf_size),
                          err, TAG, "allocate recomb DMA buffers failed for interface %d", i);
        txn->has_prepared[i] = true;
    }
    return ESP_OK;

err:
    recomb_abort_buffers(txn);
    return ret;
}

static void recomb_commit_buffers(i2s_recomb_buf_txn_t *txn)
{
    for (int i = 0; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        if (!txn->has_prepared[i]) {
            continue;
        }
        i2s_chan_handle_t ep = txn->endpoints[i];
        i2s_dma_t old_dma = ep->dma;
        ep->dma = txn->prepared[i];
        txn->has_prepared[i] = false;
        i2s_dma_release_buffers(&old_dma);
        if (ep->msg_queue) {
            xQueueReset(ep->msg_queue);
        }
    }
}

esp_err_t i2s_recomb_slot_reconfig_begin(i2s_chan_handle_t owner, i2s_slot_mode_t slot_mode,
                                         uint32_t slot_mask, uint32_t data_bit_width,
                                         i2s_recomb_buf_txn_t **out_txn)
{
    ESP_RETURN_ON_ERROR(recomb_check_slot_constraints(slot_mode, slot_mask, NULL),
                        TAG, "unsupported TDM slot configuration for RX recomb");
    i2s_recomb_buf_txn_t *txn = calloc(1, sizeof(*txn));
    ESP_RETURN_ON_FALSE(txn, ESP_ERR_NO_MEM, TAG, "no memory for recomb buffer transaction");
    esp_err_t ret = recomb_prepare_buffers(owner->recomb_group, data_bit_width, NULL, NULL, 0, txn);
    if (ret != ESP_OK) {
        free(txn);
        return ret;
    }
    *out_txn = txn;
    return ESP_OK;
}

void i2s_recomb_slot_reconfig_commit(i2s_chan_handle_t owner, i2s_recomb_buf_txn_t *txn,
                                     uint32_t active_slots, bool slot_mask_changed)
{
    recomb_commit_buffers(txn);
    free(txn);

    i2s_ll_rx_set_recomb_ext_ch_num(owner->controller->hal.dev, active_slots - 1);
    if (slot_mask_changed) {
        recomb_invalidate_orders(owner);
    } else {
        recomb_sync_hw_channels(owner);
    }
    i2s_recomb_group_t *group = owner->recomb_group;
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
    }
}

void i2s_recomb_slot_reconfig_abort(i2s_recomb_buf_txn_t *txn)
{
    if (!txn) {
        return;
    }
    recomb_abort_buffers(txn);
    free(txn);
}

void i2s_recomb_delete_forked(i2s_chan_handle_t handle)
{
    i2s_recomb_group_t *group = handle->recomb_group;
    i2s_dev_t *hw = handle->controller->hal.dev;
    int id = handle->recomb_id;

    i2s_ll_rx_set_recomb_dma_ch(hw, id, false, 0, 0, 0);
    i2s_ll_rx_recomb_update(hw);
    portENTER_CRITICAL(&g_i2s.spinlock);
    group->endpoints[id] = NULL;
    group->endpoint_count--;
    handle->recomb_id = -1;
    portEXIT_CRITICAL(&g_i2s.spinlock);

    i2s_channel_free_data_resources(handle);
    free(handle);
}

void i2s_recomb_deinit_group(i2s_chan_handle_t owner)
{
    i2s_recomb_group_t *group = owner->recomb_group;
    i2s_dev_t *hw = owner->controller->hal.dev;

    recomb_hw_deinit(hw);
    portENTER_CRITICAL(&g_i2s.spinlock);
    group->endpoints[0] = NULL;
    group->endpoint_count = 0;
    owner->recomb_group = NULL;
    owner->recomb_id = -1;
    portEXIT_CRITICAL(&g_i2s.spinlock);

    free(group);
}

esp_err_t i2s_channel_fork(i2s_chan_handle_t handle, i2s_chan_handle_t *ret_handle)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, ret_handle);

    esp_err_t ret = ESP_OK;
    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    i2s_recomb_group_t *new_group = NULL;
    i2s_chan_handle_t ep = NULL;
    i2s_tdm_config_t *tdm_cfg = NULL;
    uint32_t active_slots = 0;
    int free_id = -1;

    ESP_GOTO_ON_FALSE(!i2s_recomb_is_forked(handle), ESP_ERR_INVALID_ARG, err, TAG,
                      "a forked RX channel cannot be forked again");
    ESP_GOTO_ON_ERROR(recomb_check_prereqs(handle, &tdm_cfg, &active_slots), err, TAG,
                      "RX recomb prerequisites not met");

    i2s_recomb_group_t *group = handle->recomb_group;
    if (group) {
        ESP_GOTO_ON_FALSE(i2s_recomb_all_orders_valid(handle), ESP_ERR_INVALID_STATE, err, TAG,
                          "all recomb endpoints must have valid slot orders before forking");
        for (int i = 1; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
            if (group->endpoints[i] == NULL) {
                free_id = i;
                break;
            }
        }
        ESP_GOTO_ON_FALSE(free_id >= 0, ESP_ERR_INVALID_STATE, err, TAG,
                          "maximum number of RX recomb endpoints (%d) reached", SOC_I2S_RX_RECOMB_CHANNEL_NUM);
    } else {
        ESP_GOTO_ON_ERROR(recomb_create_group(handle, (uint32_t)tdm_cfg->slot_cfg.slot_mask, &new_group),
                          err, TAG, "create RX recomb group failed");
        group = new_group;
        free_id = 1;
    }

    ep = heap_caps_calloc(1, sizeof(struct i2s_channel_obj_t), I2S_MEM_ALLOC_CAPS);
    ESP_GOTO_ON_FALSE(ep, ESP_ERR_NO_MEM, err, TAG, "no memory for forked channel handle");
    ep->controller = handle->controller;
    ep->mode = I2S_COMM_MODE_TDM;
    ep->dir = I2S_DIR_RX;
    ep->state = I2S_CHAN_STATE_READY;
    ep->destination = handle->destination;
    ep->intr_prio_flags = handle->intr_prio_flags;
    ep->dma.desc_num = handle->dma.desc_num;
    ep->dma.frame_num = handle->dma.frame_num;
    ep->dma.burst_size = handle->dma.burst_size;
    ep->dma.buffer_in_psram = handle->dma.buffer_in_psram;
    ep->dma.buf_alignment = 4;

    memcpy(ep->recomb_slot_order, handle->recomb_slot_order, sizeof(ep->recomb_slot_order));
    ep->recomb_slot_num = handle->recomb_slot_num;
    ep->recomb_style = handle->recomb_style;
    ep->recomb_order = handle->recomb_order;
    ep->recomb_order_generation = group->slot_mask_generation;
    ep->recomb_group = group;
    ep->recomb_id = free_id;

    ESP_GOTO_ON_ERROR(i2s_prepare_dma(ep), err, TAG, "allocate recomb GDMA channel failed");
    ESP_GOTO_ON_ERROR(i2s_channel_alloc_data_sync(ep, ep->dma.desc_num), err, TAG,
                      "allocate recomb queue/semaphore failed");
    ESP_GOTO_ON_ERROR(i2s_init_dma_intr(ep, I2S_INTR_ALLOC_FLAGS), err, TAG,
                      "initialize recomb DMA interrupt failed");

    i2s_recomb_buf_txn_t txn = { 0 };
    ESP_GOTO_ON_ERROR(recomb_prepare_buffers(group, tdm_cfg->slot_cfg.data_bit_width, ep, NULL, 0, &txn),
                      err, TAG, "prepare recomb buffers failed");

    /* Commit point: all fallible allocations have succeeded. */
    recomb_commit_buffers(&txn);
    portENTER_CRITICAL(&g_i2s.spinlock);
    if (new_group) {
        handle->recomb_group = group;
    }
    group->endpoints[free_id] = ep;
    group->endpoint_count++;
    portEXIT_CRITICAL(&g_i2s.spinlock);

    i2s_dev_t *hw = handle->controller->hal.dev;
    if (new_group) {
        i2s_ll_rx_set_recomb_ext_ch_num(hw, active_slots - 1);
        i2s_ll_rx_enable_recomb(hw, true);
    }
    recomb_sync_hw_channels(handle);

    *ret_handle = ep;
    i2s_channel_unlock(locked_controller);
    ESP_LOGD(TAG, "forked RX recomb endpoint on I2S0 interface %d, slots=%"PRIu32", buf=%"PRIu32,
             free_id, ep->recomb_slot_num, ep->dma.buf_size);
    return ESP_OK;

err:
    if (ep) {
        i2s_channel_free_data_resources(ep);
        free(ep);
    }
    if (new_group) {
        recomb_rollback_new_group(handle, new_group);
        recomb_hw_deinit(handle->controller->hal.dev);
        i2s_ll_rx_set_eof_num(handle->controller->hal.dev, handle->dma.buf_size);
    }
    i2s_channel_unlock(locked_controller);
    return ret;
}

esp_err_t i2s_channel_reconfig_tdm_slot_order(i2s_chan_handle_t handle,
                                              const i2s_tdm_slot_order_config_t *config)
{
    I2S_NULL_POINTER_CHECK(TAG, handle);
    I2S_NULL_POINTER_CHECK(TAG, config);

    esp_err_t ret = ESP_OK;
    i2s_controller_t *locked_controller = i2s_channel_lock(handle);
    i2s_chan_handle_t owner = i2s_recomb_get_owner(handle);

    i2s_recomb_group_t *new_group = NULL;
    i2s_tdm_config_t *tdm_cfg = NULL;
    uint32_t active_slots = 0;
    uint32_t new_slot_num = 0;
    uint32_t new_style = 0;
    uint32_t new_order = 0;

    ESP_GOTO_ON_ERROR(recomb_check_prereqs(owner, &tdm_cfg, &active_slots), err, TAG,
                      "RX recomb prerequisites not met");
    ESP_GOTO_ON_ERROR(recomb_parse_order((uint32_t)tdm_cfg->slot_cfg.slot_mask,
                                         config->slot_order, config->slot_num,
                                         &new_slot_num, &new_style, &new_order),
                      err, TAG, "invalid recomb slot order");

    i2s_recomb_group_t *group = owner->recomb_group;
    if (!group) {
        ESP_GOTO_ON_ERROR(recomb_create_group(owner, (uint32_t)tdm_cfg->slot_cfg.slot_mask, &new_group),
                          err, TAG, "create RX recomb group failed");
        group = new_group;
    }

    i2s_recomb_buf_txn_t txn = { 0 };
    ESP_GOTO_ON_ERROR(recomb_prepare_buffers(group, tdm_cfg->slot_cfg.data_bit_width,
                                             NULL, handle, new_slot_num, &txn),
                      err, TAG, "prepare recomb buffers failed");

    /* Commit point: all fallible checks and allocations have succeeded. */
    recomb_commit_buffers(&txn);
    memset(handle->recomb_slot_order, 0, sizeof(handle->recomb_slot_order));
    memcpy(handle->recomb_slot_order, config->slot_order, config->slot_num);
    handle->recomb_slot_num = new_slot_num;
    handle->recomb_style = new_style;
    handle->recomb_order = new_order;
    handle->recomb_order_generation = group->slot_mask_generation;

    if (new_group) {
        portENTER_CRITICAL(&g_i2s.spinlock);
        owner->recomb_group = group;
        portEXIT_CRITICAL(&g_i2s.spinlock);
    }

    i2s_dev_t *hw = owner->controller->hal.dev;
    if (new_group) {
        i2s_ll_rx_set_recomb_ext_ch_num(hw, active_slots - 1);
        i2s_ll_rx_enable_recomb(hw, true);
    }
    recomb_sync_hw_channels(owner);

    i2s_channel_unlock(locked_controller);
    ESP_LOGD(TAG, "updated RX recomb slot order on interface %d, slots=%"PRIu32", buf=%"PRIu32,
             handle->recomb_id, handle->recomb_slot_num, handle->dma.buf_size);
    return ESP_OK;

err:
    if (new_group) {
        recomb_rollback_new_group(owner, new_group);
        recomb_hw_deinit(owner->controller->hal.dev);
        i2s_ll_rx_set_eof_num(owner->controller->hal.dev, owner->dma.buf_size);
    }
    i2s_channel_unlock(locked_controller);
    return ret;
}
