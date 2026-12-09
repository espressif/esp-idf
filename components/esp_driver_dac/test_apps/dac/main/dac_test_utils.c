/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdbool.h>
#include <limits.h>
#include <stdio.h>
#include <sys/param.h>
#include "dac_test_utils.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

#define SAMPLE_PER_PERIOD 10
#define MEASUREMENT_PERIODS 40

#define DIV_ROUND(n, d) (((n) + ((d) / 2)) / (d))

static void wait_until(int64_t target_time_us)
{
    while (esp_timer_get_time() < target_time_us) {
        esp_rom_delay_us(1);
    }
}

uint32_t adc_freq_measure(uint32_t expected_freq_hz)
{
    /**
     * @note An ADC oneshot conversion may take up to 100 us. The expected frequency is therefore limited
     *       to ensure an adequate sampling rate relative to the waveform frequency.
     */
    if (expected_freq_hz == 0 || expected_freq_hz > 1000) {
        puts("Expected frequency must be in the range (0, 1000] Hz");
        return 0;
    }
    const uint32_t expected_period_us = DIV_ROUND(1000000, expected_freq_hz);
    const int64_t target_sample_gap_us = DIV_ROUND(expected_period_us, SAMPLE_PER_PERIOD);

    // Estimate the ADC code range from 3 periods of the waveform.
    int estimation_min = INT_MAX, estimation_max = INT_MIN;
    for (size_t i = 0; i < 3 * SAMPLE_PER_PERIOD; i++) {
        int64_t t = esp_timer_get_time();
        int value = adc_read();
        estimation_min = MIN(estimation_min, value);
        estimation_max = MAX(estimation_max, value);
        wait_until(t + target_sample_gap_us);
    }
    const int low_threshold = estimation_min + (estimation_max - estimation_min) * 30 / 100;
    const int high_threshold = estimation_min + (estimation_max - estimation_min) * 70 / 100;
    printf("Estimated min/max: %d/%d, thresholds: %d/%d\n", estimation_min, estimation_max, low_threshold, high_threshold);

    // Count rising edges of the waveform by polling the ADC.
    size_t edge_count = 0;
    bool seen_low = false;
    int64_t first_edge_us = 0, last_edge_us = 0;
    const int64_t deadline_us = esp_timer_get_time() + expected_period_us * MEASUREMENT_PERIODS * 2;
    // Note: To measure N periods, we need to capture N+1 rising edges.
    while (edge_count <= MEASUREMENT_PERIODS && esp_timer_get_time() < deadline_us) {
        int64_t t = esp_timer_get_time();
        int value = adc_read();

        if (value <= low_threshold) {
            seen_low = true;
        } else if (seen_low && value >= high_threshold) {
            if (edge_count == 0) {
                first_edge_us = t;
            }
            last_edge_us = t;
            edge_count++;
            seen_low = false;
        }

        wait_until(t + target_sample_gap_us);
    }
    const int64_t span_us = last_edge_us - first_edge_us;

    printf("Captured %zu rising edges in %" PRId64 " us\n", edge_count, span_us);

    if (edge_count != MEASUREMENT_PERIODS + 1) {
        puts("Not enough rising edges captured");
        return 0;
    }
    return DIV_ROUND(MEASUREMENT_PERIODS * 1000000, span_us);
}
