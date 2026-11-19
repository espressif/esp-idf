/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_rom_sys.h"
#include "hal/sdmmc_hal.h"
#include "hal/sdmmc_ll.h"

#define SDMMC_HAL_IDMAC_IDLE_TIMEOUT_US     5000
#define SDMMC_HAL_DMA_REQ_TIMEOUT_US        5000
#define SDMMC_HAL_DMA_REQ_POLL_STEP_US      10
#define SDMMC_HAL_RESET_TIMEOUT_US          1000
#define SDMMC_HAL_POLL_STEP_US              1

bool sdmmc_hal_abort_dma(sdmmc_hal_context_t *hal)
{
    sdmmc_dev_t *hw = hal->dev;
    bool ok = true;
    uint32_t waited_us;

    /* Stop IDMAC from issuing new bursts/descriptor fetches, then wait for
     * any in-flight bus transaction to complete before pulsing resets.
     * Note: do not assert on timeout here — this runs on the cache-disabled
     * restart path (where __assert_func lives in flash), and dma_req can
     * legitimately stay asserted after disabling DMA mid-RX until the
     * subsequent DMA/FIFO resets clear it. */
    sdmmc_ll_enable_dma(hw, false);

    for (waited_us = 0; waited_us < SDMMC_HAL_IDMAC_IDLE_TIMEOUT_US; waited_us += SDMMC_HAL_POLL_STEP_US) {
        if (sdmmc_ll_is_idmac_idle(hw)) {
            break;
        }
        esp_rom_delay_us(SDMMC_HAL_POLL_STEP_US);
    }
    if (waited_us >= SDMMC_HAL_IDMAC_IDLE_TIMEOUT_US) {
        ok = false;
    }

    for (waited_us = 0; waited_us < SDMMC_HAL_DMA_REQ_TIMEOUT_US; waited_us += SDMMC_HAL_DMA_REQ_POLL_STEP_US) {
        if (!sdmmc_ll_is_dma_req_active(hw)) {
            break;
        }
        esp_rom_delay_us(SDMMC_HAL_DMA_REQ_POLL_STEP_US);
    }
    if (waited_us >= SDMMC_HAL_DMA_REQ_TIMEOUT_US) {
        ok = false;
    }

    sdmmc_ll_reset_idmac(hw);
    for (waited_us = 0; waited_us < SDMMC_HAL_RESET_TIMEOUT_US; waited_us += SDMMC_HAL_POLL_STEP_US) {
        if (sdmmc_ll_is_idmac_reset_done(hw)) {
            break;
        }
        esp_rom_delay_us(SDMMC_HAL_POLL_STEP_US);
    }
    if (waited_us >= SDMMC_HAL_RESET_TIMEOUT_US) {
        ok = false;
    }

    sdmmc_ll_reset_dma(hw);
    for (waited_us = 0; waited_us < SDMMC_HAL_RESET_TIMEOUT_US; waited_us += SDMMC_HAL_POLL_STEP_US) {
        if (sdmmc_ll_is_dma_reset_done(hw)) {
            break;
        }
        esp_rom_delay_us(SDMMC_HAL_POLL_STEP_US);
    }
    if (waited_us >= SDMMC_HAL_RESET_TIMEOUT_US) {
        ok = false;
    }

    sdmmc_ll_reset_fifo(hw);
    for (waited_us = 0; waited_us < SDMMC_HAL_RESET_TIMEOUT_US; waited_us += SDMMC_HAL_POLL_STEP_US) {
        if (sdmmc_ll_is_fifo_reset_done(hw)) {
            break;
        }
        esp_rom_delay_us(SDMMC_HAL_POLL_STEP_US);
    }
    if (waited_us >= SDMMC_HAL_RESET_TIMEOUT_US) {
        ok = false;
    }

    sdmmc_ll_reset_all(hw);
    for (waited_us = 0; waited_us < SDMMC_HAL_RESET_TIMEOUT_US; waited_us += SDMMC_HAL_POLL_STEP_US) {
        if (sdmmc_ll_is_all_reset_done(hw)) {
            break;
        }
        esp_rom_delay_us(SDMMC_HAL_POLL_STEP_US);
    }
    if (waited_us >= SDMMC_HAL_RESET_TIMEOUT_US) {
        ok = false;
    }

    sdmmc_ll_clear_interrupt(hw, 0xFFFFFFFF);
    sdmmc_ll_clear_idsts_interrupt(hw, 0x1FF);
    return ok;
}
