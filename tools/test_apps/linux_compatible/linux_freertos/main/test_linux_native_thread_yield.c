/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <pthread.h>
#include <stdatomic.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

#define NATIVE_YIELD_TEST_ATTEMPTS 5

static TaskHandle_t s_waiting_task;
static TaskHandle_t s_test_task;
static _Atomic TickType_t s_tick_before_notify;
static _Atomic bool s_woke_before_tick;

static void notification_task(void *arg)
{
    (void)arg;

    while (true) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xTaskNotifyGive(s_test_task);
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        atomic_store(&s_woke_before_tick,
                     xTaskGetTickCount() == atomic_load(&s_tick_before_notify));
        xTaskNotifyGive(s_test_task);
    }
}

static void *native_thread(void *arg)
{
    (void)arg;

    atomic_store(&s_tick_before_notify, xTaskGetTickCount());
    BaseType_t higher_priority_task_woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_waiting_task, &higher_priority_task_woken);
    portYIELD_FROM_ISR(higher_priority_task_woken);
    return NULL;
}

TEST_CASE("A yield from a native thread wakes a FreeRTOS task before the next tick", "[freertos][linux]")
{
    s_test_task = xTaskGetCurrentTaskHandle();
    bool woke_before_tick = false;

    TEST_ASSERT_EQUAL(pdPASS,
                      xTaskCreate(notification_task, "notification", 4096, NULL,
                                  CONFIG_UNITY_FREERTOS_PRIORITY + 1, &s_waiting_task));

    for (int attempt = 0; attempt < NATIVE_YIELD_TEST_ATTEMPTS && !woke_before_tick; attempt++) {
        atomic_store(&s_woke_before_tick, false);

        xTaskNotifyGive(s_waiting_task);
        TEST_ASSERT_EQUAL(pdTRUE, ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)));

        pthread_t thread;
        TEST_ASSERT_EQUAL(0, pthread_create(&thread, NULL, native_thread, NULL));
        TEST_ASSERT_EQUAL(0, pthread_detach(thread));

        TEST_ASSERT_EQUAL(pdTRUE, ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)));
        woke_before_tick = atomic_load(&s_woke_before_tick);
    }

    vTaskDelete(s_waiting_task);
    TEST_ASSERT_TRUE_MESSAGE(woke_before_tick,
                             "native-thread yield did not wake the task before the next tick");
}
