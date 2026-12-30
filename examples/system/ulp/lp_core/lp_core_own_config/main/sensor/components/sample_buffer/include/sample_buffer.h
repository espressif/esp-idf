/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/* Functions that fill the sample buffer of the sensor program and get its capacity. */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Get the capacity of the buffer, which holds one second of samples.
 *
 * @return Capacity of the buffer in samples.
 */
uint32_t sample_buffer_capacity(void);

/**
 * @brief Fill the buffer with test samples.
 *
 * @return Sum of the samples written.
 */
uint32_t sample_buffer_fill(void);

#ifdef __cplusplus
}
#endif
