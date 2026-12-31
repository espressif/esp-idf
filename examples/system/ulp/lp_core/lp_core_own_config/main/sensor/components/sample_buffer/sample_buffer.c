/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/* Sample buffer of the sensor program. */

#include "sdkconfig.h"
#include "sample_buffer.h"

/* Put in the .sensor_samples input section, which sample_buffer.lf maps to the
   output section of the same name. */
__attribute__((section(".sensor_samples")))
static volatile uint16_t samples[CONFIG_SENSOR_SAMPLE_RATE_HZ];

uint32_t sample_buffer_capacity(void)
{
    return CONFIG_SENSOR_SAMPLE_RATE_HZ;
}

uint32_t sample_buffer_fill(void)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < CONFIG_SENSOR_SAMPLE_RATE_HZ; i++) {
        samples[i] = (uint16_t)i;
        sum += samples[i];
    }
    return sum;
}
