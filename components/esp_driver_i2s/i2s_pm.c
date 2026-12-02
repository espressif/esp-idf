/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "i2s_private.h"

esp_pm_lock_type_t i2s_clk_src_select_pm_lock(i2s_clock_src_t clk_src)
{
    (void)clk_src;
    /* DFS-safe clock sources only require the peripheral and its source clock
     * to remain active while the channel is enabled. */
    return ESP_PM_NO_LIGHT_SLEEP;
}
