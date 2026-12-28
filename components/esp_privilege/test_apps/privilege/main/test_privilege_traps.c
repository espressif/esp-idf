/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Tests of runs of U-mode programs */

#include <stdlib.h>
#include "unity.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_cpu.h"
#include "esp_ipc_isr.h"
#include "riscv/csr_clic.h"
#include "riscv/encoding.h"
#include "riscv/rv_utils.h"
#include "esp_privilege_umode_domain.h"
#include "privilege_test_fixture.h"
#include "user/app_traps.h"

/* An address outside every mapping of the programs */
#define UNMAPPED_VA 0x10000000u
/* Addresses of the code and the stack of the programs of a few instructions */
#define CODE_VA  0x20000000u
#define STACK_VA 0x20002000u
/* Address of the page that the marking program writes */
#define MARK_VA  0x30000000u

/* Page that the marking program writes when its run is in progress */
static uint32_t s_mark_page[ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE / sizeof(uint32_t)]
__attribute__((aligned(ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE)));

/* The U-mode program in user/app_traps.c, see umode_elf_add_program() in CMakeLists.txt */
extern const uint8_t app_traps_elf_start[] asm("_binary_app_traps_elf_start");
extern const uint8_t app_traps_elf_end[] asm("_binary_app_traps_elf_end");

static esp_privilege_umode_domain_handle_t load_app(void)
{
    esp_privilege_umode_domain_handle_t domain = NULL;
    TEST_ESP_OK(test_domain_load_app(app_traps_elf_start, app_traps_elf_end - app_traps_elf_start, &domain));
    return domain;
}

/* Loads the program with the mark page mapped at MARK_VA */
static esp_privilege_umode_domain_handle_t load_marking_app(void)
{
    const test_region_t mark = { MARK_VA, s_mark_page, sizeof(s_mark_page),
                                 ESP_PRIVILEGE_UMODE_DOMAIN_READ | ESP_PRIVILEGE_UMODE_DOMAIN_WRITE
                               };
    esp_privilege_umode_domain_handle_t domain = NULL;
    TEST_ESP_OK(test_domain_load_app_with(app_traps_elf_start, app_traps_elf_end - app_traps_elf_start, 0, &mark, 1,
                                          &domain));
    return domain;
}

/* Loads the program, starts a run with the selector on the core, and waits until the program wrote the mark at MARK_VA,
 * so that the run is in progress */
static void start_marked_run(test_runner_t *runner, BaseType_t core, uint32_t selector)
{
    __atomic_store_n(&s_mark_page[0], 0, __ATOMIC_RELEASE);
    *runner = (test_runner_t) {
        .domain = load_marking_app(), .selector = selector, .arg = MARK_VA
    };
    test_runner_start(runner, core);
    for (int i = 0; i < 100 && __atomic_load_n(&s_mark_page[0], __ATOMIC_ACQUIRE) == 0; i++) {
        vTaskDelay(1);
    }
    TEST_ASSERT_NOT_EQUAL(0, __atomic_load_n(&s_mark_page[0], __ATOMIC_ACQUIRE));
}

/* Runs the program once. esp_privilege_umode_domain_run() returns ESP_OK also for a run that ends with a fault. */
static esp_privilege_umode_domain_result_t run_app(esp_privilege_umode_domain_handle_t domain, uint32_t selector,
                                                   uint32_t arg)
{
    esp_privilege_umode_domain_result_t result;
    TEST_ESP_OK(esp_privilege_umode_domain_run(domain, selector, arg, &result));
    return result;
}

/* Runs the program once and returns the value that it returned */
static int32_t run_value(esp_privilege_umode_domain_handle_t domain, uint32_t selector, uint32_t arg)
{
    const esp_privilege_umode_domain_result_t result = run_app(domain, selector, arg);
    TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_RETURN, result.reason);
    return result.value;
}

