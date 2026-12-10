/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "sdkconfig.h"
#include <assert.h>
#include <inttypes.h>
#include "unity.h"
#include "soc/soc_caps.h"
#include "esp_system.h"
#include "esp_private/system_internal.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_PM_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE && SOC_LIGHT_SLEEP_SUPPORTED
#include "esp_pm.h"
#include "esp_timer.h"
#endif
#include "esp_attr.h"
#include "esp_sleep.h"
#include "esp_rom_sys.h"
#include "soc/rtc.h"
#include "hal/wdt_hal.h"
#if CONFIG_IDF_TARGET_ARCH_RISCV
#include "riscv/rv_utils.h"
#endif
#if SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
#include "hal/cache_ll.h"
#endif

#define RTC_BSS_ATTR __attribute__((section(".rtc.bss")))

#define CHECK_VALUE 0x89abcdef

#if (CONFIG_SOC_RTC_FAST_MEM_SUPPORTED || CONFIG_SOC_RTC_SLOW_MEM_SUPPORTED) && !CONFIG_IDF_TARGET_ESP32P4
#define CHECK_RTC_MEM 1
#endif //CONFIG_SOC_RTC_FAST_MEM_SUPPORTED || CONFIG_SOC_RTC_SLOW_MEM_SUPPORTED

#if CONFIG_IDF_TARGET_ESP32P4
#define INT_WDT_HW_ESP_RST  ESP_RST_WDT // On P4 there is only one reset reason for MWDT0/1
#else
#define INT_WDT_HW_ESP_RST  ESP_RST_INT_WDT
#endif // CONFIG_IDF_TARGET_ESP32P4

/* This test needs special test runners: rev1 silicon, and SPI flash with
 * fast start-up time. Otherwise reset reason will be RTCWDT_RESET.
 */
TEST_CASE("reset reason ESP_RST_POWERON", "[reset][ignore]")
{
    TEST_ASSERT_EQUAL(ESP_RST_POWERON, esp_reset_reason());
}

static __NOINIT_ATTR uint32_t s_noinit_val;

#if CHECK_RTC_MEM
static RTC_NOINIT_ATTR uint32_t s_rtc_noinit_val;
static RTC_DATA_ATTR uint32_t s_rtc_data_val;
static RTC_BSS_ATTR uint32_t s_rtc_bss_val;
/* There is no practical difference between placing something into RTC_DATA and
 * RTC_RODATA. This only checks a usage pattern where the variable has a non-zero
 * initializer (should be initialized by the bootloader).
 */
static RTC_RODATA_ATTR uint32_t s_rtc_rodata_val = CHECK_VALUE;
static RTC_FAST_ATTR uint32_t s_rtc_force_fast_val;
static RTC_SLOW_ATTR uint32_t s_rtc_force_slow_val;
#endif //CHECK_RTC_MEM

static void setup_values(void)
{
    s_noinit_val = CHECK_VALUE;
#if CHECK_RTC_MEM
    s_rtc_noinit_val = CHECK_VALUE;
    s_rtc_data_val = CHECK_VALUE;
    s_rtc_bss_val = CHECK_VALUE;
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(CHECK_VALUE, s_rtc_rodata_val,
                                    "s_rtc_rodata_val should already be set up");
    s_rtc_force_fast_val = CHECK_VALUE;
    s_rtc_force_slow_val = CHECK_VALUE;
#endif //CHECK_RTC_MEM

#if SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
    /* If internal data is behind a cache it might not be written to the physical memory when we crash
       force a full writeback here to ensure this */
    cache_ll_writeback_all(CACHE_LL_LEVEL_INT_MEM, CACHE_TYPE_DATA, CACHE_LL_ID_ALL);
#endif
}

#if SOC_DEEP_SLEEP_SUPPORTED
static void do_deep_sleep(void)
{
    setup_values();
    esp_sleep_enable_timer_wakeup(10000);
    esp_deep_sleep_start();
}

