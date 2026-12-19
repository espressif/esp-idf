/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Re-enable ASSIST_DEBUG/BUS_MONITOR DRAM0 exception monitor after waking up from sleep.
 */
void esp_debug_assist_dram0_monitor_restore(void);

#ifdef __cplusplus
}
#endif