TEST_CASE("a fault ends the run of a program, which can run again", "[privilege][privilege_umode]")
{
    /* The test checks tval if the expected tval is nonzero */
    static const struct {
        uint32_t selector;
        uint32_t arg;
        uint32_t cause;
        uint32_t tval;
    } faults[] = {
        { APP_TRAPS_LOAD, UNMAPPED_VA, CAUSE_LOAD_PAGE_FAULT, UNMAPPED_VA },
        /* The first segment of the program, at TEST_APP_BASE, is read-only */
        { APP_TRAPS_STORE, TEST_APP_BASE, CAUSE_STORE_PAGE_FAULT, TEST_APP_BASE },
        { APP_TRAPS_JUMP, UNMAPPED_VA, CAUSE_FETCH_PAGE_FAULT, UNMAPPED_VA },
        { APP_TRAPS_STACK_OVERFLOW, 0, CAUSE_STORE_PAGE_FAULT, 0 },
        { APP_TRAPS_MACHINE_CSR, 0, CAUSE_ILLEGAL_INSTRUCTION, 0 },
        { APP_TRAPS_FPU, 0, CAUSE_ILLEGAL_INSTRUCTION, 0 },
        { APP_TRAPS_WFI, 0, CAUSE_ILLEGAL_INSTRUCTION, 0 },
        { APP_TRAPS_CYCLE, 0, CAUSE_ILLEGAL_INSTRUCTION, 0 },
        /* An ECALL with a number other than ESP_PRIVILEGE_ECALL_EXIT */
        { APP_TRAPS_ECALL, 0x7fff, CAUSE_USER_ECALL, 0 },
    };
    esp_privilege_umode_domain_handle_t domain = load_app();
    for (uint32_t i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
        const esp_privilege_umode_domain_result_t result = run_app(domain, faults[i].selector, faults[i].arg);
        TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_FAULT, result.reason);
        TEST_ASSERT_EQUAL(faults[i].cause, result.fault.cause);
        if (faults[i].tval) {
            TEST_ASSERT_EQUAL_HEX32(faults[i].tval, result.fault.tval);
        }
        if (faults[i].selector == APP_TRAPS_JUMP) {
            TEST_ASSERT_EQUAL_HEX32(UNMAPPED_VA, result.fault.pc);
        }
        if (faults[i].selector == APP_TRAPS_STACK_OVERFLOW) {
            /* The faulting store accesses the new frame, which starts at the stack pointer */
            const uint32_t sp = result.fault.regs[2];
            TEST_ASSERT_TRUE(result.fault.tval >= sp && result.fault.tval < sp + 512);
        }
        TEST_ASSERT_EQUAL(i + 1, run_value(domain, APP_TRAPS_RETURN, i));
    }
    TEST_ESP_OK(test_domain_destroy(domain));
    /* Check that the task can still use the FPU after the program faulted on an FPU instruction */
    volatile float value = 1.5f;
    value *= 2.0f;
    TEST_ASSERT_TRUE(value == 3.0f);
}

/* Loads a program of a few instructions into a finalized domain */
static esp_privilege_umode_domain_handle_t load_instructions(const uint32_t *program, size_t size)
{
    esp_privilege_umode_domain_handle_t domain = NULL;
    TEST_ESP_OK(esp_privilege_umode_domain_create(&domain));
    TEST_ESP_OK(test_domain_map(domain, CODE_VA, 4096,
                                ESP_PRIVILEGE_UMODE_DOMAIN_READ | ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE,
                                program, size, 0, NULL));
    TEST_ESP_OK(test_domain_map(domain, STACK_VA, 4096,
                                ESP_PRIVILEGE_UMODE_DOMAIN_READ | ESP_PRIVILEGE_UMODE_DOMAIN_WRITE,
                                NULL, 0, 0, NULL));
    const esp_privilege_umode_domain_entry_t start = { .entry = CODE_VA, .stack = STACK_VA, .stack_size = 4096 };
    TEST_ESP_OK(esp_privilege_umode_domain_finalize(domain, &start));
    return domain;
}