static void check_reset_reason_deep_sleep(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_DEEPSLEEP, esp_reset_reason());

#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_data_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_bss_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_rodata_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_force_fast_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_force_slow_val);
#endif //CHECK_RTC_MEM

}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_DEEPSLEEP", "[reset_reason]",
                          do_deep_sleep,
                          check_reset_reason_deep_sleep);

#endif // SOC_DEEP_SLEEP_SUPPORTED

static void do_exception(void)
{
    setup_values();
#ifdef __XTENSA__
    asm("ill");     // should be an invalid operation on xtensa targets
#elif __riscv
    asm("unimp");   // should be an invalid operation on RISC-V targets
#endif
}

static void do_abort(void)
{
    setup_values();
    abort();
}

static void check_reset_reason_panic(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_PANIC, esp_reset_reason());

    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_noinit_val);
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_data_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_bss_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_rodata_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_fast_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_slow_val);
#endif //CHECK_RTC_MEM
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_PANIC after exception", "[reset_reason]",
                          do_exception,
                          check_reset_reason_panic);

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_PANIC after abort", "[reset_reason]",
                          do_abort,
                          check_reset_reason_panic);

#ifndef NDEBUG
static void do_assert(void)
{
    setup_values();
    assert(0);
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_PANIC after assert", "[reset_reason]",
                          do_assert,
                          check_reset_reason_panic);
#endif // NDEBUG

static void do_restart(void)
{
    setup_values();
    esp_restart();
}

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
static void do_restart_from_app_cpu(void)
{
    setup_values();
    xTaskCreatePinnedToCore((TaskFunction_t) &do_restart, "restart", 2048, NULL, 5, NULL, 1);
    vTaskDelay(2);
}
#endif

static void check_reset_reason_sw(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_SW, esp_reset_reason());

    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_noinit_val);
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_data_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_bss_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_rodata_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_fast_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_slow_val);
#endif //CHECK_RTC_MEM
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after restart", "[reset_reason]",
                          do_restart,
                          check_reset_reason_sw);

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after restart from APP CPU", "[reset_reason]",
                          do_restart_from_app_cpu,
                          check_reset_reason_sw);
#endif

/* esp_restart_noos() is called directly by the panic handler, sleep retention failures and the
 * USB CDC console, i.e. without esp_restart()'s shutdown handlers or ESP_RST_SW hint.
 */
static void do_restart_noos(void)
{
    setup_values();
    TEST_ASSERT_EQUAL(ESP_RST_UNKNOWN, esp_reset_reason_get_hint());
    esp_restart_noos();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after esp_restart_noos", "[reset_reason]",
                          do_restart_noos,
                          check_reset_reason_sw);

static void do_restart_noos_in_critical_section(void)
{
    static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
    setup_values();
    portENTER_CRITICAL(&s_lock);
    esp_restart_noos();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after esp_restart_noos in critical section", "[reset_reason]",
                          do_restart_noos_in_critical_section,
                          check_reset_reason_sw);

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
static void restart_noos_task(void *arg)
{
    esp_restart_noos();
}

static void do_restart_noos_from_app_cpu(void)
{
    setup_values();
    xTaskCreatePinnedToCore(restart_noos_task, "restart_noos", 2048, NULL, 5, NULL, 1);
    while (1) {
        vTaskDelay(1);
    }
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after esp_restart_noos from APP CPU", "[reset_reason]",
                          do_restart_noos_from_app_cpu,
                          check_reset_reason_sw);
#endif

static void do_int_wdt(void)
{
    setup_values();
#if CONFIG_FREERTOS_SMP
    BaseType_t prev_level = portDISABLE_INTERRUPTS();
#else
    BaseType_t prev_level = portSET_INTERRUPT_MASK_FROM_ISR();
#endif
    (void) prev_level;
    while (1);
}

static void do_int_wdt_hw(void)
{
    setup_values();
#if CONFIG_IDF_TARGET_ARCH_RISCV
    rv_utils_intr_global_disable();
#else
    XTOS_SET_INTLEVEL(XCHAL_NMILEVEL);
#endif
    while (1) { }
}

