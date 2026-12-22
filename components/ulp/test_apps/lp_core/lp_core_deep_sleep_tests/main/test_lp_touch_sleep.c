/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "soc/soc_caps.h"
#include "unity.h"
#include "test_utils.h"
#include "driver/touch_sens.h"
#include "hal/touch_sensor_ll.h"
#include "ulp_lp_core.h"
#include "lp_sleep_common.h"
#include "lp_sleep_payload.h"
#include "lp_core_test_app_touch_sleep.h"
#include "lp_core_test_app_touch_wkup_sleep.h"

extern const uint8_t lp_core_test_app_touch_sleep_bin_start[]
asm("_binary_lp_core_test_app_touch_sleep_bin_start");
extern const uint8_t lp_core_test_app_touch_sleep_bin_end[]
asm("_binary_lp_core_test_app_touch_sleep_bin_end");

extern const uint8_t lp_core_test_app_touch_wkup_sleep_bin_start[]
asm("_binary_lp_core_test_app_touch_wkup_sleep_bin_start");
extern const uint8_t lp_core_test_app_touch_wkup_sleep_bin_end[]
asm("_binary_lp_core_test_app_touch_wkup_sleep_bin_end");

/* Use 5% of benchmark so HP-awake vs deep-sleep baseline drift (~1-2.5% on
 * ESP32-S31) stays well below the release threshold (thresh - hysteresis)
 * while simulated touch (+12.4% on ESP32-S31, +22% on ESP32-P4) still trips
 * with ample margin. */
#define TOUCH_ACTIVE_THRESH_PERCENT 5
#define TOUCH_INIT_SCAN_TIMES       3

static RTC_DATA_ATTR uint32_t s_touch_thresh_before[TOUCH_SAMPLE_CFG_NUM];
static RTC_DATA_ATTR uint16_t s_touch_charge_times_before[TOUCH_SAMPLE_CFG_NUM];
static RTC_DATA_ATTR uint16_t s_touch_interval_before;
static RTC_DATA_ATTR uint32_t s_touch_engaged_before;

static void lp_touch_init(bool enable_wakeup)
{
    touch_sensor_sample_config_t sample_cfg[TOUCH_SAMPLE_CFG_NUM] = {
        TOUCH_SENSOR_V3_DEFAULT_SAMPLE_CONFIG(1, 1, 1),
        TOUCH_SENSOR_V3_DEFAULT_SAMPLE_CONFIG(2, 1, 1),
        TOUCH_SENSOR_V3_DEFAULT_SAMPLE_CONFIG(4, 1, 1),
    };
    touch_sensor_config_t sens_cfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(TOUCH_SAMPLE_CFG_NUM, sample_cfg);
    touch_sensor_filter_config_t filter_cfg = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
    touch_channel_config_t chan_cfg = {
        .active_thresh = {5000, 2500, 1000},
    };
    touch_sensor_handle_t touch = NULL;
    touch_channel_handle_t chan = NULL;

    TEST_ESP_OK(touch_sensor_new_controller(&sens_cfg, &touch));
    TEST_ESP_OK(touch_sensor_config_filter(touch, &filter_cfg));
    TEST_ESP_OK(touch_sensor_new_channel(touch, LP_SLEEP_TOUCH_CHANNEL, &chan_cfg, &chan));

#if !SOC_IS(ESP32S31)
    touch_ll_enable_internal_capacitor(true);
    touch_ll_set_internal_capacitor(0);
#endif

    TEST_ESP_OK(touch_sensor_enable(touch));
    for (int i = 0; i < TOUCH_INIT_SCAN_TIMES; i++) {
        TEST_ESP_OK(touch_sensor_trigger_oneshot_scanning(touch, 2000));
    }
    TEST_ESP_OK(touch_sensor_disable(touch));

    uint32_t benchmark[TOUCH_SAMPLE_CFG_NUM] = {};
    TEST_ESP_OK(touch_channel_read_data(chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, benchmark));
    for (int i = 0; i < TOUCH_SAMPLE_CFG_NUM; i++) {
        TEST_ASSERT_GREATER_THAN_UINT32(0, benchmark[i]);
        chan_cfg.active_thresh[i] = (benchmark[i] * TOUCH_ACTIVE_THRESH_PERCENT) / 100;
        if (chan_cfg.active_thresh[i] == 0) {
            chan_cfg.active_thresh[i] = 1;
        }
        printf("Touch init sampler %d: benchmark %" PRIu32 " thresh %" PRIu32 "\n",
               i, benchmark[i], chan_cfg.active_thresh[i]);
    }
    TEST_ESP_OK(touch_sensor_reconfig_channel(chan, &chan_cfg));

    if (enable_wakeup) {
        touch_sleep_config_t sleep_cfg = {
            .slp_wakeup_lvl = TOUCH_DEEP_SLEEP_WAKEUP,
        };
        TEST_ESP_OK(touch_sensor_config_sleep_wakeup(touch, &sleep_cfg));
    } else {
        TEST_ESP_OK(esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON));
    }

    TEST_ESP_OK(touch_sensor_enable(touch));
    TEST_ESP_OK(touch_sensor_start_continuous_scanning(touch));

    s_touch_engaged_before = touch_ll_sample_cfg_get_engaged_num();
    touch_ll_get_measure_interval_ticks(&s_touch_interval_before);
    for (int i = 0; i < TOUCH_SAMPLE_CFG_NUM; i++) {
        s_touch_thresh_before[i] = touch_ll_get_chan_active_threshold(LP_SLEEP_TOUCH_CHANNEL, i);
        touch_ll_get_charge_times(i, &s_touch_charge_times_before[i]);
    }
}

