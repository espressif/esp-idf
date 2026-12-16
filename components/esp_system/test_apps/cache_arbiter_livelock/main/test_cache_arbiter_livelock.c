/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Dual-core L1 D-cache arbiter livelock stress test (ESP32-P4 / ESP32-S31).
 *
 * Core 1 runs a tight 4-byte-aligned compressed load/branch spin loop (`c.lw; c.bnez`)
 * with interrupts masked below level 4 (leaving the level-4 ASSIST_DEBUG/BUS_MONITOR
 * workaround interrupt enabled).
 * Core 0 walks a 256 KiB buffer larger than L1 D-cache in cache-line strides so cache
 * misses repeatedly contend with Core 1's spin on the same cache bank.
 *
 * Without CONFIG_CACHE_ARBITER_LIVELOCK_FIX, Core 0 can be starved until DBUS timeout
 * fires and panics. With the workaround enabled, the test must complete cleanly with
 * all buffer increments preserved.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "unity.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_private/interrupt_clic.h"

#define REPRO_BYTES             (128 * 1024)
#define REPRO_ROUNDS            10
#define REPRO_STRIDE_WORDS      16
#define FLAG_WORDS              1024
#define INTERNAL_REPRO_PASSES   1024
#define PSRAM_REPRO_PASSES      128

static volatile uint32_t *s_flag_addr;
static volatile uint32_t s_flag_idx;
static volatile bool s_core1_stop;
static volatile bool s_core1_spinning;
static TaskHandle_t s_core1_task;

static void core1_spin_task(void *arg)
{
    (void)arg;

    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_core1_stop) {
            break;
        }

        register volatile uint32_t *flag asm("a5") = &s_flag_addr[s_flag_idx];
        uint32_t prev_intlevel = rv_utils_set_intlevel(3);
        s_core1_spinning = true;
        __asm__ volatile(
            ".balign 8\n"
            "c.nop\n"
            "c.nop\n"
            "1: lw a4, 0(a5)\n"
            "   bnez a4, 1b\n"
            "nop\n"
            "nop\n"
            :: "r"(flag) : "a4", "memory");
        rv_utils_restore_intlevel(prev_intlevel);
        s_core1_spinning = false;
    }

    s_core1_task = NULL;
    vTaskDelete(NULL);
}

static void run_cache_arbiter_livelock_test(uint32_t alloc_caps, uint32_t passes, uint32_t yield_interval, const char *mem_name)
{
    volatile uint32_t *flag_addr = heap_caps_aligned_alloc(64, FLAG_WORDS * sizeof(uint32_t), alloc_caps);
    TEST_ASSERT_NOT_NULL(flag_addr);

    volatile uint32_t *buf = heap_caps_malloc(REPRO_BYTES, alloc_caps);
    if (buf == NULL) {
        heap_caps_free((void *)flag_addr);
        TEST_FAIL_MESSAGE("Failed to allocate test buffer");
    }

    for (uint32_t i = 0; i < FLAG_WORDS; i++) {
        flag_addr[i] = 1;
    }
    memset((void *)buf, 0, REPRO_BYTES);

    size_t nwords = REPRO_BYTES / sizeof(uint32_t);
    s_flag_addr = flag_addr;
    s_core1_stop = false;
    s_core1_spinning = false;

    BaseType_t ret = xTaskCreatePinnedToCore(core1_spin_task, "livelock_spin", 2048, NULL,
                                             configMAX_PRIORITIES - 1, &s_core1_task, 1);
    TEST_ASSERT_EQUAL(pdPASS, ret);

    printf("cache_arbiter_livelock (%s): flag=0x%08x buf=0x%08x passes=%u rounds=%u\n",
           mem_name, (unsigned)(uintptr_t)flag_addr, (unsigned)(uintptr_t)buf,
           (unsigned)passes, (unsigned)REPRO_ROUNDS);

    for (uint32_t pass = 0; pass < passes; pass++) {
        uint32_t idx = pass % FLAG_WORDS;
        flag_addr[idx] = 1;
        s_flag_idx = idx;
        __sync_synchronize();

        xTaskNotifyGive(s_core1_task);
        while (!s_core1_spinning) {
            portNOP();
            portNOP();
        }

        for (uint32_t r = 0; r < REPRO_ROUNDS; r++) {
            for (size_t i = 0; i < nwords; i += REPRO_STRIDE_WORDS) {
                buf[i] = buf[i] + 1;
            }
        }

        flag_addr[idx] = 0;
        while (s_core1_spinning) {
            portNOP();
            portNOP();
        }

        printf("cache_arbiter_livelock (%s): pass=%u/%u idx=%u flag=0x%08x\n",
               mem_name, (unsigned)(pass + 1), (unsigned)passes, (unsigned)idx,
               (unsigned)(uintptr_t)&flag_addr[idx]);

        if ((pass + 1) % yield_interval == 0) {
            vTaskDelay(1);
        }
    }

    s_core1_stop = true;
    __sync_synchronize();
    xTaskNotifyGive(s_core1_task);
    while (s_core1_task != NULL) {
        vTaskDelay(1);
    }

    uint32_t expected = passes * REPRO_ROUNDS;
    for (size_t i = 0; i < nwords; i += REPRO_STRIDE_WORDS) {
        TEST_ASSERT_EQUAL_UINT32(expected, buf[i]);
    }

    printf("cache_arbiter_livelock (%s): PASS passes=%u\n", mem_name, (unsigned)passes);

    heap_caps_free((void *)buf);
    heap_caps_free((void *)flag_addr);
    s_flag_addr = NULL;
}

#if CONFIG_IDF_TARGET_ESP32P4
TEST_CASE("L1 D-cache arbiter livelock stress test (internal RAM)", "[cache_arbiter_livelock]")
{
    run_cache_arbiter_livelock_test(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
                                    INTERNAL_REPRO_PASSES, 4, "internal RAM");
}
#endif

#if CONFIG_SPIRAM
TEST_CASE("L1 D-cache arbiter livelock stress test (PSRAM)", "[cache_arbiter_livelock]")
{
    run_cache_arbiter_livelock_test(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                    PSRAM_REPRO_PASSES, 1, "PSRAM");
}
#endif