static void check_reset_reason_int_wdt_sw(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_INT_WDT, esp_reset_reason());
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
#endif //CHECK_RTC_MEM
}

static void check_reset_reason_int_wdt_hw(void)
{
    TEST_ASSERT_EQUAL(INT_WDT_HW_ESP_RST, esp_reset_reason());
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
#endif //CHECK_RTC_MEM
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_INT_WDT after interrupt watchdog (panic)",
                          "[reset_reason]",
                          do_int_wdt,
                          check_reset_reason_int_wdt_sw);

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_INT_WDT after interrupt watchdog (hw)",
                          "[reset_reason]",
                          do_int_wdt_hw,
                          check_reset_reason_int_wdt_hw);

#if CONFIG_ESP_INT_WDT_CHECK_CPU1
static void int_wdt_task(void *arg)
{
    do_int_wdt();
}

static void do_int_wdt_app_cpu(void)
{
    xTaskCreatePinnedToCore(int_wdt_task, "int_wdt", 2048, NULL, 5, NULL, 1);
    while (1) {
        vTaskDelay(1);
    }
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_INT_WDT after interrupt watchdog on APP CPU (panic)",
                          "[reset_reason]",
                          do_int_wdt_app_cpu,
                          check_reset_reason_int_wdt_sw);
#endif // CONFIG_ESP_INT_WDT_CHECK_CPU1

#if CONFIG_ESP_TASK_WDT_EN
static void do_task_wdt(void)
{
    setup_values();
    esp_task_wdt_config_t twdt_config = {
        .timeout_ms = 1000,
        .idle_core_mask = (1 << 0), // Watch core 0 idle
        .trigger_panic = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, esp_task_wdt_init(&twdt_config));
    while (1);
}

static void check_reset_reason_task_wdt(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_TASK_WDT, esp_reset_reason());

    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_noinit_val);
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_data_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_bss_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_rodata_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_fast_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_slow_val);
#endif //CHECK_RTC_MEM
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_TASK_WDT after task watchdog",
                          "[reset_reason]",
                          do_task_wdt,
                          check_reset_reason_task_wdt);

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
static void busy_loop_task(void *arg)
{
    while (1) {
    }
}

static void do_task_wdt_app_cpu(void)
{
    setup_values();
    esp_task_wdt_config_t twdt_config = {
        .timeout_ms = 1000,
        .idle_core_mask = (1 << 1), // Watch core 1 idle
        .trigger_panic = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, esp_task_wdt_init(&twdt_config));
    // Starve the APP CPU idle task
    xTaskCreatePinnedToCore(busy_loop_task, "busy_loop", 2048, NULL, 1, NULL, 1);
    while (1) {
        vTaskDelay(1);
    }
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_TASK_WDT after task watchdog on APP CPU",
                          "[reset_reason]",
                          do_task_wdt_app_cpu,
                          check_reset_reason_task_wdt);
#endif // CONFIG_FREERTOS_NUMBER_OF_CORES > 1
#endif // CONFIG_ESP_TASK_WDT_EN

static void do_rtc_wdt(void)
{
    setup_values();
    // Enable RTC watchdog for 0.1 second
    wdt_hal_context_t rtc_wdt_ctx;
    wdt_hal_init(&rtc_wdt_ctx, WDT_RWDT, 0, false);
    uint32_t stage_timeout_ticks = rtc_clk_slow_freq_get_hz() / 10;
    wdt_hal_write_protect_disable(&rtc_wdt_ctx);
    wdt_hal_config_stage(&rtc_wdt_ctx, WDT_STAGE0, stage_timeout_ticks, WDT_STAGE_ACTION_RESET_SYSTEM);
    wdt_hal_set_flashboot_en(&rtc_wdt_ctx, true);
    wdt_hal_write_protect_enable(&rtc_wdt_ctx);
    while (1);
}

