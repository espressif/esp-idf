/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"
#include "test_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/ledc.h"
#include "test_ledc_utils.h"
#include "esp_sleep.h"
#include "esp_private/sleep_cpu.h"
#include "esp_private/esp_sleep_internal.h"
#include "esp_private/esp_pmu.h"
#include "esp_private/sleep_retention.h"
#include "esp_private/ledc_priv.h"
#include "esp_rom_serial_output.h"

// Note. Test cases in this file cannot run one after another without reset

/**
 * @brief Test LEDC can still output PWM signal after light sleep
 *
 * @param allow_pd Whether to allow powering down the peripheral in light sleep
 */
static void test_ledc_sleep_retention(bool allow_pd)
{
    int pulse_count __attribute__((unused)) = 0;

    ledc_timer_config_t ledc_time_config = create_default_timer_config();
    TEST_ESP_OK(ledc_timer_config(&ledc_time_config));

    ledc_channel_config_t ledc_ch_config = initialize_channel_config();
    ledc_ch_config.sleep_mode = (allow_pd ? LEDC_SLEEP_MODE_NO_ALIVE_ALLOW_PD : LEDC_SLEEP_MODE_NO_ALIVE_NO_PD);
    TEST_ESP_OK(ledc_channel_config(&ledc_ch_config));

    vTaskDelay(50 / portTICK_PERIOD_MS);

    pulse_count = wave_count(200);
    TEST_ASSERT_UINT32_WITHIN(5, TEST_PWM_FREQ * 200 / 1000, pulse_count);

    esp_sleep_context_t sleep_ctx;
    esp_sleep_set_sleep_context(&sleep_ctx);

#if CONFIG_PM_ESP_SLEEP_POWER_DOWN_CPU
    TEST_ESP_OK(sleep_cpu_configure(true));
#endif
    TEST_ESP_OK(esp_sleep_enable_timer_wakeup(2 * 1000 * 1000));

    printf("Go to light sleep for 2 seconds\n");
    TEST_ESP_OK(esp_light_sleep_start());
    printf("Waked up! Let's see if LEDC peripheral can still work...\n");

#if CONFIG_PM_ESP_SLEEP_POWER_DOWN_CPU
    TEST_ESP_OK(sleep_cpu_configure(false));
#endif

    printf("Check if the sleep happened as expected\r\n");
    TEST_ASSERT_EQUAL(0, sleep_ctx.sleep_request_result);
#if SOC_PMU_SUPPORTED
    // check if the TOP power domain on/off as desired
    TEST_ASSERT_EQUAL(allow_pd ? PMU_SLEEP_PD_TOP : 0, (sleep_ctx.sleep_flags) & PMU_SLEEP_PD_TOP);
#endif
    esp_sleep_set_sleep_context(NULL);

    if (allow_pd) {
        // check if the RO duty_r register field get synced back
        TEST_ASSERT_EQUAL(4000, ledc_get_duty(TEST_SPEED_MODE, LEDC_CHANNEL_0));
    }

    pulse_count = wave_count(200);
    TEST_ASSERT_UINT32_WITHIN(5, TEST_PWM_FREQ * 200 / 1000, pulse_count);
}

TEST_CASE("ledc can output after light sleep (LEDC power domain xpd)", "[ledc]")
{
    test_ledc_sleep_retention(false);
}

#if SOC_LEDC_SUPPORT_SLEEP_RETENTION && CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP
TEST_CASE("ledc can output after light sleep (LEDC power domain pd)", "[ledc]")
{
    // test retention feature
    test_ledc_sleep_retention(true);

    // ledc driver does not have channel release, we will do retention release here to avoid memory leak
    sleep_retention_module_t module = ledc_reg_retention_info[0].module_id;
    sleep_retention_module_detach(module);
    sleep_retention_module_free(module);
    sleep_retention_module_deinit(module);
}
#endif

static const ledc_clk_cfg_t test_ledc_clk_in_slp[] = {
    LEDC_USE_RC_FAST_CLK,
#if SOC_LEDC_SUPPORT_XTAL_CLOCK
    LEDC_USE_XTAL_CLK,
#endif
};

static const int test_clks_num = sizeof(test_ledc_clk_in_slp) / sizeof(test_ledc_clk_in_slp[0]);

