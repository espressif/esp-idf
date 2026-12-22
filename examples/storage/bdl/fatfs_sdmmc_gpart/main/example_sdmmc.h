/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#pragma once

#include "esp_err.h"
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize the SDMMC host and probe the card.
 *
 * The returned card pointer is owned by the caller and must stay alive for
 * as long as any BDL created with sdmmc_get_blockdev() is in use.
 * Releasing the SD BDL does not deinitialize the card.
 */
esp_err_t example_sdmmc_init(sdmmc_card_t **out_card);

/** Undo example_sdmmc_init(). Safe to call with NULL. */
void example_sdmmc_deinit(sdmmc_card_t *card);

#ifdef __cplusplus
}
#endif