static void check_reset_reason_any_wdt(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_WDT, esp_reset_reason());
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
#endif //CHECK_RTC_MEM
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_WDT after RTC watchdog",
                          "[reset_reason]",
                          do_rtc_wdt,
                          check_reset_reason_any_wdt);

#if CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS > 0
static void hang_in_shutdown_handler(void)
{
    while (1) {
    }
}

static void do_shutdown_handler_hang(void)
{
    setup_values();
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(hang_in_shutdown_handler));
    esp_restart();
}

/* Same check as the RTC watchdog case: a blocked shutdown handler must come
 * back as a watchdog reset, not a software reset or a hang. */
TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_WDT after hung shutdown handler",
                          "[reset_reason]",
                          do_shutdown_handler_hang,
                          check_reset_reason_any_wdt);

#if CHECK_RTC_MEM
/* Bit n is set only after handler n has finished its delay. */
static RTC_NOINIT_ATTR uint32_t s_shutdown_handlers_done;
#endif

/* arm_shutdown_handler_wdt() computes ticks from nominal rtc_clk_slow_freq_get_hz(),
 * while the default internal RC_SLOW oscillator can deviate by up to +-30% across
 * chips and temperature (putting the actual WDT timeout in ~0.77x..1.43x of
 * CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS).
 *
 * Use 6 handlers of 30% timeout each:
 * - Each handler (30%) is well below the shortest possible WDT timeout (~77%),
 *   so no single handler can trigger the WDT on its own.
 * - The first two handlers (60%) always finish before the shortest possible WDT
 *   timeout (~77%), proving multiple handlers run before the reset.
 * - All 6 handlers together (180%) always exceed the longest possible WDT
 *   timeout (~143%), guaranteeing an ESP_RST_WDT before the last handler finishes.
 */
#define SHUTDOWN_CUMULATIVE_HANDLER_COUNT 6

static void shutdown_handler_slice(unsigned index)
{
    esp_rom_delay_us((CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS * 3 / 10) * 1000);
#if CHECK_RTC_MEM
    s_shutdown_handlers_done |= 1u << index;
#else
    (void)index;
#endif
}

static void shutdown_handler_0(void)
{
    shutdown_handler_slice(0);
}

static void shutdown_handler_1(void)
{
    shutdown_handler_slice(1);
}

static void shutdown_handler_2(void)
{
    shutdown_handler_slice(2);
}

static void shutdown_handler_3(void)
{
    shutdown_handler_slice(3);
}

static void shutdown_handler_4(void)
{
    shutdown_handler_slice(4);
}

static void shutdown_handler_5(void)
{
    shutdown_handler_slice(5);
}

static void do_shutdown_handlers_cumulative(void)
{
#if CHECK_RTC_MEM
    s_shutdown_handlers_done = 0;
#endif
    setup_values();
    /* Collectively, the shutdown handlers take 180% of the nominal timeout, so
     * the RTC watchdog resets the chip after the first two handlers complete and
     * before the final handler finishes. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(shutdown_handler_0));
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(shutdown_handler_1));
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(shutdown_handler_2));
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(shutdown_handler_3));
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(shutdown_handler_4));
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(shutdown_handler_5));
    /* Does not return. The RTC watchdog resets the chip before the last handler finishes. */
    esp_restart();
}

static void check_shutdown_handlers_cumulative(void)
{
    TEST_ASSERT_EQUAL_MESSAGE(ESP_RST_WDT, esp_reset_reason(),
                              "RTC watchdog did not reset the chip before all shutdown handlers finished");
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
    /* The first two handlers (60% of nominal timeout) must finish before the WDT fires. */
    TEST_ASSERT_BITS_MESSAGE(0x3, 0x3, s_shutdown_handlers_done,
                             "RTC watchdog reset the chip too early; the first two handlers did not finish");
    /* The last handler (180% cumulative) must not finish. */
    TEST_ASSERT_BITS_MESSAGE(1u << (SHUTDOWN_CUMULATIVE_HANDLER_COUNT - 1), 0, s_shutdown_handlers_done,
                             "last handler finished; RTC watchdog missed the timeout");
#endif
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_WDT after shutdown handlers exceed timeout together",
                          "[reset_reason]",
                          do_shutdown_handlers_cumulative,
                          check_shutdown_handlers_cumulative);

