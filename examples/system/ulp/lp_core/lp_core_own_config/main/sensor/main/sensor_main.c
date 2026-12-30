/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/* Sensor program that runs on the LP core. */

#include <stdint.h>
#include "sdkconfig.h"
#include "sample_buffer.h"

/* Read by the application as ulp_sample_rate_hz, ulp_buffer_capacity,
   ulp_checksum and ulp_done. */
uint32_t sample_rate_hz;
uint32_t buffer_capacity;
uint32_t checksum;
uint32_t done;

int main(void)
{
    /* CONFIG_SENSOR_SAMPLE_RATE_HZ is the sensor program's own config option.
       sample_buffer declares it and main/sensor/sdkconfig sets it. */
    sample_rate_hz = CONFIG_SENSOR_SAMPLE_RATE_HZ;
    buffer_capacity = sample_buffer_capacity();
    checksum = sample_buffer_fill();
    /* Set last, so that the application reads the results only after they are written. */
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    return 0;
}
