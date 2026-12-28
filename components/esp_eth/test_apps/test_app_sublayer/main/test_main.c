/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "unity.h"
#include "unity_test_utils_memory.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_netif.h"
#include "sdkconfig.h"
#include "test_sublayer_common.h"

#ifndef CONFIG_ETH_SUBLAYER_SUPPORT
#error "This test app requires CONFIG_ETH_SUBLAYER_SUPPORT"
#endif

#define TEST_TASK_STACK_SIZE 8192
#define TEST_TASK_PRIORITY   5
/* Some resources are lazy allocated in lwIP which we don't have under control */
#define TEST_MEMORY_LEAK_THRESHOLD 400

void setUp(void)
{
    unity_utils_record_free_mem();
}

void tearDown(void)
{
    sublayer_test_force_teardown();
    /* The idle task frees the stacks of deleted tasks. Let it run first. */
    vTaskDelay(pdMS_TO_TICKS(100));
    unity_utils_evaluate_leaks_direct(TEST_MEMORY_LEAK_THRESHOLD);
}

static void test_task(void *pvParameters)
{
    unity_run_menu();
}

void app_main(void)
{
    /* esp_netif_init() performs one-time lwIP allocations that intentionally
     * live for the process lifetime. Do that before Unity records a per-test
     * heap baseline so security tests measure their own ownership only. */
    ESP_ERROR_CHECK(esp_netif_init());

    xTaskCreatePinnedToCore(test_task, "testTask", TEST_TASK_STACK_SIZE,
                            NULL, TEST_TASK_PRIORITY, NULL, tskNO_AFFINITY);
}
