/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#pragma once

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Mount the LittleFS partition that stores the LVGL image files.
 */
void example_init_filesystem(void);

/**
 * @brief Initialize LVGL on top of the given Parallel IO LCD panel.
 *
 * This creates the display, flush callback, tick timer and LVGL task, then starts the demo UI.
 *
 * @param io_handle     Parallel IO panel IO handle.
 * @param panel_handle  LCD panel handle.
 * @param h_res         Horizontal resolution in pixels.
 * @param v_res         Vertical resolution in pixels.
 */
void example_init_lvgl(esp_lcd_panel_io_handle_t io_handle, esp_lcd_panel_handle_t panel_handle, int h_res, int v_res);

#ifdef __cplusplus
}
#endif
