/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include "esp_err.h"
#include "ulp_lp_core.h"
#include "ulp_main.h"

/**
 * LP core baseline integration app for size metrics.
 *
 * Loads a minimal LP core program that only increments a counter, woken up
 * periodically by the LP timer, so the size metrics measure the floor of the
 * LP core runtime: startup code, LP timer handling, linker script layout and
 * the LP core toolchain.
 *
 * This app keeps runtime behavior minimal and source-frozen.
 * Any size change is attributable to SDK changes, not application code changes.
 */

extern const uint8_t ulp_main_bin_start[] asm("_binary_ulp_main_bin_start");
extern const uint8_t ulp_main_bin_end[]   asm("_binary_ulp_main_bin_end");

void app_main(void)
{
    ESP_ERROR_CHECK(ulp_lp_core_load_binary(ulp_main_bin_start, ulp_main_bin_end - ulp_main_bin_start));
    ulp_lp_core_cfg_t cfg = {
        .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER,
        .lp_timer_sleep_duration_us = 1000000,
    };
    ESP_ERROR_CHECK(ulp_lp_core_run(&cfg));
    printf("lp_core_baseline app_main started, counter %" PRIu32 "\n", ulp_counter);
}
