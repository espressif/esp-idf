/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include "unity.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "test_utils.h"
#include "esp_expression_with_stack.h"

#if !TEMPORARY_DISABLED_FOR_TARGETS(ESP32P4) // TODO IDF-8832: RISC-V FPU does not work on shared stack,
// esp_execute_shared_stack_function might be deprecated because of
// the FPU issue and all the other issues with it.

#define SHARED_STACK_SIZE 8192

static StackType_t *shared_stack_sp = NULL;

void external_stack_function(void)
{
    printf("Executing this printf from external stack! sp=%p\n", esp_cpu_get_sp());

    shared_stack_sp = (StackType_t *)esp_cpu_get_sp();

    char *res = NULL;
    /* Test return value from asprintf, this could potentially help catch a misaligned
       stack pointer error */
    asprintf(&res, "%d %011i %lu %p %x %c %.4f\n", 42, 2147483647, 2147483648UL, (void *) 0x40010000, 0x40020000, 'Q', 1.0f / 137.0f);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("42 02147483647 2147483648 0x40010000 40020000 Q 0.0073\n", res);
    free(res);
}

void another_external_stack_function(void)
{
    //We can even use Freertos resources inside of this context.
    printf("We can even use FreeRTOS resources... yielding, sp=%p\n", esp_cpu_get_sp());
    taskYIELD();
    shared_stack_sp = (StackType_t *)esp_cpu_get_sp();
}

TEST_CASE("test printf using shared buffer stack", "[shared_stack]")
{
    StackType_t *shared_stack = malloc(SHARED_STACK_SIZE);

    TEST_ASSERT_NOT_NULL(shared_stack);

    SemaphoreHandle_t printf_lock = xSemaphoreCreateMutex();
    TEST_ASSERT_NOT_NULL(printf_lock);
    printf("current task sp: %p\n", esp_cpu_get_sp());
    printf("shared_stack: %p\n", (void *)shared_stack);
    printf("shared_stack expected top: %p\n", (void *)(shared_stack + SHARED_STACK_SIZE));

    esp_execute_shared_stack_function(printf_lock,
                                      shared_stack,
                                      SHARED_STACK_SIZE,
                                      external_stack_function);

    TEST_ASSERT(((shared_stack_sp >= shared_stack) &&
                 (shared_stack_sp < (shared_stack + SHARED_STACK_SIZE))));

    esp_execute_shared_stack_function(printf_lock,
                                      shared_stack,
                                      SHARED_STACK_SIZE,
                                      another_external_stack_function);

    TEST_ASSERT(((shared_stack_sp >= shared_stack) &&
                 (shared_stack_sp < (shared_stack + SHARED_STACK_SIZE))));

    vSemaphoreDelete(printf_lock);
    free(shared_stack);
}

#define SHARED_STACK_USERS_NUM 2

typedef struct {
    SemaphoreHandle_t lock;
    StackType_t *shared_stack;
    shared_stack_function function;
    SemaphoreHandle_t entered;
    SemaphoreHandle_t done;
    StackType_t *sp_in_function;
    bool other_entered;
    StackType_t *stack_start_before;
    StackType_t *stack_start_after;
} shared_stack_user_t;

static shared_stack_user_t s_users[SHARED_STACK_USERS_NUM];

static void concurrent_shared_stack_function(int idx)
{
    s_users[idx].sp_in_function = (StackType_t *)esp_cpu_get_sp();
    /* Make sure that both tasks are inside their shared stack functions at the same time */
    xSemaphoreGive(s_users[idx].entered);
    s_users[idx].other_entered = xSemaphoreTake(s_users[!idx].entered, pdMS_TO_TICKS(1000)) == pdTRUE;
}

static void concurrent_shared_stack_function_0(void)
{
    concurrent_shared_stack_function(0);
}

static void concurrent_shared_stack_function_1(void)
{
    concurrent_shared_stack_function(1);
}

static void shared_stack_user_task(void *arg)
{
    shared_stack_user_t *user = (shared_stack_user_t *)arg;

    user->stack_start_before = xTaskGetStackStart(NULL);
    esp_execute_shared_stack_function(user->lock, user->shared_stack, SHARED_STACK_SIZE, user->function);
    user->stack_start_after = xTaskGetStackStart(NULL);

    xSemaphoreGive(user->done);
    vTaskDelete(NULL);
}