TEST_CASE("the entry function of a program returns without the exit ECALL", "[privilege][privilege_umode]")
{
    /* add a0, a0, a1 and ret */
    static const uint32_t program[] = { 0x00b50533, 0x00008067 };
    esp_privilege_umode_domain_handle_t domain = load_instructions(program, sizeof(program));
    for (uint32_t i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(40 + i, run_value(domain, 40, i));
    }
    TEST_ESP_OK(test_domain_destroy(domain));
}

TEST_CASE("a program that runs past the end of the highest page raises a fault", "[privilege][privilege_umode]")
{
    /* The highest page that can be mapped holds only nop instructions, so the program runs past the end of the page */
    const uint32_t code_va = ESP_PRIVILEGE_UMODE_DOMAIN_ADDRESS_LIMIT - ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE;
    uint32_t *nops = malloc(ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE);
    TEST_ASSERT_NOT_NULL(nops);
    for (size_t i = 0; i < ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE / sizeof(uint32_t); i++) {
        nops[i] = 0x00000013;
    }
    esp_privilege_umode_domain_handle_t domain = NULL;
    TEST_ESP_OK(esp_privilege_umode_domain_create(&domain));
    TEST_ESP_OK(test_domain_map(domain, code_va, ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE,
                                ESP_PRIVILEGE_UMODE_DOMAIN_READ | ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE,
                                nops, ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE, 0, NULL));
    free(nops);
    TEST_ESP_OK(test_domain_map(domain, STACK_VA, 4096,
                                ESP_PRIVILEGE_UMODE_DOMAIN_READ | ESP_PRIVILEGE_UMODE_DOMAIN_WRITE,
                                NULL, 0, 0, NULL));
    const esp_privilege_umode_domain_entry_t start = { .entry = code_va, .stack = STACK_VA, .stack_size = 4096 };
    TEST_ESP_OK(esp_privilege_umode_domain_finalize(domain, &start));
    const esp_privilege_umode_domain_result_t result = run_app(domain, 0, 0);
    TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_FAULT, result.reason);
    TEST_ASSERT_EQUAL(CAUSE_FETCH_PAGE_FAULT, result.fault.cause);
    TEST_ASSERT_EQUAL_HEX32(ESP_PRIVILEGE_UMODE_DOMAIN_ADDRESS_LIMIT, result.fault.pc);
    TEST_ESP_OK(test_domain_destroy(domain));
}

TEST_CASE("a program starts with zero in gp and tp", "[privilege][privilege_umode]")
{
    /* or a0, gp, tp and ret */
    static const uint32_t program[] = { 0x0041e533, 0x00008067 };
    esp_privilege_umode_domain_handle_t domain = load_instructions(program, sizeof(program));
    TEST_ASSERT_EQUAL_HEX32(0, run_value(domain, 1, 1));
    TEST_ESP_OK(test_domain_destroy(domain));
}

TEST_CASE("a fault reports the registers of a program", "[privilege][privilege_umode]")
{
    /* add a0, a0, a1 and unimp */
    static const uint32_t program[] = { 0x00b50533, 0xc0001073 };
    esp_privilege_umode_domain_handle_t domain = load_instructions(program, sizeof(program));
    const esp_privilege_umode_domain_result_t result = run_app(domain, 40, 2);
    TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_FAULT, result.reason);
    TEST_ASSERT_EQUAL(CAUSE_ILLEGAL_INSTRUCTION, result.fault.cause);
    TEST_ASSERT_EQUAL_HEX32(CODE_VA + 4, result.fault.pc);
    TEST_ASSERT_EQUAL_HEX32(0, result.fault.regs[0]);
    TEST_ASSERT_EQUAL_HEX32(STACK_VA + 4096, result.fault.regs[2]);
    TEST_ASSERT_EQUAL(42, result.fault.regs[10]);
    TEST_ASSERT_EQUAL(2, result.fault.regs[11]);
    TEST_ESP_OK(test_domain_destroy(domain));
}

