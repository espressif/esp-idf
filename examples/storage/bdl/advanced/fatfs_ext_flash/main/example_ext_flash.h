/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#pragma once

#include "esp_err.h"
#include "esp_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize an external SPI NOR chip on the default SPI host IOMUX pins.
 *
 * The returned chip stays owned by the caller. Releasing a BDL created with
 * esp_flash_get_blockdev() does not deinitialize the chip.
 */
esp_err_t example_ext_flash_init(esp_flash_t **out);

/** Undo example_ext_flash_init(). Safe to call with NULL. */
esp_err_t example_ext_flash_deinit(esp_flash_t *chip);

#ifdef __cplusplus
}
#endif
