/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_private/io_mux.h"
#include "esp_private/critical_section.h"
#include "hal/rtc_io_ll.h"

// Protects s_rtc_io_status and the LP IO clock updates that follow from it. Do not add a separate lock for
// s_rtc_io_status: the RTC IO driver calls the functions below with rtc_spinlock held, but other callers do not
// hold it, so the two locks would be taken in opposite orders.
extern portMUX_TYPE rtc_spinlock;

static rtc_io_status_t s_rtc_io_status = {
    .rtc_io_enabled_cnt = { 0 },
    .rtc_io_using_mask = 0
};

void io_mux_enable_lp_io_clock(gpio_num_t gpio_num, bool enable)
{
    uint32_t rtc_io_num = gpio_num - RTCIO_LL_GPIO_NUM_OFFSET;
    assert(rtc_io_num < SOC_RTCIO_PIN_COUNT);
    esp_os_enter_critical(&rtc_spinlock);
    if (enable) {
        if (s_rtc_io_status.rtc_io_enabled_cnt[rtc_io_num] == 0) {
            s_rtc_io_status.rtc_io_using_mask |= (1ULL << rtc_io_num);
        }
        s_rtc_io_status.rtc_io_enabled_cnt[rtc_io_num]++;
    } else if (!enable && (s_rtc_io_status.rtc_io_enabled_cnt[rtc_io_num] > 0)) {
        s_rtc_io_status.rtc_io_enabled_cnt[rtc_io_num]--;
        if (s_rtc_io_status.rtc_io_enabled_cnt[rtc_io_num] == 0) {
            s_rtc_io_status.rtc_io_using_mask &= ~(1ULL << rtc_io_num);
        }
    }
    if (s_rtc_io_status.rtc_io_using_mask == 0) {
        rtcio_ll_enable_io_clock(false);
    } else {
        rtcio_ll_enable_io_clock(true);
    }
    esp_os_exit_critical(&rtc_spinlock);
}

void io_mux_force_disable_lp_io_clock(gpio_num_t gpio_num)
{
    uint32_t rtc_io_num = gpio_num - RTCIO_LL_GPIO_NUM_OFFSET;
    assert(rtc_io_num < SOC_RTCIO_PIN_COUNT);
    esp_os_enter_critical(&rtc_spinlock);
    s_rtc_io_status.rtc_io_enabled_cnt[rtc_io_num] = 0;
    s_rtc_io_status.rtc_io_using_mask &= ~(1ULL << rtc_io_num);
    if (s_rtc_io_status.rtc_io_using_mask == 0) {
        rtcio_ll_enable_io_clock(false);
    }
    esp_os_exit_critical(&rtc_spinlock);
}

bool io_mux_is_lp_io_in_use(gpio_num_t gpio_num)
{
    uint32_t rtc_io_num = gpio_num - RTCIO_LL_GPIO_NUM_OFFSET;
    assert(rtc_io_num < SOC_RTCIO_PIN_COUNT);
    return s_rtc_io_status.rtc_io_enabled_cnt[rtc_io_num] > 0;
}