TEST_CASE("programs keep their registers while they are preempted, stalled and moved between cores",
          "[privilege][privilege_umode]")
{
    /* Programs of the same priority share a core in time slices. The scheduler can move the unpinned programs between
     * cores. */
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    /* The programs run on the other core, so that the IPC ISR interrupts U-mode code */
    TEST_ASSERT_NOT_EQUAL(CONFIG_FREERTOS_NUMBER_OF_CORES - 1, xPortGetCoreID());
#endif /* CONFIG_FREERTOS_NUMBER_OF_CORES > 1 */
    static test_runner_t runners[4];
    for (uint32_t i = 0; i < 4; i++) {
        runners[i] = (test_runner_t) {
            .domain = load_app(), .selector = APP_TRAPS_SUM, .arg = i * 0x01010101u,
        };
        test_runner_start(&runners[i], (i % 2) ? CONFIG_FREERTOS_NUMBER_OF_CORES - 1 : tskNO_AFFINITY);
    }
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    for (int i = 0; i < 100; i++) {
        esp_ipc_isr_stall_other_cpu();
        esp_ipc_isr_release_other_cpu();
    }
    /* Check that the last program is still in progress after the stalls */
    TEST_ASSERT_EQUAL(0, uxSemaphoreGetCount(runners[3].done));
#endif /* CONFIG_FREERTOS_NUMBER_OF_CORES > 1 */
    for (uint32_t i = 0; i < 4; i++) {
        test_runner_wait(&runners[i]);
        TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_RETURN, runners[i].result.reason);
        TEST_ASSERT_EQUAL_HEX32(app_traps_sum(runners[i].arg), runners[i].result.value);
        TEST_ESP_OK(test_domain_destroy(runners[i].domain));
    }
}

TEST_CASE("a program cannot change the CSRs of M-mode code", "[privilege][privilege_umode]")
{
    esp_privilege_umode_domain_handle_t domain = load_app();
    /* The program writes its own jvt, and M-mode code keeps a zero jvt */
    TEST_ASSERT_EQUAL(0, run_value(domain, APP_TRAPS_WRITE_JVT, 0x5a));
    TEST_ASSERT_EQUAL_HEX32(0, RV_READ_CSR(JVT_CSR));
    /* Check that a write to mie or mintthresh ends the run with an illegal instruction exception and that both CSRs
     * keep the M-mode values */
    const uint32_t mie = RV_READ_CSR(mie);
    const uint32_t mintthresh = RV_READ_CSR(MINTTHRESH_CSR);
    static const uint32_t masks[] = { APP_TRAPS_WRITE_MIE, APP_TRAPS_CRITICAL_SECTION };
    for (uint32_t i = 0; i < sizeof(masks) / sizeof(masks[0]); i++) {
        const esp_privilege_umode_domain_result_t result = run_app(domain, masks[i], 0);
        TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_FAULT, result.reason);
        TEST_ASSERT_EQUAL(CAUSE_ILLEGAL_INSTRUCTION, result.fault.cause);
    }
    TEST_ASSERT_EQUAL_HEX32(mie, RV_READ_CSR(mie));
    TEST_ASSERT_EQUAL_HEX32(mintthresh, RV_READ_CSR(MINTTHRESH_CSR));
    TEST_ESP_OK(test_domain_destroy(domain));
}