static void ledc_output_monitor(void)
{
    for (int i = 0; i < test_clks_num; i++) {
        unity_wait_for_signal("Go to light sleep for 3 seconds");
        vTaskDelay(500 / portTICK_PERIOD_MS);
        int pulse_count = wave_count(200);
        uint32_t acceptable_delta = (test_ledc_clk_in_slp[i] == LEDC_USE_RC_FAST_CLK) ? 20 : 5; // RC_FAST as the clk src has a bigger error range is reasonable
        TEST_ASSERT_UINT32_WITHIN(acceptable_delta, TEST_PWM_LOW_FREQ * 200 / 1000, pulse_count);
        unity_wait_for_signal("Waked up!");
    }
}

static void ledc_output_in_sleep(void)
{
    TEST_ESP_OK(esp_sleep_enable_timer_wakeup(3 * 1000 * 1000));

    ledc_channel_config_t ledc_ch_config = initialize_channel_config();
    ledc_ch_config.speed_mode = LEDC_LOW_SPEED_MODE;
    ledc_ch_config.sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE;
    TEST_ESP_OK(ledc_channel_config(&ledc_ch_config));

    for (int i = 0; i < test_clks_num; i++) {
        ledc_timer_config_t ledc_time_config = create_default_timer_config();
        ledc_time_config.speed_mode = LEDC_LOW_SPEED_MODE;
        ledc_time_config.clk_cfg = test_ledc_clk_in_slp[i];
        ledc_time_config.freq_hz = TEST_PWM_LOW_FREQ;
        TEST_ESP_OK(ledc_timer_config(&ledc_time_config));

        TEST_ESP_OK(ledc_update_duty(ledc_ch_config.speed_mode, ledc_ch_config.channel));

        unity_send_signal("Go to light sleep for 3 seconds");
        esp_rom_output_tx_wait_idle(CONFIG_ESP_CONSOLE_ROM_SERIAL_PORT_NUM); // wait until the signal sent
        TEST_ESP_OK(esp_light_sleep_start());
        unity_send_signal("Waked up!");

        TEST_ESP_OK(ledc_timer_pause(ledc_time_config.speed_mode, ledc_time_config.timer_num));
        ledc_time_config.deconfigure = 1;
        TEST_ESP_OK(ledc_timer_config(&ledc_time_config));
    }
}

TEST_CASE_MULTIPLE_DEVICES("ledc can output during light sleep", "[ledc][test_env=generic_multi_device]", ledc_output_in_sleep, ledc_output_monitor);

// The number of users that need the clock source to stay on during light sleep
static int32_t get_clk_sleep_users(esp_sleep_sub_mode_t mode)
{
    return esp_sleep_sub_mode_dump_config(NULL)[mode];
}

static void config_low_speed_timer(ledc_timer_t timer, ledc_clk_cfg_t clk_cfg)
{
    ledc_timer_config_t ledc_time_config = create_default_timer_config();
    ledc_time_config.speed_mode = LEDC_LOW_SPEED_MODE;
    ledc_time_config.timer_num = timer;
    ledc_time_config.clk_cfg = clk_cfg;
    ledc_time_config.freq_hz = TEST_PWM_LOW_FREQ;
    TEST_ESP_OK(ledc_timer_config(&ledc_time_config));
}

static esp_err_t delete_low_speed_timer(ledc_timer_t timer)
{
    ledc_timer_config_t ledc_time_config = {};
    ledc_time_config.speed_mode = LEDC_LOW_SPEED_MODE;
    ledc_time_config.timer_num = timer;
    ledc_time_config.deconfigure = true;
    TEST_ESP_OK(ledc_timer_pause(LEDC_LOW_SPEED_MODE, timer));
    return ledc_timer_config(&ledc_time_config);
}

static void config_keep_alive_channel(ledc_channel_t channel, int gpio_num, ledc_timer_t timer)
{
    ledc_channel_config_t ledc_ch_config = initialize_channel_config();
    ledc_ch_config.speed_mode = LEDC_LOW_SPEED_MODE;
    ledc_ch_config.channel = channel;
    ledc_ch_config.gpio_num = gpio_num;
    ledc_ch_config.timer_sel = timer;
    ledc_ch_config.sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE;
    TEST_ESP_OK(ledc_channel_config(&ledc_ch_config));
}

TEST_CASE("ledc keeps the clock on in light sleep after another timer is deleted", "[ledc]")
{
    const int32_t users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE);
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    config_low_speed_timer(LEDC_TIMER_1, LEDC_USE_RC_FAST_CLK);
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_1));
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_0));
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
}