/* The scheduler is still running here. This wait returns only if some task
 * notifies this one, but no task does. */
static void wait_for_notification(void)
{
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

static void do_shutdown_handler_notify_wait(void)
{
    setup_values();
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(wait_for_notification));
    esp_restart();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_WDT after shutdown handler waits for notification",
                          "[reset_reason]",
                          do_shutdown_handler_notify_wait,
                          check_reset_reason_any_wdt);

#if CONFIG_PM_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE && SOC_LIGHT_SLEEP_SUPPORTED
/* Wall time waited inside the handler. Must survive the software reset. */
#if CHECK_RTC_MEM
static RTC_NOINIT_ATTR uint32_t s_light_sleep_wait_ms;
#endif
static int64_t s_light_sleep_wait_start_us;

/* Becomes runnable only while the shutdown handler is blocked. Notifies after
 * the shutdown timeout has passed in wall time. */
static void notify_after_shutdown_timeout(void *arg)
{
    TaskHandle_t restart_task = (TaskHandle_t)arg;
    vTaskDelay(pdMS_TO_TICKS(CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS + 1500));
    xTaskNotifyGive(restart_task);
    vTaskDelete(NULL);
}

/* Blocks so the idle task can enter automatic light sleep. Light sleep pauses
 * the RTC watchdog armed for this handler, so this wait can outlast the
 * timeout and still return. */
static void wait_through_auto_light_sleep(void)
{
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#if CHECK_RTC_MEM
    int64_t elapsed_ms = (esp_timer_get_time() - s_light_sleep_wait_start_us) / 1000;
    s_light_sleep_wait_ms = (elapsed_ms > 0) ? (uint32_t)elapsed_ms : 0;
#endif
}

static void do_shutdown_handler_auto_light_sleep(void)
{
    esp_pm_config_t pm_config = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = CONFIG_XTAL_FREQ,
        .light_sleep_enable = true,
    };
    setup_values();
#if CHECK_RTC_MEM
    s_light_sleep_wait_ms = 0;
#endif
    TEST_ASSERT_EQUAL(ESP_OK, esp_pm_configure(&pm_config));
    s_light_sleep_wait_start_us = esp_timer_get_time();
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(notify_after_shutdown_timeout, "late_notify", 2048,
                                          xTaskGetCurrentTaskHandle(), 1, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, esp_register_shutdown_handler(wait_through_auto_light_sleep));
    esp_restart();
}

static void check_shutdown_handler_auto_light_sleep(void)
{
    check_reset_reason_sw();
#if CHECK_RTC_MEM
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32_MESSAGE(
        CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS, s_light_sleep_wait_ms,
        "handler returned before the shutdown timeout; light sleep did not cover the wait");
#endif
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after shutdown handler waits in automatic light sleep",
                          "[reset_reason]",
                          do_shutdown_handler_auto_light_sleep,
                          check_shutdown_handler_auto_light_sleep);
#endif // CONFIG_PM_ENABLE && CONFIG_FREERTOS_USE_TICKLESS_IDLE && SOC_LIGHT_SLEEP_SUPPORTED
#endif // CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS

static void do_brownout(void)
{
    setup_values();
    printf("Manual test: lower the supply voltage to cause brownout\n");
    vTaskSuspend(NULL);
}

static void check_reset_reason_brownout(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_BROWNOUT, esp_reset_reason());

    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_noinit_val);
#if CHECK_RTC_MEM
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_noinit_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_data_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_bss_val);
    TEST_ASSERT_EQUAL_HEX32(CHECK_VALUE, s_rtc_rodata_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_fast_val);
    TEST_ASSERT_EQUAL_HEX32(0, s_rtc_force_slow_val);
