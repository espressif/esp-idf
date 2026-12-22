/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests for CONFIG_FREERTOS_IDLE_SHOULD_YIELD.
 *
 * Background: a task at the idle priority (0) shares its core with the idle task. Without the option, the idle task
 * waits for an interrupt on each of its turns, so the CPU time of that turn is lost. A task at priority 0 that never
 * blocks then gets only about half of the CPU time. With the option, the idle task gives its turn to that task.
 *
 * How this is measured: a worker task counts how much work it gets done in a fixed time. This is done at priority 1,
 * where the idle task never runs (the reference), and then at priority 0. The "CPU share" is the work done at
 * priority 0 as a percentage of the reference. A share close to 100% means the idle task takes no time from the
 * worker.
 *
 * The idle task can get the CPU from the worker in three ways. Each one has its own test case:
 *   1. At a tick, by the time slicing between the tasks at priority 0.
 *   2. When the worker calls taskYIELD().
 *   3. When a higher priority task preempts the worker and then blocks again.
 *
 * More test cases check what the option must not change: the idle task still waits for an interrupt when no task at
 * priority 0 is ready (or only one that is pinned to the other core), and it still runs regularly when one is.
 */

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdbool.h>
#include "esp_freertos_hooks.h"
#include "driver/gptimer.h"
#include "unity.h"

#if CONFIG_FREERTOS_IDLE_SHOULD_YIELD

#define MEASURE_TICKS       pdMS_TO_TICKS(200)

/* ---------------------------------------------------- Worker ------------------------------------------------------ */

typedef enum {
    WORKER_NEVER_YIELDS,    /* Works without ever giving up the CPU */
    WORKER_CALLS_YIELD,     /* Calls taskYIELD() after every few chunks of work */
} worker_type_t;

typedef struct {
    worker_type_t type;
    volatile uint32_t work_done;    /* Number of chunks of work done so far */
    TaskHandle_t task;
} worker_t;

static void worker_task(void *arg)
{
    worker_t *worker = arg;
    for (;;) {
        for (volatile int i = 0; i < 100; i++) {
        }
        worker->work_done++;
        if (worker->type == WORKER_CALLS_YIELD && worker->work_done % 10 == 0) {
            taskYIELD();
        }
    }
}

static void worker_start(worker_t *worker, UBaseType_t prio, BaseType_t core)
{
    worker->work_done = 0;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(worker_task, "worker", 2048, worker, prio, &worker->task, core));
    /* Let the worker get going before anything is measured */
    vTaskDelay(pdMS_TO_TICKS(10));
}

static void worker_stop(worker_t *worker)
{
    vTaskDelete(worker->task);
    /* Let the idle task run and free the worker */
    vTaskDelay(pdMS_TO_TICKS(10));
}

/* Work that a worker at the given priority gets done on the given core in MEASURE_TICKS */
static uint32_t measure_work(worker_type_t type, UBaseType_t prio, BaseType_t core)
{
    worker_t worker = { .type = type };

    worker_start(&worker, prio, core);
    uint32_t start = worker.work_done;
    vTaskDelay(MEASURE_TICKS);
    uint32_t end = worker.work_done;
    worker_stop(&worker);

    return end - start;
}

/* CPU share in percent: work done by a worker at priority 0, compared to the same worker at priority 1 */
static uint32_t measure_cpu_share(worker_type_t type, BaseType_t core)
{
    uint32_t reference = measure_work(type, 1, core);
    uint32_t idle_prio = measure_work(type, tskIDLE_PRIORITY, core);
    uint32_t share = (uint32_t)(100ULL * idle_prio / reference);

    printf("%s: work done at priority 1: %" PRIu32 ", at priority 0: %" PRIu32 ", CPU share %" PRIu32 "%%\n",
           core == tskNO_AFFINITY ? "no affinity" : core == 0 ? "core 0" : "core 1", reference, idle_prio, share);
    return share;
}

/* ------------------------------------------ 1. Idle task runs at a tick ------------------------------------------- */