static void lp_touch_check_retention(void)
{
    uint16_t interval_now = 0;
    touch_ll_get_measure_interval_ticks(&interval_now);

    TEST_ASSERT_TRUE_MESSAGE(touch_ll_is_fsm_repeated_timer_enabled(),
                             "Touch FSM repeated timer did not stay enabled across deep sleep");
    TEST_ASSERT_EQUAL_UINT32(s_touch_engaged_before, touch_ll_sample_cfg_get_engaged_num());
    TEST_ASSERT_EQUAL_UINT16(s_touch_interval_before, interval_now);

    for (int i = 0; i < TOUCH_SAMPLE_CFG_NUM; i++) {
        uint16_t ct_now = 0;
        touch_ll_get_charge_times(i, &ct_now);
        TEST_ASSERT_EQUAL_UINT32(s_touch_thresh_before[i],
                                 touch_ll_get_chan_active_threshold(LP_SLEEP_TOUCH_CHANNEL, i));
        TEST_ASSERT_EQUAL_UINT16(s_touch_charge_times_before[i], ct_now);
    }
}

static void lp_touch_cleanup(void)
{
    touch_ll_stop_fsm_repeated_timer();
    touch_ll_enable_fsm_timer(false);
    touch_ll_enable_scan_mask(TOUCH_LL_FULL_CHANNEL_MASK, false);
    touch_ll_interrupt_disable(TOUCH_LL_INTR_MASK_ALL);
    touch_ll_interrupt_clear(TOUCH_LL_INTR_MASK_ALL);
#if !SOC_IS(ESP32S31)
    touch_ll_set_internal_capacitor(0);
    touch_ll_enable_internal_capacitor(false);
#endif
    touch_ll_enable_out_gate(false);
    touch_ll_enable_module_clock(false);
}