TEST_CASE("another task stops a running program", "[privilege][privilege_umode]")
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_privilege_umode_domain_stop(NULL, 0));
    /* On the core of the test task, the program runs while the test task waits for the end of the run. On another
     * core, the next interrupt of the core ends the run. The second pass runs the program at the highest priority. */
    for (int i = 0; i < 2 * CONFIG_FREERTOS_NUMBER_OF_CORES; i++) {
        static test_runner_t runner;
        start_marked_run(&runner, i % CONFIG_FREERTOS_NUMBER_OF_CORES, APP_TRAPS_MARK_SPIN);
        if (i >= CONFIG_FREERTOS_NUMBER_OF_CORES) {
            /* On the core of the test task, the test task and the program share the core in time slices */
            vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1);
            vTaskPrioritySet(runner.task, configMAX_PRIORITIES - 1);
        }
        const esp_err_t err = esp_privilege_umode_domain_stop(runner.domain, pdMS_TO_TICKS(5000));
        /* Restore the priority before the checks, because a failed check ends the test case */
        vTaskPrioritySet(NULL, TEST_MAIN_TASK_PRIO);
        test_runner_wait(&runner);
        TEST_ESP_OK(err);
        TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP, runner.result.reason);
        TEST_ESP_OK(test_domain_destroy(runner.domain));
    }
}

TEST_CASE("a run of a stopped domain reports the stop", "[privilege][privilege_umode]")
{
    /* A stop before the first run, and a stop between two runs */
    for (int i = 0; i < 2; i++) {
        esp_privilege_umode_domain_handle_t domain = load_app();
        if (i == 1) {
            TEST_ASSERT_EQUAL(1, run_value(domain, APP_TRAPS_RETURN, 0));
            TEST_ASSERT_EQUAL(2, run_value(domain, APP_TRAPS_RETURN, 1));
        }
        TEST_ESP_OK(esp_privilege_umode_domain_stop(domain, i == 1 ? portMAX_DELAY : 0));
        for (int run = 0; run < 2; run++) {
            const esp_privilege_umode_domain_result_t result = run_app(domain, APP_TRAPS_RETURN, 0);
            TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP, result.reason);
            TEST_ASSERT_EQUAL(0, result.value);
        }
        TEST_ESP_OK(test_domain_destroy(domain));
    }
}

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
TEST_CASE("a stop at the start of a run ends the run", "[privilege][privilege_umode]")
{
    for (uint32_t i = 0; i < 512; i++) {
        static test_runner_t runner;
        runner = (test_runner_t) {
            .domain = load_marking_app(), .selector = APP_TRAPS_MARK_SPIN, .arg = MARK_VA
        };
        test_runner_start(&runner, !xPortGetCoreID());
        /* Wait in a loop until the task on the other core is about to start the run */
        const TickType_t begin = xTaskGetTickCount();
        while (!__atomic_load_n(&runner.started, __ATOMIC_ACQUIRE) && xTaskGetTickCount() - begin < 100) {
        }
        /* A delay of 0 to 2044 CPU cycles moves the stop across the start of the run */
        const uint32_t cycles = esp_cpu_get_cycle_count();
        while (esp_cpu_get_cycle_count() - cycles < 4 * i) {
        }
        test_runner_stop(&runner);
        TEST_ESP_OK(test_domain_destroy(runner.domain));
    }
}
#endif /* CONFIG_FREERTOS_NUMBER_OF_CORES > 1 */

/* Task that stops a domain and waits for the end of the run */
typedef struct {
    esp_privilege_umode_domain_handle_t domain; /*!< Domain to stop */
    esp_err_t err;                              /*!< Return value of the stop */
    SemaphoreHandle_t done;                     /*!< Given when the stop returned */
} waiting_stop_t;

static void waiting_stop_task(void *arg)
{
    waiting_stop_t *stop = arg;
    stop->err = esp_privilege_umode_domain_stop(stop->domain, portMAX_DELAY);
    xSemaphoreGive(stop->done);
    vTaskSuspend(NULL);
}

/* Waits up to 100 ticks until the task has the state */
static bool wait_task_state(TaskHandle_t task, eTaskState state)
{
    for (int i = 0; i < 100 && eTaskGetState(task) != state; i++) {
        vTaskDelay(1);
    }
    return eTaskGetState(task) == state;
}