TEST_CASE("test shared stack used concurrently with different locks", "[shared_stack]")
{
    const shared_stack_function functions[SHARED_STACK_USERS_NUM] = {
        concurrent_shared_stack_function_0,
        concurrent_shared_stack_function_1,
    };

    for (int i = 0; i < SHARED_STACK_USERS_NUM; i++) {
        s_users[i] = (shared_stack_user_t) {
            .lock = xSemaphoreCreateMutex(),
            .shared_stack = malloc(SHARED_STACK_SIZE),
            .function = functions[i],
            .entered = xSemaphoreCreateBinary(),
            .done = xSemaphoreCreateBinary(),
        };
        TEST_ASSERT_NOT_NULL(s_users[i].lock);
        TEST_ASSERT_NOT_NULL(s_users[i].shared_stack);
        TEST_ASSERT_NOT_NULL(s_users[i].entered);
        TEST_ASSERT_NOT_NULL(s_users[i].done);
    }

    for (int i = 0; i < SHARED_STACK_USERS_NUM; i++) {
        TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(shared_stack_user_task, "shared_stack_user", 4096,
                                              &s_users[i], uxTaskPriorityGet(NULL), NULL));
    }

    for (int i = 0; i < SHARED_STACK_USERS_NUM; i++) {
        TEST_ASSERT_TRUE(xSemaphoreTake(s_users[i].done, pdMS_TO_TICKS(2000)));
    }

    for (int i = 0; i < SHARED_STACK_USERS_NUM; i++) {
        TEST_ASSERT_TRUE(s_users[i].other_entered);
        TEST_ASSERT(s_users[i].sp_in_function >= s_users[i].shared_stack &&
                    s_users[i].sp_in_function < s_users[i].shared_stack + SHARED_STACK_SIZE);
        TEST_ASSERT_EQUAL_PTR(s_users[i].stack_start_before, s_users[i].stack_start_after);

        vSemaphoreDelete(s_users[i].lock);
        vSemaphoreDelete(s_users[i].entered);
        vSemaphoreDelete(s_users[i].done);
        free(s_users[i].shared_stack);
    }

    /* Let the idle task free the deleted tasks */
    vTaskDelay(pdMS_TO_TICKS(10));
}

static StackType_t *s_inner_sp;
static StackType_t *s_outer_sp_after_inner;

static void nested_inner_function(void)
{
    s_inner_sp = (StackType_t *)esp_cpu_get_sp();
}

static void nested_outer_function(void)
{
    esp_execute_shared_stack_function(s_users[1].lock, s_users[1].shared_stack, SHARED_STACK_SIZE, nested_inner_function);
    s_outer_sp_after_inner = (StackType_t *)esp_cpu_get_sp();
}

TEST_CASE("test shared stack function called from another shared stack function", "[shared_stack]")
{
    for (int i = 0; i < SHARED_STACK_USERS_NUM; i++) {
        s_users[i] = (shared_stack_user_t) {
            .lock = xSemaphoreCreateMutex(),
            .shared_stack = malloc(SHARED_STACK_SIZE),
        };
        TEST_ASSERT_NOT_NULL(s_users[i].lock);
        TEST_ASSERT_NOT_NULL(s_users[i].shared_stack);
    }
    s_inner_sp = NULL;
    s_outer_sp_after_inner = NULL;
    StackType_t *stack_start = xTaskGetStackStart(NULL);

    esp_execute_shared_stack_function(s_users[0].lock, s_users[0].shared_stack, SHARED_STACK_SIZE, nested_outer_function);

    TEST_ASSERT(s_inner_sp >= s_users[1].shared_stack && s_inner_sp < s_users[1].shared_stack + SHARED_STACK_SIZE);
    TEST_ASSERT(s_outer_sp_after_inner >= s_users[0].shared_stack &&
                s_outer_sp_after_inner < s_users[0].shared_stack + SHARED_STACK_SIZE);
    TEST_ASSERT_EQUAL_PTR(stack_start, xTaskGetStackStart(NULL));

    for (int i = 0; i < SHARED_STACK_USERS_NUM; i++) {
        vSemaphoreDelete(s_users[i].lock);
        free(s_users[i].shared_stack);
    }
}

