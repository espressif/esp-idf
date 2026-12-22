/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*******************************************************************************
 * NOTICE
 * The hal is not public api, don't use in application code.
 * See readme.md in hal/include/hal/readme.md
 ******************************************************************************/

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sdmmc_dev_t *sdmmc_soc_handle_t;

/**
 * @brief Context of the HAL
 */
typedef struct {
    sdmmc_soc_handle_t dev;   // SDMMC SOC layer handle (i.e. register base address)
} sdmmc_hal_context_t;

/**
 * @brief Init the sdmmc hal context.
 *
 * @param hal Context of the HAL
 */
void sdmmc_hal_init(sdmmc_hal_context_t *hal);

/**
 * @brief Deinit the sdmmc hal context.
 *
 * @param hal Context of the HAL
 */
void sdmmc_hal_deinit(sdmmc_hal_context_t *hal);

/**
 * @brief Abort any active SDMMC IDMAC transfer and reset the DMA, FIFO, and controller.
 *
 * Each step waits with a bounded timeout so a wedged host cannot stall a restart.
 * The caller must ensure the SDMMC bus clock is enabled before calling this function.
 *
 * @param hal Context of the HAL
 * @return true if all abort and reset steps completed within their timeouts,
 *         false if any step timed out
 */
bool sdmmc_hal_abort_dma(sdmmc_hal_context_t *hal);

#ifdef __cplusplus
}
#endif
