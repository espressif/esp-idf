/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "soc/sdmmc_periph.h"

typedef struct {
    uint32_t sdmmc_status;      ///< masked SDMMC interrupt status
    uint32_t dma_status;        ///< masked DMA interrupt status
} sdmmc_event_t;

#define SDMMC_HOST_CLOCK_UPDATE_CMD_TIMEOUT_US           1000 * 1000
#define SDMMC_HOST_START_CMD_TIMEOUT_US                  1000 * 1000
#define SDMMC_HOST_RESET_TIMEOUT_US                      5000 * 1000

esp_err_t sdmmc_host_reset(void);

/**
 * @brief Bring the controller back to a clean state after a failed or aborted transaction
 *
 * Stops and resets the internal DMA controller, resets the controller, FIFO and DMA interface,
 * discards pending interrupts and events, and reloads the clock settings into the CIU.
 * This doesn't change the state of the card.
 *
 * @param slot  slot used by the failed transaction
 *
 * @return ESP_OK, or ESP_ERR_TIMEOUT if the controller reset or clock update didn't complete
 */
esp_err_t sdmmc_host_reset_after_error(int slot);

esp_err_t sdmmc_host_start_command(int slot, sdmmc_hw_cmd_t cmd, uint32_t arg);

esp_err_t sdmmc_host_wait_for_event(int tick_count, sdmmc_event_t* out_event);

void sdmmc_host_dma_prepare(void* data_ptr, size_t data_size, size_t block_size);

void sdmmc_host_dma_stop(void);

void sdmmc_host_dma_resume(void);

bool sdmmc_host_card_busy(void);

void sdmmc_host_enable_clk_cmd11(int slot, bool enable);

esp_err_t sdmmc_host_set_cclk_always_on_internal(int slot, bool cclk_always_on);

esp_err_t sdmmc_host_transaction_handler_init(void);

void sdmmc_host_transaction_handler_deinit(void);

/**
 * @brief Take the lock that serializes transactions on all slots
 *
 * Clock settings, the command register and the DMA descriptors are shared by
 * both slots. Anything that changes them outside of a transaction must hold
 * this lock, otherwise it races with a transaction running on the other slot.
 *
 * @return ESP_OK, or ESP_ERR_INVALID_STATE if the host is not initialized
 */
esp_err_t sdmmc_host_transaction_lock(void);

void sdmmc_host_transaction_unlock(void);