#define PREEMPTION_TEST_STACK_SIZE  4096
#define PREEMPTION_TEST_TIME_MS     1000

static volatile bool s_preemption_test_stop;
static volatile uint32_t s_preempted_calls;

static void count_call_function(void)
{
    s_preempted_calls++;
}

static void preempting_task(void *arg)
{
    while (!s_preemption_test_stop) {
        vTaskDelay(1);
    }
    xSemaphoreGive((SemaphoreHandle_t)arg);
    vTaskSuspend(NULL);
}

static void preempted_task(void *arg)
{
    shared_stack_user_t *user = (shared_stack_user_t *)arg;

    while (!s_preemption_test_stop) {
        esp_execute_shared_stack_function(user->lock, user->shared_stack, PREEMPTION_TEST_STACK_SIZE, count_call_function);
    }
    xSemaphoreGive(user->done);
    vTaskSuspend(NULL);
}

/*
 * The task is preempted on every tick while it switches to the shared stack and back.
 * If the stack bounds in the TCB and SP are not switched together, a context switch can see SP
 * outside of the stack bounds, which is reported as a stack overflow by CONFIG_FREERTOS_CHECK_STACKOVERFLOW_PTRVAL.
 * SP is only below the bounds if the shared stack is located above the task stack.
 */
TEST_CASE("test shared stack switching while the task is preempted", "[shared_stack]")
{
    StackType_t *buffers[2] = {
        heap_caps_malloc(PREEMPTION_TEST_STACK_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        heap_caps_malloc(PREEMPTION_TEST_STACK_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
    };
    TEST_ASSERT_NOT_NULL(buffers[0]);
    TEST_ASSERT_NOT_NULL(buffers[1]);
    StackType_t *task_stack = (buffers[0] < buffers[1]) ? buffers[0] : buffers[1];
    StaticTask_t *task_tcb = heap_caps_calloc(1, sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(task_tcb);
    SemaphoreHandle_t preempting_done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(preempting_done);

    shared_stack_user_t user = {
        .lock = xSemaphoreCreateMutex(),
        .shared_stack = (buffers[0] < buffers[1]) ? buffers[1] : buffers[0],
        .done = xSemaphoreCreateBinary(),
    };
    TEST_ASSERT_NOT_NULL(user.lock);
    TEST_ASSERT_NOT_NULL(user.done);
    s_preemption_test_stop = false;
    s_preempted_calls = 0;

    TaskHandle_t preempted = xTaskCreateStaticPinnedToCore(preempted_task, "preempted", PREEMPTION_TEST_STACK_SIZE, &user,
                                                           uxTaskPriorityGet(NULL), task_stack, task_tcb, 0);
    TEST_ASSERT_NOT_NULL(preempted);
    TaskHandle_t preempting = NULL;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(preempting_task, "preempting", 2048, preempting_done,
                                                      uxTaskPriorityGet(NULL) + 1, &preempting, 0));

    vTaskDelay(pdMS_TO_TICKS(PREEMPTION_TEST_TIME_MS));
    s_preemption_test_stop = true;
    TEST_ASSERT_TRUE(xSemaphoreTake(user.done, pdMS_TO_TICKS(1000)));
    TEST_ASSERT_TRUE(xSemaphoreTake(preempting_done, pdMS_TO_TICKS(1000)));
    vTaskDelete(preempted);
    vTaskDelete(preempting);
    /* Let the idle task free the deleted tasks */
    vTaskDelay(pdMS_TO_TICKS(10));

    printf("Calls on the shared stack: %" PRIu32 "\n", s_preempted_calls);
    TEST_ASSERT_GREATER_THAN_UINT32(0, s_preempted_calls);

    vSemaphoreDelete(user.lock);
    vSemaphoreDelete(user.done);
    vSemaphoreDelete(preempting_done);
    free(task_tcb);
    free(buffers[0]);
    free(buffers[1]);
}
#endif // !TEMPORARY_DISABLED_FOR_TARGETS(ESP32P4)