#endif //CHECK_RTC_MEM
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_BROWNOUT after brownout event",
                          "[reset_reason][ignore]",
                          do_brownout,
                          check_reset_reason_brownout);

static void do_restart_noos_with_panic_hint(void)
{
    setup_values();
    esp_reset_reason_set_hint(ESP_RST_PANIC);
    esp_restart_noos();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_PANIC after esp_restart_noos with panic hint", "[reset_reason]",
                          do_restart_noos_with_panic_hint,
                          check_reset_reason_panic);

static void do_restart_noos_with_brownout_hint(void)
{
    setup_values();
    esp_reset_reason_set_hint(ESP_RST_BROWNOUT);
    esp_restart_noos();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_BROWNOUT after esp_restart_noos with brownout hint", "[reset_reason]",
                          do_restart_noos_with_brownout_hint,
                          check_reset_reason_brownout);

static void do_restart_noos_with_int_wdt_hint(void)
{
    setup_values();
    esp_reset_reason_set_hint(ESP_RST_INT_WDT);
    esp_restart_noos();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_INT_WDT after esp_restart_noos with int wdt hint", "[reset_reason]",
                          do_restart_noos_with_int_wdt_hint,
                          check_reset_reason_int_wdt_sw);

#if CONFIG_ESP_TASK_WDT_EN
static void do_restart_noos_with_task_wdt_hint(void)
{
    setup_values();
    esp_reset_reason_set_hint(ESP_RST_TASK_WDT);
    esp_restart_noos();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_TASK_WDT after esp_restart_noos with task wdt hint", "[reset_reason]",
                          do_restart_noos_with_task_wdt_hint,
                          check_reset_reason_task_wdt);
#endif // CONFIG_ESP_TASK_WDT_EN

/* Only the hints which can lead to a software reset are honored, any other one must be ignored */
static void do_restart_noos_with_deep_sleep_hint(void)
{
    setup_values();
    esp_reset_reason_set_hint(ESP_RST_DEEPSLEEP);
    esp_restart_noos();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after esp_restart_noos with deep sleep hint", "[reset_reason]",
                          do_restart_noos_with_deep_sleep_hint,
                          check_reset_reason_sw);

#if CONFIG_IDF_TARGET_ESP32
/* esp_restart_noos_dig() is used by the ESP32 panic handler after a cache error */
static void do_restart_noos_dig(void)
{
    setup_values();
    esp_restart_noos_dig();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after esp_restart_noos_dig", "[reset_reason]",
                          do_restart_noos_dig,
                          check_reset_reason_sw);

static void do_restart_noos_dig_with_panic_hint(void)
{
    setup_values();
    esp_reset_reason_set_hint(ESP_RST_PANIC);
    esp_restart_noos_dig();
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_PANIC after esp_restart_noos_dig with panic hint", "[reset_reason]",
                          do_restart_noos_dig_with_panic_hint,
                          check_reset_reason_panic);
#endif // CONFIG_IDF_TARGET_ESP32

#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
#if (defined(CONFIG_IDF_TARGET_ARCH_XTENSA) && !defined(CONFIG_FREERTOS_UNICORE)) || defined(CONFIG_IDF_TARGET_ARCH_RISCV)
#include "esp_memory_utils.h"
#include "freertos/task.h"
#if CONFIG_IDF_TARGET_ARCH_XTENSA
#include "xt_instr_macros.h"
#include "xtensa/config/xt_specreg.h"
#endif

/* IDF's xTaskCreateStatic[PinnedToCore]() takes the stack size in BYTES
 * (not in words like upstream FreeRTOS). */
static int size_stack = 1024 * 4;
static StackType_t *start_addr_stack;

static void func_do_exception(void)
{
    *((volatile int *) 0x01) = 0;
}

#if CONFIG_IDF_TARGET_ARCH_XTENSA
/* On Xtensa (windowed ABI), recursing forces the register window to wrap,
 * which triggers overflow/underflow exceptions that spill/fill registers
 * to/from the (SPIRAM-backed) task stack. This makes sure SP is genuinely
 * pointing into SPIRAM and that spilled frames live there too when func()
 * is finally called from deep inside the recursion. */