static void lp_touch_check_readings(void)
{
    const uint32_t chan_bit = 1U << LP_SLEEP_TOUCH_CHANNEL;

    lp_sleep_expect_ulp_wakeup();

    TEST_ASSERT_EQUAL(ESP_OK, (esp_err_t)ulp_touch_ret_bench_before);
    TEST_ASSERT_EQUAL(ESP_OK, (esp_err_t)ulp_touch_ret_smooth_before);
    TEST_ASSERT_EQUAL(ESP_OK, (esp_err_t)ulp_touch_ret_raw_before);
    TEST_ASSERT_EQUAL(ESP_OK, (esp_err_t)ulp_touch_ret_bench_during);
    TEST_ASSERT_EQUAL(ESP_OK, (esp_err_t)ulp_touch_ret_smooth_during);
    TEST_ASSERT_EQUAL(ESP_OK, (esp_err_t)ulp_touch_ret_raw_during);

    printf("LP touch active mask: before=0x%" PRIx32 " during=0x%" PRIx32 " after=0x%" PRIx32 "\n",
           ulp_touch_active_before, ulp_touch_active_during, ulp_touch_active_after);
    TEST_ASSERT_EQUAL_HEX32(0, ulp_touch_active_before & chan_bit);
    TEST_ASSERT_EQUAL_HEX32(chan_bit, ulp_touch_active_during & chan_bit);
    TEST_ASSERT_EQUAL_HEX32(0, ulp_touch_active_after & chan_bit);

    uint32_t increased_samplers = 0;
    for (int i = 0; i < TOUCH_SAMPLE_CFG_NUM; i++) {
        uint32_t bench_before = ulp_touch_bench_before[i];
        uint32_t smooth_before = ulp_touch_smooth_before[i];
        uint32_t raw_before = ulp_touch_raw_before[i];
        uint32_t bench_during = ulp_touch_bench_during[i];
        uint32_t smooth_during = ulp_touch_smooth_during[i];
        uint32_t raw_during = ulp_touch_raw_during[i];

        printf("LP touch sampler %d: before(bench=%" PRIu32 " smooth=%" PRIu32 " raw=%" PRIu32 ") "
               "during(bench=%" PRIu32 " smooth=%" PRIu32 " raw=%" PRIu32 ")\n",
               i, bench_before, smooth_before, raw_before,
               bench_during, smooth_during, raw_during);

        TEST_ASSERT_GREATER_THAN_UINT32(0, bench_before);
        TEST_ASSERT_GREATER_THAN_UINT32(0, smooth_before);
        TEST_ASSERT_GREATER_THAN_UINT32(0, raw_before);
        TEST_ASSERT_GREATER_THAN_UINT32(0, smooth_during);
        TEST_ASSERT_GREATER_THAN_UINT32(0, raw_during);
        if (smooth_during > smooth_before) {
            increased_samplers++;
        }
    }
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2, increased_samplers);

    lp_touch_check_retention();
}

static void lp_touch_run(bool load_binary)
{
    lp_sleep_run(lp_core_test_app_touch_sleep_bin_start, lp_core_test_app_touch_sleep_bin_end,
                 ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER, load_binary);
    hp_core_deep_sleep_enter();
}

static void lp_touch_sleeper_first(void)
{
    lp_touch_init(false);
    lp_touch_run(true);
}

static void lp_touch_sleeper_second(void)
{
    lp_touch_check_readings();

    /* Keep touch configuration without reinitializing; only re-apply HP's
     * RTC_PERIPH keep-on request which resets after deep sleep. */
    TEST_ESP_OK(esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON));
    lp_touch_run(false);
}

static void lp_touch_sleeper_check(void)
{
    lp_touch_check_readings();
    lp_touch_cleanup();
}

