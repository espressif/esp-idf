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
 * @brief Switch L1 D-cache arbitration strategy to strategy 0 before entering light sleep.
 */
void esp_cache_arbiter_sleep_prepare(void);

/**
 * @brief Restore L1 D-cache arbitration strategy after waking up from light sleep.
 */
void esp_cache_arbiter_sleep_restore(void);

#ifdef __cplusplus
}
#endif