TEST_CASE("Idle task yields to tasks at the idle priority", "[freertos]")
{
    /* The worker never gives up the CPU. The idle task gets it at a tick and must give it back at once, instead of
     * keeping it until the next tick.
     *
     * Without the option the share is about 50% */
    const uint32_t min_share = 90;

    for (BaseType_t core = 0; core < configNUMBER_OF_CORES; core++) {
        TEST_ASSERT_GREATER_THAN_UINT32(min_share, measure_cpu_share(WORKER_NEVER_YIELDS, core));
    }
#if configNUMBER_OF_CORES > 1
    /* A worker that is not pinned can run on any core, so the idle task of each core must yield to it */
    TEST_ASSERT_GREATER_THAN_UINT32(min_share, measure_cpu_share(WORKER_NEVER_YIELDS, tskNO_AFFINITY));
#endif
}

/* ------------------------------------ 2. Idle task runs after a taskYIELD() --------------------------------------- */

TEST_CASE("Idle task yields to tasks at the idle priority that yield", "[freertos]")
{
    /* The worker calls taskYIELD(), which gives the CPU to the idle task in the middle of a tick. The idle task must
     * see that the worker is still ready and give the CPU back, instead of waiting for the next tick.
     *
     * Each yield costs two context switches, so the share is well below 100%. Without the option it is below 5% */
    const uint32_t min_share = 50;

    for (BaseType_t core = 0; core < configNUMBER_OF_CORES; core++) {
        TEST_ASSERT_GREATER_THAN_UINT32(min_share, measure_cpu_share(WORKER_CALLS_YIELD, core));
    }
}

/* ------------------------------ 3. Idle task runs after a higher priority task -------------------------------- */

#define PREEMPT_PERIOD_US   500

static TaskHandle_t s_preempt_task;
static gptimer_handle_t s_preempt_timer;

static bool preempt_timer_cb(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *arg)
{
    BaseType_t yield = pdFALSE;
    vTaskNotifyGiveFromISR(s_preempt_task, &yield);
    return yield == pdTRUE;
}

static void preempt_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

/* Start a high priority task on the given core, which a timer wakes up every PREEMPT_PERIOD_US. The task does no
 * work: it preempts what runs on the core and blocks again */
static void preemption_start(BaseType_t core)
{
    const gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
    };
    const gptimer_alarm_config_t alarm_config = {
        .alarm_count = PREEMPT_PERIOD_US,
        .flags.auto_reload_on_alarm = true,
    };
    const gptimer_event_callbacks_t cbs = {
        .on_alarm = preempt_timer_cb,
    };

    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(preempt_task, "preempt", 2048, NULL, configMAX_PRIORITIES - 2,
                                                      &s_preempt_task, core));
    TEST_ESP_OK(gptimer_new_timer(&timer_config, &s_preempt_timer));
    TEST_ESP_OK(gptimer_set_alarm_action(s_preempt_timer, &alarm_config));
    TEST_ESP_OK(gptimer_register_event_callbacks(s_preempt_timer, &cbs, NULL));
    TEST_ESP_OK(gptimer_enable(s_preempt_timer));
    TEST_ESP_OK(gptimer_start(s_preempt_timer));
}

static void preemption_stop(void)
{
    TEST_ESP_OK(gptimer_stop(s_preempt_timer));
    TEST_ESP_OK(gptimer_disable(s_preempt_timer));
    TEST_ESP_OK(gptimer_del_timer(s_preempt_timer));
    vTaskDelete(s_preempt_task);
    /* Let the idle task run and free the task */
    vTaskDelay(pdMS_TO_TICKS(10));
}

TEST_CASE("Idle task yields to tasks at the idle priority that get preempted", "[freertos]")
{
    /* A higher priority task preempts the worker several times per tick and blocks again. The scheduler can then
     * give the CPU to the idle task instead of the worker, in the middle of a tick. The idle task must give it back
     * to the worker, instead of waiting for the next tick.
     *
     * The reference (worker at priority 1) is preempted in the same way, so the share only shows the time that the
     * idle task takes. Without the option it is about 50% */
    const uint32_t min_share = 85;

    for (BaseType_t core = 0; core < configNUMBER_OF_CORES; core++) {
        preemption_start(core);
        uint32_t share = measure_cpu_share(WORKER_NEVER_YIELDS, core);
        preemption_stop();

        TEST_ASSERT_GREATER_THAN_UINT32(min_share, share);
    }
}

/* ------------------------------------ What the option must not change ----------------------------------------- */

static volatile uint32_t s_idle_turns[configNUMBER_OF_CORES];