#if SOC_TOUCH_SUPPORT_SLEEP_WAKEUP
static void lp_touch_wkup_enter_deep_sleep(void)
{
    printf("SLEEPER_SLEEP\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(50));
    /* Do not enable ULP wakeup here: HP must wake from touchpad wakeup only. */
    esp_deep_sleep_start();
    TEST_FAIL_MESSAGE("Should have entered deep sleep");
}

static void lp_touch_wkup_check(void)
{
    const uint32_t chan_bit = 1U << LP_SLEEP_TOUCH_CHANNEL;

    TEST_ASSERT_EQUAL(ESP_RST_DEEPSLEEP, esp_reset_reason());
    uint32_t causes = esp_sleep_get_wakeup_causes();
    printf("Touch wakeup causes: 0x%" PRIx32 " active_mask=0x%" PRIx32 "\n",
           causes, ulp_touch_wkup_active_mask);
    TEST_ASSERT_MESSAGE(causes & BIT(ESP_SLEEP_WAKEUP_TOUCHPAD),
                        "HP did not wake from touchpad");
    TEST_ASSERT_MESSAGE(!(causes & BIT(ESP_SLEEP_WAKEUP_ULP)),
                        "HP unexpectedly woke from ULP instead of touchpad");
    TEST_ASSERT_EQUAL_HEX32(chan_bit, ulp_touch_wkup_active_mask & chan_bit);

    lp_touch_check_retention();
}

static void lp_touch_wait_inactive(void)
{
    const uint32_t chan_bit = 1U << LP_SLEEP_TOUCH_CHANNEL;
    uint32_t active = 0;

    for (int waited_ms = 0; waited_ms < LP_SLEEP_TOUCH_TIMEOUT_MS; waited_ms += 10) {
        touch_ll_get_active_channel_mask(&active);
        if ((active & chan_bit) == 0) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    printf("Touch channel still active after release: active_mask=0x%" PRIx32 " fsm_timer=%d\n",
           active, touch_ll_is_fsm_repeated_timer_enabled());
    for (int i = 0; i < TOUCH_SAMPLE_CFG_NUM; i++) {
        uint32_t bench = 0;
        uint32_t smooth = 0;
        touch_ll_read_chan_data(LP_SLEEP_TOUCH_CHANNEL, i, TOUCH_LL_READ_BENCHMARK, &bench);
        touch_ll_read_chan_data(LP_SLEEP_TOUCH_CHANNEL, i, TOUCH_LL_READ_SMOOTH, &smooth);
        printf("  sampler %d: bench=%" PRIu32 " smooth=%" PRIu32 " thresh=%" PRIu32 "\n",
               i, bench, smooth, touch_ll_get_chan_active_threshold(LP_SLEEP_TOUCH_CHANNEL, i));
    }
    TEST_FAIL_MESSAGE("Touch channel stayed active after release");
}

static void lp_touch_wkup_sleeper_first(void)
{
    lp_touch_init(true);
    lp_sleep_run(lp_core_test_app_touch_wkup_sleep_bin_start, lp_core_test_app_touch_wkup_sleep_bin_end,
                 ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER, true);
    lp_touch_wkup_enter_deep_sleep();
}

static void lp_touch_wkup_sleeper_second(void)
{
    lp_touch_wkup_check();
    lp_touch_wait_inactive();

    /* Re-enable sleep wakeup trigger without reinitializing touch hardware. */
    TEST_ESP_OK(esp_sleep_enable_touchpad_wakeup());
    TEST_ESP_OK(esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON));
    lp_sleep_run(lp_core_test_app_touch_wkup_sleep_bin_start, lp_core_test_app_touch_wkup_sleep_bin_end,
                 ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER, false);
    lp_touch_wkup_enter_deep_sleep();
}

static void lp_touch_wkup_sleeper_check(void)
{
    lp_touch_wkup_check();
    lp_touch_cleanup();
}

TEST_CASE_MULTIPLE_STAGES(
    "LP touch wakeup from deep sleep",
    "[lp_core][lp_touch_wkup_sleep][test_env=generic][timeout=120][deepsleep]",
    lp_touch_wkup_sleeper_first,
    lp_touch_wkup_sleeper_second,
    lp_touch_wkup_sleeper_check);
#endif

TEST_CASE_MULTIPLE_STAGES(
    "LP touch readings, threshold detection, and retention during deep sleep",
    "[lp_core][lp_touch_sleep][test_env=generic][timeout=120][deepsleep]",
    lp_touch_sleeper_first,
    lp_touch_sleeper_second,
    lp_touch_sleeper_check);
