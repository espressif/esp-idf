/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Create and acquire the OpenThread PM lock for light sleep management.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_STATE if already initialized
 *      - An ESP PM error if lock creation or acquisition fails
 */
esp_err_t esp_openthread_sleep_init(void);

/**
 * @brief Release the OpenThread PM lock if held and delete it.
 *
 * @note The OpenThread main loop must not be running.
 *
 * @return
 *      - ESP_OK if the lock was deleted or did not exist
 *      - An ESP PM error if lock release or deletion fails
 */
esp_err_t esp_openthread_sleep_deinit(void);

/**
 * @brief Release the PM lock while the radio sleeps and reacquire it when the radio wakes.
 */
void esp_openthread_sleep_process(void);

#ifdef __cplusplus
}
#endif
