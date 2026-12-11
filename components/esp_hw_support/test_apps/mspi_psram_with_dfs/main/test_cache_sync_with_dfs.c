/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "unity.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_private/esp_clk.h"
#include "driver/gptimer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

/*
 * esp_cache_msync() in an ISR during a frequency switch on the other core.
 * Both cores idle at XTAL:
 * - core 1 wakes up (CPU_FREQ_MAX lock 0 -> 1) and switches up across the PSRAM
 *   clock threshold: it stalls core 0 and writes back the whole L1 D-Cache;
 * - core 0 takes an interrupt meanwhile (lock 1 -> 2, no wait) and its ISR
 *   invalidates an RX buffer.
 * The cache sync registers are shared. If the stall lands between core 0 setting
 * ADDR/SIZE and triggering, core 0 invalidates the whole L1 D-Cache, core 1 loses
 * unwritten data and hangs in esp_ipc_isr_release_other_cpu().
 */
#if CONFIG_SPIRAM && SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE

#define MHZ                 1000000
#define TEST_DURATION_MS    3000
#define RX_ISR_PERIOD_US    50
#define WAKE_ISR_PERIOD_US  97
#define RX_BUF_SIZE         960

static uint8_t *s_rx_buf;
static volatile uint32_t s_rx_isr_count;
static volatile uint32_t s_rx_isr_overlap_count;
static volatile uint32_t s_wake_isr_count;

static bool IRAM_ATTR rx_isr(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *arg)
{
    /* Below max: core 1 is still switching up */
    if (esp_clk_cpu_freq() < CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * MHZ) {
        s_rx_isr_overlap_count++;
    }
    esp_cache_msync(s_rx_buf, RX_BUF_SIZE, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    s_rx_isr_count++;
    return false;
}

static bool IRAM_ATTR wake_isr(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *arg)
{
    s_wake_isr_count++;
    return false;
}

typedef struct {
    uint32_t period_us;
    gptimer_alarm_cb_t cb;
    SemaphoreHandle_t done;
} isr_source_t;

/* GPTimer interrupt goes to the core that registers the callback */
static void isr_source_task(void *arg)
{
    isr_source_t *src = arg;
    gptimer_handle_t timer = NULL;
    gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1 * MHZ,
    };
    TEST_ESP_OK(gptimer_new_timer(&timer_config, &timer));
    gptimer_alarm_config_t alarm_config = {
        .alarm_count = src->period_us,
        .flags.auto_reload_on_alarm = true,
    };
    TEST_ESP_OK(gptimer_set_alarm_action(timer, &alarm_config));
    gptimer_event_callbacks_t cbs = {
        .on_alarm = src->cb,
    };
    TEST_ESP_OK(gptimer_register_event_callbacks(timer, &cbs, NULL));
    TEST_ESP_OK(gptimer_enable(timer));
    TEST_ESP_OK(gptimer_start(timer));

    /* Keep the core idle between the interrupts */
    vTaskDelay(pdMS_TO_TICKS(TEST_DURATION_MS));

    TEST_ESP_OK(gptimer_stop(timer));
    TEST_ESP_OK(gptimer_disable(timer));
    TEST_ESP_OK(gptimer_del_timer(timer));
    xSemaphoreGive(src->done);
    vTaskDelete(NULL);
}

TEST_CASE("MSPI: cache sync during CPU frequency switch", "[mspi][cache_sync_freq_switch]")
{
    /* Idle at XTAL, so every wakeup crosses the PSRAM clock threshold */
    esp_pm_config_t pm_config = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = esp_clk_xtal_freq() / MHZ,
        .light_sleep_enable = false,
    };
    TEST_ESP_OK(esp_pm_configure(&pm_config));

    s_rx_buf = heap_caps_aligned_calloc(64, 1, RX_BUF_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    TEST_ASSERT_NOT_NULL(s_rx_buf);
    s_rx_isr_count = 0;
    s_rx_isr_overlap_count = 0;
    s_wake_isr_count = 0;

    SemaphoreHandle_t done = xSemaphoreCreateCounting(2, 0);
    TEST_ASSERT_NOT_NULL(done);
    isr_source_t rx = { RX_ISR_PERIOD_US, rx_isr, done };
    isr_source_t wake = { WAKE_ISR_PERIOD_US, wake_isr, done };
    xTaskCreatePinnedToCore(isr_source_task, "rx_isr_src", 4096, &rx, 5, NULL, 0);
    xTaskCreatePinnedToCore(isr_source_task, "wake_isr_src", 4096, &wake, 5, NULL, 1);
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_TRUE(xSemaphoreTake(done, pdMS_TO_TICKS(TEST_DURATION_MS * 2)));
    }
    /* Let the idle tasks free the deleted tasks */
    vTaskDelay(pdMS_TO_TICKS(10));
    vSemaphoreDelete(done);
    free(s_rx_buf);

    printf("rx isr: %" PRIu32 " (during switch: %" PRIu32 "), wake isr: %" PRIu32 "\n",
           s_rx_isr_count, s_rx_isr_overlap_count, s_wake_isr_count);
    /* The race must have been exercised */
    TEST_ASSERT_GREATER_THAN(0, s_rx_isr_overlap_count);
    TEST_ASSERT_GREATER_THAN(0, s_wake_isr_count);

    pm_config.min_freq_mhz = pm_config.max_freq_mhz;
    TEST_ESP_OK(esp_pm_configure(&pm_config));
}

/*
 * Same race through light sleep: core 0 stalls core 1 and writes back the whole
 * L1 D-Cache on the way into sleep (MSPI speed switch, cache suspend), while an
 * ISR on core 1 runs esp_cache_msync().
 */
TEST_CASE("MSPI: cache sync during light sleep", "[mspi][cache_sync_freq_switch]")
{
    s_rx_buf = heap_caps_aligned_calloc(64, 1, RX_BUF_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    TEST_ASSERT_NOT_NULL(s_rx_buf);
    s_rx_isr_count = 0;

    SemaphoreHandle_t done = xSemaphoreCreateCounting(1, 0);
    TEST_ASSERT_NOT_NULL(done);
    isr_source_t rx = { RX_ISR_PERIOD_US, rx_isr, done };
    xTaskCreatePinnedToCore(isr_source_task, "rx_isr_src", 4096, &rx, 5, NULL, 1);
    vTaskDelay(pdMS_TO_TICKS(10));

    TEST_ESP_OK(esp_sleep_enable_timer_wakeup(10000));
    /* About 9 ms each, done before the ISR source stops */
    for (int i = 0; i < 250; i++) {
        TEST_ESP_OK(esp_light_sleep_start());
    }
    TEST_ESP_OK(esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER));
    TEST_ASSERT_TRUE(xSemaphoreTake(done, pdMS_TO_TICKS(TEST_DURATION_MS * 2)));
    vTaskDelay(pdMS_TO_TICKS(10));
    vSemaphoreDelete(done);
    free(s_rx_buf);

    printf("rx isr: %" PRIu32 "\n", s_rx_isr_count);
    TEST_ASSERT_GREATER_THAN(0, s_rx_isr_count);
}

#endif // CONFIG_SPIRAM && SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