static int fibonacci(int n, void *func(void))
{
    int tmp1 = n, tmp2 = n;
    uint32_t base, start;
    RSR(XT_REG_WINDOWBASE, base);
    RSR(XT_REG_WINDOWSTART, start);
    printf("WINDOWBASE = %-2"PRIi32"   WINDOWSTART = 0x%"PRIx32"\n", base, start);
    if (n <= 1) {
        StackType_t *last_addr_stack = esp_cpu_get_sp();
        StackType_t *used_stack = (StackType_t *)(start_addr_stack - last_addr_stack);
        printf("addr_stack = %p, used[%p]/all[0x%x] space in stack\n", last_addr_stack, used_stack, size_stack);
        func();
        return n;
    }
    int fib = fibonacci(n - 1, func) + fibonacci(n - 2, func);
    printf("fib = %d\n", (tmp1 - tmp2) + fib);
    return fib;
}
#endif // CONFIG_IDF_TARGET_ARCH_XTENSA

static void test_task(void *func)
{
    start_addr_stack = esp_cpu_get_sp();
    if (esp_ptr_external_ram(start_addr_stack)) {
        printf("restart_task: uses external stack, addr_stack = %p\n", start_addr_stack);
    } else {
        printf("restart_task: uses internal stack, addr_stack = %p\n", start_addr_stack);
    }
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    fibonacci(35, func);
#else
    /* RISC-V has no register windows, so no need to recurse. Just invoke
     * the test function directly from this task (whose stack is in SPIRAM). */
    ((void (*)(void))func)();
#endif
}

static void test1_finish(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_SW, esp_reset_reason());
    printf("test - OK\n");
}

static void test2_finish(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_PANIC, esp_reset_reason());
    printf("test - OK\n");
}

#if CONFIG_IDF_TARGET_ARCH_XTENSA
#ifndef CONFIG_FREERTOS_UNICORE
#define CREATE_TEST_TASK(stack, buf, entry) \
    xTaskCreateStaticPinnedToCore(test_task, "test_task", size_stack, (entry), 5, (stack), (buf), 1)
#endif // !CONFIG_FREERTOS_UNICORE
#else // RISCV
#define CREATE_TEST_TASK(stack, buf, entry) \
    xTaskCreateStatic(test_task, "test_task", size_stack, (entry), 5, (stack), (buf))
#endif

#if defined(CREATE_TEST_TASK)

static void init_restart_task(void)
{
    StackType_t *stack_for_task = (StackType_t *) heap_caps_calloc(1, size_stack, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(stack_for_task);
    printf("init_task: current addr_stack = %p, stack_for_task = %p\n", esp_cpu_get_sp(), stack_for_task);
    static StaticTask_t task_buf;
    CREATE_TEST_TASK(stack_for_task, &task_buf, esp_restart);
    while (1) { }
}

static void init_task_do_exception(void)
{
    StackType_t *stack_for_task = (StackType_t *) heap_caps_calloc(1, size_stack, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(stack_for_task);
    printf("init_task: current addr_stack = %p, stack_for_task = %p\n", esp_cpu_get_sp(), stack_for_task);
    static StaticTask_t task_buf;
    CREATE_TEST_TASK(stack_for_task, &task_buf, func_do_exception);
    while (1) { }
}

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_SW after restart in a task with spiram stack", "[spiram_stack]",
                          init_restart_task,
                          test1_finish);

TEST_CASE_MULTIPLE_STAGES("reset reason ESP_RST_PANIC after an exception in a task with spiram stack", "[spiram_stack]",
                          init_task_do_exception,
                          test2_finish);

#endif // CREATE_TEST_TASK
#endif // (XTENSA && !UNICORE) || RISCV
#endif // CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM

/* Not tested here: ESP_RST_SDIO */
