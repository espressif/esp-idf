/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 Unit tests for FreeRTOS preemption
*/

#include <esp_types.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "unity.h"
#include "sdkconfig.h"

/*
 * Test: A lower-priority task must be able to run and send data to a queue
 * when the higher-priority task yields (blocks).
 *
 * Pattern: The lower-priority task blocks on a semaphore until told to proceed,
 * then sends to a queue. The higher-priority task gives the semaphore and
 * immediately blocks on the queue receive.
 */

static void task_send_to_queue(void *param)
{
    void **args = (void **)param;
    QueueHandle_t queue = (QueueHandle_t)args[0];
    SemaphoreHandle_t sem = (SemaphoreHandle_t)args[1];

    /* Block until the main task tells us to go */
    xSemaphoreTake(sem, portMAX_DELAY);

    uint32_t value = 42;
    xQueueSendToBack(queue, &value, 0);

    /* Stay alive until deleted */
    vTaskSuspend(NULL);
}

TEST_CASE("Yield from lower priority task, same CPU", "[freertos]")
{
    for (int i = 0; i < 3; i++) {
        TaskHandle_t sender_task;
        QueueHandle_t queue = xQueueCreate(1, sizeof(uint32_t));
        SemaphoreHandle_t sem = xSemaphoreCreateBinary();
        void *args[2] = { queue, sem };

        /* Lower-priority task blocks on the semaphore */
        xTaskCreatePinnedToCore(task_send_to_queue, "YIELD", 2048, args,
                                CONFIG_UNITY_FREERTOS_PRIORITY - 1, &sender_task,
                                CONFIG_UNITY_FREERTOS_CPU);

        /* Let the task start and block on the semaphore */
        vTaskDelay(pdMS_TO_TICKS(10));

        /* Give the semaphore — the lower-priority task won't run yet because
         * we (higher priority) are still ready. Then block on queue receive,
         * which yields the CPU to the lower-priority task. */
        xSemaphoreGive(sem);

        uint32_t received;
        TEST_ASSERT(xQueueReceive(queue, &received, pdMS_TO_TICKS(100)));
        TEST_ASSERT_EQUAL(42, received);

        vTaskDelete(sender_task);
        vQueueDelete(queue);
        vSemaphoreDelete(sem);
    }
}

typedef enum {
    SCHEDULER_STATE_CHECK_MUTEX,
    SCHEDULER_STATE_CHECK_DELAY,
    SCHEDULER_STATE_CHECK_DELAY_UNTIL,
} scheduler_state_check_t;

typedef struct {
    SemaphoreHandle_t mutex;
    scheduler_state_check_t check;
    TickType_t last_wake_time;
    atomic_bool ready;
    atomic_bool proceed;
    atomic_bool entering;
    atomic_bool finished;
    BaseType_t taken;
} scheduler_state_test_t;

static uint64_t monotonic_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static void run_check_after_switch(void *arg)
{
    scheduler_state_test_t *test = arg;
    test->last_wake_time = xTaskGetTickCount();
    atomic_store(&test->ready, true);
    while (!atomic_load(&test->proceed)) {
    }

    atomic_store(&test->entering, true);
    switch (test->check) {
    case SCHEDULER_STATE_CHECK_MUTEX:
        test->taken = xSemaphoreTake(test->mutex, 1);
        if (test->taken == pdTRUE) {
            xSemaphoreGive(test->mutex);
        }
        break;
    case SCHEDULER_STATE_CHECK_DELAY:
        vTaskDelay(1);
        break;
    case SCHEDULER_STATE_CHECK_DELAY_UNTIL:
        xTaskDelayUntil(&test->last_wake_time, 10);
        break;
    }
    atomic_store(&test->finished, true);
    vTaskSuspend(NULL);
}

static void check_scheduler_state_while_suspended(scheduler_state_check_t check)
{
    scheduler_state_test_t test = {
        .check = check,
    };
    if (check == SCHEDULER_STATE_CHECK_MUTEX) {
        test.mutex = xSemaphoreCreateMutex();
        TEST_ASSERT_NOT_NULL(test.mutex);
    }

    TaskHandle_t task;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(run_check_after_switch, "state_check", 4096, &test,
                                        CONFIG_UNITY_FREERTOS_PRIORITY - 1, &task));

    uint64_t deadline = monotonic_us() + 1000000;
    while (!atomic_load(&test.ready) && monotonic_us() < deadline) {
        vTaskDelay(1);
    }
    bool ready = atomic_load(&test.ready);

    /* The worker keeps executing application code after the tick switches back to us.
     * Let it enter xSemaphoreTake() while we hold the scheduler suspended. */
    vTaskSuspendAll();
    atomic_store(&test.proceed, true);
    deadline = monotonic_us() + 1000000;
    while (!atomic_load(&test.entering) && monotonic_us() < deadline) {
    }
    bool entering = atomic_load(&test.entering);
    deadline = monotonic_us() + 2 * portTICK_PERIOD_MS * 1000;
    while (monotonic_us() < deadline) {
    }
    bool finished_while_suspended = atomic_load(&test.finished);
    xTaskResumeAll();

    deadline = monotonic_us() + 1000000;
    while (!atomic_load(&test.finished) && monotonic_us() < deadline) {
        vTaskDelay(1);
    }
    bool finished = atomic_load(&test.finished);
    vTaskDelete(task);
    if (test.mutex != NULL) {
        vSemaphoreDelete(test.mutex);
    }

    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_TRUE(entering);
    TEST_ASSERT_FALSE(finished_while_suspended);
    TEST_ASSERT_TRUE(finished);
    if (check == SCHEDULER_STATE_CHECK_MUTEX) {
        TEST_ASSERT_EQUAL(pdTRUE, test.taken);
    }
}

TEST_CASE("Switched-out task waits before checking scheduler state", "[freertos]")
{
    check_scheduler_state_while_suspended(SCHEDULER_STATE_CHECK_MUTEX);
    check_scheduler_state_while_suspended(SCHEDULER_STATE_CHECK_DELAY);
    check_scheduler_state_while_suspended(SCHEDULER_STATE_CHECK_DELAY_UNTIL);
}