static bool count_idle_turn(void)
{
    s_idle_turns[xPortGetCoreID()]++;
    return true;
}

/* Number of turns that the idle task of each core takes in MEASURE_TICKS. An idle hook is called once per turn */
static void measure_idle_turns(uint32_t turns[configNUMBER_OF_CORES])
{
    uint32_t start[configNUMBER_OF_CORES];

    for (int core = 0; core < configNUMBER_OF_CORES; core++) {
        TEST_ESP_OK(esp_register_freertos_idle_hook_for_cpu(count_idle_turn, core));
    }
    for (int core = 0; core < configNUMBER_OF_CORES; core++) {
        start[core] = s_idle_turns[core];
    }
    vTaskDelay(MEASURE_TICKS);
    for (int core = 0; core < configNUMBER_OF_CORES; core++) {
        turns[core] = s_idle_turns[core] - start[core];
    }
    for (int core = 0; core < configNUMBER_OF_CORES; core++) {
        esp_deregister_freertos_idle_hook_for_cpu(count_idle_turn, core);
    }
}

TEST_CASE("Idle task waits for interrupts when no task at the idle priority is ready", "[freertos]")
{
    /* With nothing to yield to, the idle task must wait for an interrupt on each turn, as it does without the
     * option. It then takes about one turn per tick. An idle task that does not wait takes thousands of turns per
     * tick and keeps the CPU from saving power.
     *
     * Interrupts other than the tick also end a turn, so a few turns per tick are accepted */
    const uint32_t max_turns = 3 * MEASURE_TICKS;
    uint32_t turns[configNUMBER_OF_CORES];

    measure_idle_turns(turns);

    for (int core = 0; core < configNUMBER_OF_CORES; core++) {
        printf("core %d: %" PRIu32 " idle task turns in %d ticks\n", core, turns[core], (int)MEASURE_TICKS);
        TEST_ASSERT_LESS_THAN_UINT32(max_turns, turns[core]);
    }
}

#if configNUMBER_OF_CORES > 1
TEST_CASE("Idle task waits for interrupts when the task at the idle priority is pinned to the other core", "[freertos]")
{
    /* A task at the idle priority that is ready, but can only run on the other core, must not make the idle task of
     * this core yield. The idle task must wait for an interrupt on each turn, as when no such task is ready.
     *
     * Same limit as in the test case above */
    const uint32_t max_turns = 3 * MEASURE_TICKS;

    for (BaseType_t core = 0; core < configNUMBER_OF_CORES; core++) {
        const BaseType_t other_core = !core;
        worker_t worker = { .type = WORKER_NEVER_YIELDS };
        uint32_t turns[configNUMBER_OF_CORES];

        worker_start(&worker, tskIDLE_PRIORITY, other_core);
        measure_idle_turns(turns);
        worker_stop(&worker);

        printf("core %d: %" PRIu32 " idle task turns in %d ticks, worker on core %d\n", (int)core, turns[core],
               (int)MEASURE_TICKS, (int)other_core);
        TEST_ASSERT_LESS_THAN_UINT32(max_turns, turns[core]);
    }
}
#endif

TEST_CASE("Idle task runs on each tick when a task at the idle priority is ready", "[freertos]")
{
    /* The idle task gives its time to the worker, but it must still get a turn itself: the idle hooks, the task
     * watchdog and the cleanup of deleted tasks all run from the idle task. With one worker on the core, the idle
     * task gets a turn on each tick.
     *
     * A few ticks can be missed when other tasks run, so 90% of the ticks is accepted */
    const uint32_t min_turns = MEASURE_TICKS * 9 / 10;

    for (BaseType_t core = 0; core < configNUMBER_OF_CORES; core++) {
        worker_t worker = { .type = WORKER_NEVER_YIELDS };
        uint32_t turns[configNUMBER_OF_CORES];

        worker_start(&worker, tskIDLE_PRIORITY, core);
        measure_idle_turns(turns);
        worker_stop(&worker);

        printf("core %d: %" PRIu32 " idle task turns in %d ticks\n", (int)core, turns[core], (int)MEASURE_TICKS);
        TEST_ASSERT_GREATER_OR_EQUAL_UINT32(min_turns, turns[core]);
    }
}

#endif /* CONFIG_FREERTOS_IDLE_SHOULD_YIELD */
