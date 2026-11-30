/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdint.h>
#include "soc/soc_caps.h"
#include "hal/touch_sensor_ll.h"
#include "ulp_lp_core_utils.h"
#include "ulp_lp_core_touch.h"
#include "lp_sleep_payload.h"
#include "lp_sleep_finish.h"
#include "lp_touch_sim.h"

volatile int32_t touch_ret_bench_before;
volatile int32_t touch_ret_smooth_before;
volatile int32_t touch_ret_raw_before;
volatile int32_t touch_ret_bench_during;
volatile int32_t touch_ret_smooth_during;
volatile int32_t touch_ret_raw_during;

volatile uint32_t touch_bench_before[SOC_TOUCH_SAMPLE_CFG_NUM];
volatile uint32_t touch_smooth_before[SOC_TOUCH_SAMPLE_CFG_NUM];
volatile uint32_t touch_raw_before[SOC_TOUCH_SAMPLE_CFG_NUM];
volatile uint32_t touch_bench_during[SOC_TOUCH_SAMPLE_CFG_NUM];
volatile uint32_t touch_smooth_during[SOC_TOUCH_SAMPLE_CFG_NUM];
volatile uint32_t touch_raw_during[SOC_TOUCH_SAMPLE_CFG_NUM];

volatile uint32_t touch_active_before;
volatile uint32_t touch_active_during;
volatile uint32_t touch_active_after;

static uint32_t wait_for_active_state(bool expect_active)
{
    uint32_t active = 0;
    const uint32_t bit = 1U << LP_SLEEP_TOUCH_CHANNEL;
    const uint32_t max_polls = (LP_SLEEP_TOUCH_TIMEOUT_MS * 1000U) / LP_SLEEP_TOUCH_POLL_US;

    for (uint32_t i = 0; i < max_polls; i++) {
        ulp_lp_core_delay_us(LP_SLEEP_TOUCH_POLL_US);
        touch_ll_get_active_channel_mask(&active);
        if ((bool)(active & bit) == expect_active) {
            break;
        }
    }
    return active;
}

int main(void)
{
    uint32_t bench[SOC_TOUCH_SAMPLE_CFG_NUM] = {0};
    uint32_t smooth[SOC_TOUCH_SAMPLE_CFG_NUM] = {0};
    uint32_t raw[SOC_TOUCH_SAMPLE_CFG_NUM] = {0};
    uint32_t active = 0;
    lp_touch_sim_state_t sim = {0};

    ulp_lp_core_delay_us(LP_SLEEP_SETTLE_US);

    touch_ll_get_active_channel_mask(&active);
    touch_active_before = active;
    touch_ret_bench_before = lp_core_touch_pad_read_benchmark(LP_SLEEP_TOUCH_CHANNEL, bench);
    touch_ret_smooth_before = lp_core_touch_pad_filter_read_smooth(LP_SLEEP_TOUCH_CHANNEL, smooth);
    touch_ret_raw_before = lp_core_touch_pad_read_raw_data(LP_SLEEP_TOUCH_CHANNEL, raw);
    for (int i = 0; i < SOC_TOUCH_SAMPLE_CFG_NUM; i++) {
        touch_bench_before[i] = bench[i];
        touch_smooth_before[i] = smooth[i];
        touch_raw_before[i] = raw[i];
    }

    lp_touch_sim_press(&sim);
    touch_active_during = wait_for_active_state(true);
    ulp_lp_core_delay_us(LP_SLEEP_TOUCH_POLL_US);

    touch_ret_bench_during = lp_core_touch_pad_read_benchmark(LP_SLEEP_TOUCH_CHANNEL, bench);
    touch_ret_smooth_during = lp_core_touch_pad_filter_read_smooth(LP_SLEEP_TOUCH_CHANNEL, smooth);
    touch_ret_raw_during = lp_core_touch_pad_read_raw_data(LP_SLEEP_TOUCH_CHANNEL, raw);
    for (int i = 0; i < SOC_TOUCH_SAMPLE_CFG_NUM; i++) {
        touch_bench_during[i] = bench[i];
        touch_smooth_during[i] = smooth[i];
        touch_raw_during[i] = raw[i];
    }

    lp_touch_sim_release(&sim);
    touch_active_after = wait_for_active_state(false);

    lp_sleep_finish();
}