/* Starts a run on the last core and suspends its task, so that the run cannot end until the task resumes */
static void start_suspended_run(test_runner_t *runner)
{
    start_marked_run(runner, CONFIG_FREERTOS_NUMBER_OF_CORES - 1, APP_TRAPS_MARK_SPIN);
    vTaskSuspend(runner->task);
    /* Wait until the other core switched away from the task, because vTaskResume() ignores a task that still runs */
    TEST_ASSERT_TRUE(wait_task_state(runner->task, eSuspended));
}

TEST_CASE("a destroy and a second run are refused while a run is in progress", "[privilege][privilege_umode]")
{
    static test_runner_t runner;
    start_marked_run(&runner, CONFIG_FREERTOS_NUMBER_OF_CORES - 1, APP_TRAPS_MARK_SPIN);
    esp_privilege_umode_domain_result_t result;
    const esp_err_t destroy = esp_privilege_umode_domain_destroy(runner.domain);
    const esp_err_t run = esp_privilege_umode_domain_run(runner.domain, APP_TRAPS_RETURN, 0, &result);
    test_runner_stop(&runner);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, destroy);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, run);
    TEST_ESP_OK(test_domain_destroy(runner.domain));
}

TEST_CASE("a stop that times out stays requested", "[privilege][privilege_umode]")
{
    static test_runner_t runner;
    start_suspended_run(&runner);
    const esp_err_t timed_out = esp_privilege_umode_domain_stop(runner.domain, pdMS_TO_TICKS(20));
    /* A second run reports the stop also while the stopped run is still in progress */
    esp_privilege_umode_domain_result_t second;
    const esp_err_t run = esp_privilege_umode_domain_run(runner.domain, APP_TRAPS_RETURN, 0, &second);
    /* No other stop follows, so the stop that timed out ends the run */
    vTaskResume(runner.task);
    test_runner_wait(&runner);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, timed_out);
    TEST_ESP_OK(run);
    TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP, second.reason);
    TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP, runner.result.reason);
    TEST_ESP_OK(test_domain_destroy(runner.domain));
}

TEST_CASE("several stops wait for the end of one run", "[privilege][privilege_umode]")
{
    static test_runner_t runner;
    start_suspended_run(&runner);
    static waiting_stop_t stops[2];
    TaskHandle_t tasks[2];
    bool waiting = true;
    for (int i = 0; i < 2; i++) {
        stops[i] = (waiting_stop_t) {
            .domain = runner.domain, .done = xSemaphoreCreateBinary()
        };
        TEST_ASSERT_NOT_NULL(stops[i].done);
        TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(waiting_stop_task, "stop", 4096, &stops[i],
                                                          TEST_MAIN_TASK_PRIO + 1, &tasks[i],
                                                          i % CONFIG_FREERTOS_NUMBER_OF_CORES));
        waiting = wait_task_state(tasks[i], eBlocked) && uxSemaphoreGetCount(stops[i].done) == 0 && waiting;
    }
    vTaskResume(runner.task);
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(stops[i].done, pdMS_TO_TICKS(1000)));
        vTaskDelete(tasks[i]);
        vSemaphoreDelete(stops[i].done);
        TEST_ESP_OK(stops[i].err);
    }
    test_runner_wait(&runner);
    TEST_ASSERT_TRUE(waiting);
    TEST_ASSERT_EQUAL(ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP, runner.result.reason);
    TEST_ESP_OK(test_domain_destroy(runner.domain));
}

TEST_CASE("a stop ends a program that masks interrupts", "[privilege][privilege_umode]")
{
    /* The program runs on the core of the test task. The test task wakes up from its waits only if interrupts preempt
     * the program. */
    static test_runner_t runner;
    start_marked_run(&runner, xPortGetCoreID(), APP_TRAPS_MASK_INTERRUPTS);
    test_runner_stop(&runner);
    TEST_ESP_OK(test_domain_destroy(runner.domain));
}
