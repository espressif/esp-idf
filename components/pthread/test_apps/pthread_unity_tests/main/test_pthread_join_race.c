/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if !CONFIG_FREERTOS_UNICORE && SOC_GPTIMER_SUPPORTED

#include <pthread.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_pthread.h"
#include "esp_rom_sys.h"

#include "unity.h"

#define JOIN_RACE_ITERATIONS    1000
#define LOAD_ISR_PERIOD_US      30
#define LOAD_ISR_BUSY_US        10

typedef struct {
    TaskHandle_t test_task;
    gptimer_handle_t timer;
    esp_err_t err;
} isr_load_ctx_t;

static IRAM_ATTR bool isr_load_cb(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_ctx)
{
    esp_rom_delay_us(LOAD_ISR_BUSY_US);
    return false;
}

static esp_err_t isr_load_start(isr_load_ctx_t *ctx)
{
    const gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
    };
    const gptimer_event_callbacks_t cbs = {
        .on_alarm = isr_load_cb,
    };
    const gptimer_alarm_config_t alarm_config = {
        .alarm_count = LOAD_ISR_PERIOD_US,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    esp_err_t err = gptimer_new_timer(&timer_config, &ctx->timer);
    if (err == ESP_OK) {
        err = gptimer_register_event_callbacks(ctx->timer, &cbs, NULL);
    }
    if (err == ESP_OK) {
        err = gptimer_set_alarm_action(ctx->timer, &alarm_config);
    }
    if (err == ESP_OK) {
        err = gptimer_enable(ctx->timer);
    }
    if (err == ESP_OK) {
        err = gptimer_start(ctx->timer);
    }
    return err;
}

static void isr_load_stop(isr_load_ctx_t *ctx)
{
    gptimer_stop(ctx->timer);
    gptimer_disable(ctx->timer);
    gptimer_del_timer(ctx->timer);
}

/* The GPTimer interrupt is allocated on the core that registers it, so run the setup and teardown
 * on the core where the joined threads are pinned. */
static void isr_load_task(void *arg)
{
    isr_load_ctx_t *ctx = (isr_load_ctx_t *)arg;

    ctx->err = isr_load_start(ctx);
    xTaskNotifyGive(ctx->test_task);
    if (ctx->err == ESP_OK) {
        // Wait for the end of the test
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        isr_load_stop(ctx);
        xTaskNotifyGive(ctx->test_task);
    }
    vTaskDelete(NULL);
}

static void *return_immediately(void *arg)
{
    return arg;
}

/* Regression test: the joiner used to be able to delete the joined task while it was still running
 * on the other core, before its own vTaskSuspend(NULL) in pthread_exit(). The task was then moved
 * back from the termination list to the suspended list and never freed. An interrupt load on the
 * child's core widens that window. */
TEST_CASE("pthread join does not leak the task of a thread exiting on the other core", "[pthread]")
{
    const int other_core = !xPortGetCoreID();
    isr_load_ctx_t ctx = {
        .test_task = xTaskGetCurrentTaskHandle(),
    };

    // Let the idle tasks free the tasks deleted by previous tests
    vTaskDelay(10);
    const UBaseType_t task_count = uxTaskGetNumberOfTasks();

    TaskHandle_t load_task = NULL;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(isr_load_task, "isr_load", 4096, &ctx,
                                                      uxTaskPriorityGet(NULL), &load_task, other_core));
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_OK, ctx.err);

    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.pin_to_core = other_core;
    TEST_ASSERT_EQUAL(ESP_OK, esp_pthread_set_cfg(&cfg));

    int res = 0;
    for (int i = 0; i < JOIN_RACE_ITERATIONS && res == 0; i++) {
        pthread_t thread;
        void *result = NULL;
        res = pthread_create(&thread, NULL, return_immediately, &ctx);
        if (res == 0) {
            res = pthread_join(thread, &result);
        }
        if (res == 0 && result != &ctx) {
            res = -1;
        }
    }

    // Stop the interrupt load and restore the default pthread config before checking the results
    xTaskNotifyGive(load_task);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    cfg = esp_pthread_get_default_config();
    TEST_ASSERT_EQUAL(ESP_OK, esp_pthread_set_cfg(&cfg));
    TEST_ASSERT_EQUAL_INT(0, res);

    vTaskDelay(10);
    TEST_ASSERT_EQUAL(task_count, uxTaskGetNumberOfTasks());
}

#endif // !CONFIG_FREERTOS_UNICORE && SOC_GPTIMER_SUPPORTED