#if SOC_LEDC_SUPPORT_XTAL_CLOCK
TEST_CASE("ledc keeps the new clock on in light sleep after a clock source change", "[ledc]")
{
    const int32_t rc_fast_users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE);
    const int32_t xtal_users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_XTAL_MODE);
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    TEST_ASSERT_EQUAL_INT32(rc_fast_users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    TEST_ASSERT_EQUAL_INT32(xtal_users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_XTAL_MODE));

    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_XTAL_CLK);
    TEST_ASSERT_EQUAL_INT32(rc_fast_users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    TEST_ASSERT_EQUAL_INT32(xtal_users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_XTAL_MODE));

    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_0));
    TEST_ASSERT_EQUAL_INT32(rc_fast_users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    TEST_ASSERT_EQUAL_INT32(xtal_users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_XTAL_MODE));
}
#endif

TEST_CASE("ledc keeps the clock on in light sleep for each channel that uses it", "[ledc]")
{
    const int32_t users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE);
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    config_low_speed_timer(LEDC_TIMER_1, LEDC_USE_RC_FAST_CLK);
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    // The clock is already kept on when the second channel starts to use it
    config_keep_alive_channel(LEDC_CHANNEL_1, GPIO_NUM_4, LEDC_TIMER_0);

    TEST_ESP_OK(ledc_bind_channel_timer(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, LEDC_TIMER_1));
    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_1));
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_0));
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
}

TEST_CASE("ledc counts a channel that is configured twice once", "[ledc]")
{
    const int32_t users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE);
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    config_low_speed_timer(LEDC_TIMER_1, LEDC_USE_RC_FAST_CLK);
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    // No channel uses timer 0 after this
    TEST_ESP_OK(ledc_bind_channel_timer(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, LEDC_TIMER_1));
    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_1));
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
}

#if SOC_CLK_TREE_SUPPORTED
#if SOC_LEDC_SUPPORT_APB_CLOCK
#define TEST_CLK_OFF_IN_SLEEP LEDC_USE_APB_CLK
#else
#define TEST_CLK_OFF_IN_SLEEP LEDC_USE_PLL_DIV_CLK
#endif

TEST_CASE("ledc keeps the clock on in light sleep after the timer used a clock that cannot stay on", "[ledc]")
{
    const int32_t users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE);
    // The channel starts on a clock that cannot stay on
    config_low_speed_timer(LEDC_TIMER_0, TEST_CLK_OFF_IN_SLEEP);
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    // The timer changes to such a clock and back
    config_low_speed_timer(LEDC_TIMER_0, TEST_CLK_OFF_IN_SLEEP);
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_0));
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
}
#endif // SOC_CLK_TREE_SUPPORTED

TEST_CASE("ledc releases the clock in light sleep when its last keep-alive channel leaves", "[ledc]")
{
    const int32_t users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE);
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    config_keep_alive_channel(LEDC_CHANNEL_1, GPIO_NUM_4, LEDC_TIMER_0);

    // Deconfigure one channel, and change the sleep mode of the other
    ledc_channel_config_t ledc_ch_config = initialize_channel_config();
    ledc_ch_config.speed_mode = LEDC_LOW_SPEED_MODE;
    ledc_ch_config.deconfigure = true;
    TEST_ESP_OK(ledc_channel_config(&ledc_ch_config));
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    ledc_ch_config.deconfigure = false;
    ledc_ch_config.channel = LEDC_CHANNEL_1;
    ledc_ch_config.gpio_num = GPIO_NUM_4;
    ledc_ch_config.sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD;
    TEST_ESP_OK(ledc_channel_config(&ledc_ch_config));
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    // Both channels can keep the clock on again
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    config_keep_alive_channel(LEDC_CHANNEL_1, GPIO_NUM_4, LEDC_TIMER_0);

    // Timer 1 is not configured
    TEST_ESP_OK(ledc_bind_channel_timer(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, LEDC_TIMER_1));
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
    TEST_ESP_OK(ledc_bind_channel_timer(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, LEDC_TIMER_1));
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
}

TEST_CASE("ledc keeps the clock on in light sleep for a timer that is configured again", "[ledc]")
{
    const int32_t users = get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE);
    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    TEST_ESP_OK(delete_low_speed_timer(LEDC_TIMER_0));
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, delete_low_speed_timer(LEDC_TIMER_0));

    // The timer is not configured when the channel starts to use it
    config_keep_alive_channel(LEDC_CHANNEL_0, PULSE_IO, LEDC_TIMER_0);
    TEST_ASSERT_EQUAL_INT32(users, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));

    config_low_speed_timer(LEDC_TIMER_0, LEDC_USE_RC_FAST_CLK);
    TEST_ASSERT_EQUAL_INT32(users + 1, get_clk_sleep_users(ESP_SLEEP_DIG_USE_RC_FAST_MODE));
}
