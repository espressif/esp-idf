/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Tests that the application trace lock can be taken and given in an interrupt handler */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"
#include "esp_err.h"
#include "driver/gptimer.h"
#include "esp_app_trace_util.h"

extern void set_leak_threshold(int threshold);

typedef struct {
    esp_apptrace_lock_t apptrace_lock;
    volatile esp_err_t apptrace_ret;
} lock_isr_ctx_t;

static bool lock_isr_cb(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_ctx)
{
    lock_isr_ctx_t *ctx = (lock_isr_ctx_t *)user_ctx;
    esp_apptrace_tmo_t tmo;

    esp_apptrace_tmo_init(&tmo, 1000);
    ctx->apptrace_ret = esp_apptrace_lock_take(&ctx->apptrace_lock, &tmo);
    if (ctx->apptrace_ret == ESP_OK) {
        esp_apptrace_lock_give(&ctx->apptrace_lock);
    }
    return false;
}

TEST_CASE("Application trace lock can be taken and given in an ISR", "[trace_lock]")
{
    lock_isr_ctx_t ctx = { .apptrace_ret = ESP_FAIL };
    gptimer_handle_t timer;

    // The first timer makes a one-time allocation that is not released
    set_leak_threshold(-200);
    esp_apptrace_lock_init(&ctx.apptrace_lock);

    gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
    };
    TEST_ESP_OK(gptimer_new_timer(&timer_config, &timer));
    gptimer_event_callbacks_t cbs = {
        .on_alarm = lock_isr_cb,
    };
    TEST_ESP_OK(gptimer_register_event_callbacks(timer, &cbs, &ctx));
    TEST_ESP_OK(gptimer_enable(timer));
    gptimer_alarm_config_t alarm_config = {
        .alarm_count = 1000,
    };
    TEST_ESP_OK(gptimer_set_alarm_action(timer, &alarm_config));
    TEST_ESP_OK(gptimer_start(timer));

    for (int i = 0; i < 100 && ctx.apptrace_ret == ESP_FAIL; i++) {
        vTaskDelay(1);
    }

    TEST_ESP_OK(gptimer_stop(timer));
    TEST_ESP_OK(gptimer_disable(timer));
    TEST_ESP_OK(gptimer_del_timer(timer));

    TEST_ASSERT_EQUAL(ESP_OK, ctx.apptrace_ret);
}
