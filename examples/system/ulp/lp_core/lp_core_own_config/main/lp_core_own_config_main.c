/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/* Loads the sensor program, starts the LP core and prints the results. */

#include <stdio.h>
#include <inttypes.h>
#include "esp_err.h"
#include "ulp_lp_core.h"
#include "sensor.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* The sensor program's binary, embedded into the application image by
   ulp_subproject_add() in main/CMakeLists.txt. */
extern const uint8_t sensor_bin_start[] asm("_binary_sensor_bin_start");
extern const uint8_t sensor_bin_end[] asm("_binary_sensor_bin_end");

#define SENSOR_TIMEOUT_MS 1000

void app_main(void)
{
    ESP_ERROR_CHECK(ulp_lp_core_load_binary(sensor_bin_start, sensor_bin_end - sensor_bin_start));

    ulp_lp_core_cfg_t cfg = {
        .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU,
    };
    ESP_ERROR_CHECK(ulp_lp_core_run(&cfg));

    /* The sensor program sets ulp_done after it writes its results to LP memory. */
    for (int waited_ms = 0; __atomic_load_n(&ulp_done, __ATOMIC_ACQUIRE) == 0; waited_ms += 10) {
        if (waited_ms >= SENSOR_TIMEOUT_MS) {
            printf("application: the sensor program did not finish within %d ms\n", SENSOR_TIMEOUT_MS);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    printf("application: sensor samples at %" PRIu32 " Hz\n", ulp_sample_rate_hz);
    printf("application: sensor buffer holds %" PRIu32 " samples\n", ulp_buffer_capacity);
    printf("application: sensor checksum %" PRIu32 "\n", ulp_checksum);
}
