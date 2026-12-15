/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include <math.h>
#include <string.h>
#include <inttypes.h>
#include <stdio.h>
#include "soc/soc_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "unity.h"
#include "unity_test_runner.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "test_utils.h"

/* PIE instructions set is currently only supported in GCC compiler */
#if SOC_CPU_HAS_PIE

/**
 * @brief Performs the signed sum of two 4-word vectors using the PIE.
 *
 * @param a First vector
 * @param b Second vector
 * @param dst Destination to store the sum
 */
void pie_vector_signed_add(const int32_t a[4], const int32_t b[4], int32_t dst[4]);

/**
 * @brief Performs a XOR operation on two 4-word vectors using the PIE.
 *
 * @param a First vector
 * @param b Second vector
 * @param dst Destination to store the result
 */
void pie_vector_xor(const int32_t a[4], const int32_t b[4], int32_t dst[4]);

/**
 * @brief Loads the eight Q registers (q0..q7) from the given buffer.
 *
 * @param src 16-byte aligned buffer of 32 words
 */
void pie_load_q_regs(const uint32_t src[32]);

/**
 * @brief Stores the eight Q registers (q0..q7) into the given buffer.
 *
 * @param dst 16-byte aligned buffer of 32 words
 */
void pie_store_q_regs(uint32_t dst[32]);

#if CONFIG_IDF_TARGET_ESP32S31
#define TEST_PIE_CORE   1   // Only core 1 has the PIE on the ESP32-S31
#else
#define TEST_PIE_CORE   0
#endif

/**
 * @brief Writes the PIE CFG register.
 *
 * @param cfg New CFG value
 */
void pie_set_cfg(uint32_t cfg);

/**
 * @brief Reads the PIE CFG register.
 *
 * @return CFG value
 */
uint32_t pie_get_cfg(void);

/* ------------------------------------------------------------------------------------------------------------------ */

typedef struct {
    int32_t cst;
    TaskHandle_t main;
    SemaphoreHandle_t sem;
} pie_params_t;

/*
Test PIE usage from a task context

Purpose:
    - Test that the PIE can be used from a task context
    - Test that PIE context is properly saved and restored
    - Test that PIE context is cleaned up on task deletion by running multiple iterations
Procedure:
    - Create TEST_PINNED_NUM_TASKS tasks pinned to each core
    - Start each task
    - Each task updates a float variable and then blocks (to allow other tasks to run thus forcing the a PIE context
      save and restore).
    - Delete each task
    - Repeat test for TEST_PINNED_NUM_ITERS iterations
Expected:
    - Correct float value calculated by each task
    - Each task cleans up its PIE context on deletion
*/

#define TEST_PINNED_NUM_TASKS       3
#define TEST_PINNED_NUM_ITERS       5

static void pinned_task(void *arg)
{
    pie_params_t *param = (pie_params_t*) arg;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    int32_t constant = 42 * param->cst;
    int32_t a[4] = { constant, constant, constant, constant };
    int32_t b[4] = { 10, 20, 30, 40 };
    int32_t dst[4] = { 0 };

    pie_vector_signed_add(a, b, dst);

    for (int i = 0; i < sizeof(a) / sizeof(uint32_t); i++) {
        TEST_ASSERT_EQUAL(dst[i], a[i] + b[i]);
    }

    // Indicate done and wait to be deleted
    xSemaphoreGive((SemaphoreHandle_t)param->sem);
    vTaskSuspend(NULL);
}

TEST_CASE("PIE: Usage in task", "[freertos]")
{
    SemaphoreHandle_t done_sem = xSemaphoreCreateCounting(CONFIG_FREERTOS_NUMBER_OF_CORES * TEST_PINNED_NUM_TASKS, 0);
    TEST_ASSERT_NOT_EQUAL(NULL, done_sem);

    for (int iter = 0; iter < TEST_PINNED_NUM_ITERS; iter++) {
        TaskHandle_t task_handles[CONFIG_FREERTOS_NUMBER_OF_CORES][TEST_PINNED_NUM_TASKS];
        pie_params_t params[CONFIG_FREERTOS_NUMBER_OF_CORES][TEST_PINNED_NUM_TASKS];

        // Create test tasks for each core
        for (int i = 0; i < CONFIG_FREERTOS_NUMBER_OF_CORES; i++) {
            for (int j = 0; j < TEST_PINNED_NUM_TASKS; j++) {
                params[i][j] = (pie_params_t) {
                    .cst = i + j + 1,
                    .sem = done_sem,
                };
                TEST_ASSERT_EQUAL(pdTRUE, xTaskCreatePinnedToCore(pinned_task, "task", 4096, (void *) &params[i][j], UNITY_FREERTOS_PRIORITY + 1, &task_handles[i][j], i));
            }
        }

        // Start the created tasks
        for (int i = 0; i < CONFIG_FREERTOS_NUMBER_OF_CORES; i++) {
            for (int j = 0; j < TEST_PINNED_NUM_TASKS; j++) {
                xTaskNotifyGive(task_handles[i][j]);
            }
        }

        // Wait for the tasks to complete
        for (int i = 0; i < CONFIG_FREERTOS_NUMBER_OF_CORES * TEST_PINNED_NUM_TASKS; i++) {
            xSemaphoreTake(done_sem, portMAX_DELAY);
        }

        // Delete the tasks
        for (int i = 0; i < CONFIG_FREERTOS_NUMBER_OF_CORES; i++) {
            for (int j = 0; j < TEST_PINNED_NUM_TASKS; j++) {
                vTaskDelete(task_handles[i][j]);
            }
        }

        vTaskDelay(10); // Short delay to allow idle task to be free task memory and FPU contexts
    }

    vSemaphoreDelete(done_sem);
}

/* ------------------------------------------------------------------------------------------------------------------ */

/*
Test PIE usage will pin an unpinned task

Purpose:
    - Test that unpinned tasks are automatically pinned to the current core on the task's first use of the PIE
    - Test that PIE context is cleaned up on task deletion by running multiple iterations
Procedure:
    - Create an unpinned task
    - Task disables scheduling/preemption to ensure that it does not switch cores
    - Task uses the PIE
    - Task checks its core affinity after PIE usage
    - Task deletes itself
    - Repeat test for TEST_UNPINNED_NUM_ITERS iterations
Expected:
    - Task remains unpinned until its first usage of the PIE
    - The task becomes pinned to the current core after first use of the PIE
    - Each task cleans up its PIE context on deletion
*/

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1

#define TEST_UNPINNED_NUM_ITERS     5

static void check_core_affinity(void)
{
#if CONFIG_IDF_TARGET_ESP32S31
    /* On the ESP32-S31, only core 1 has PIE support, so all tasks should be pinned to core 1 */
    BaseType_t core_num = 1;
#else
    BaseType_t core_num = xTaskGetCoreID(NULL);
#endif

    TEST_ASSERT_EQUAL(core_num, xTaskGetCoreID(NULL));
}

static void unpinned_task(void *arg)
{
    // Check that the task is unpinned
#if !CONFIG_FREERTOS_UNICORE
    TEST_ASSERT_EQUAL(tskNO_AFFINITY, xTaskGetCoreID(NULL));
#endif // !CONFIG_FREERTOS_UNICORE

    int32_t a[4] = { 0, 1, 2, 3};
    int32_t b[4] = { 111, 222, 333, 444 };
    int32_t dst[4] = { 0 };

    pie_vector_signed_add(a, b, dst);

    for (int i = 0; i < sizeof(a) / sizeof(uint32_t); i++) {
        TEST_ASSERT_EQUAL(dst[i], a[i] + b[i]);
    }

#if !CONFIG_FREERTOS_UNICORE
    check_core_affinity();
#endif // !CONFIG_FREERTOS_UNICORE

    // Indicate done and self delete
    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskDelete(NULL);
}

TEST_CASE("PIE: Usage in unpinned task", "[freertos]")
{
    TaskHandle_t unity_task_handle = xTaskGetCurrentTaskHandle();
    for (int iter = 0; iter < TEST_UNPINNED_NUM_ITERS; iter++) {
        // Create unpinned task
        xTaskCreate(unpinned_task, "unpin", 4096, (void *)unity_task_handle, UNITY_FREERTOS_PRIORITY + 1, NULL);
        // Wait for task to complete
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(10); // Short delay to allow task memory to be freed
    }
}

/**
 * @brief Function performing some simple calculation using the PIE coprocessor.
 *        The goal is to be preempted by a task that also uses the PIE on the same core.
 */
static void pie_calculation(void* arg)
{
    pie_params_t* p = (pie_params_t*) arg;
    const int32_t cst = p->cst;
    int32_t a[4] = { cst, cst, cst, cst };
    int32_t dst[4] = { 0 };

    for (int i = 0; i < 10; i++) {
        pie_vector_signed_add(a, dst, dst);

        /* Give some time to the other to interrupt us before checking `f` value */
        esp_rom_delay_us(1000);

        /* Using TEST_ASSERT_TRUE triggers a stack overflow, make sure the sign is still correct */
        assert((dst[0] < 0 && cst < 0) || (dst[0] > 0 && cst > 0));

        /* Give the hand back to FreeRTOS to avoid any watchdog error */
        vTaskDelay(2);
    }

    /* Make sure the result is correct */
    assert((dst[0] * cst == 10));

    xTaskNotifyGive(p->main);
    vTaskDelete(NULL);
}

TEST_CASE("PIE: Unsolicited context switch between tasks using the PIE", "[freertos]")
{
    /* Create two tasks that are on the same core and use the same FPU */
    TaskHandle_t unity_task_handle = xTaskGetCurrentTaskHandle();
    TaskHandle_t tasks[2];
    pie_params_t params[2] = {
        { .cst =  1, .main = unity_task_handle },
        { .cst = -1, .main = unity_task_handle },
    };

    xTaskCreatePinnedToCore(pie_calculation, "Task1", 2048, params + 0, UNITY_FREERTOS_PRIORITY + 1, &tasks[0], 1);
    xTaskCreatePinnedToCore(pie_calculation, "Task2", 2048, params + 1, UNITY_FREERTOS_PRIORITY + 1, &tasks[1], 1);

    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

#if CONFIG_IDF_TARGET_ESP32S31

static void core0_fpu_pie(void *arg)
{
    /* Use the FPU in this task and make sure we are pinned to core 0 */
    float f = 1.0f;
    for (int i = 0; i < 10; i++) {
        f = f * 2.0f;
    }
    TEST_ASSERT_EQUAL(1024.0f, f);

    /* Check that the task is pinned to core 0 */
    TEST_ASSERT_EQUAL(0, xTaskGetCoreID(NULL));

    /* Use the PIE in this task and make sure we are migrated to core 1 */
    int32_t a[4] = { 0, 1, 2, 3};
    int32_t b[4] = { 111, 222, 333, 444 };
    int32_t dst[4] = { 0 };

    pie_vector_signed_add(a, b, dst);

    TEST_ASSERT_EQUAL(1, xTaskGetCoreID(NULL));

    for (int i = 0; i < sizeof(a) / sizeof(uint32_t); i++) {
        TEST_ASSERT_EQUAL(dst[i], (a[i] + b[i]));
    }

    /* Try to use the FPU again on the new core */
    f = f * 2.0f;
    TEST_ASSERT_EQUAL(2048.0f, f);

    /* Indicate done and self delete */
    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskDelete(NULL);
}

TEST_CASE("PIE: Usage in a task that owns the FPU on core 0", "[freertos]")
{
    /* Make sure that a task that owns the FPU on core 0 can be migrated to core 1 when using the PIE */
    TaskHandle_t unity_task_handle = xTaskGetCurrentTaskHandle();
    xTaskCreatePinnedToCore(core0_fpu_pie, "core0_fpu_pie", 4096,
                            (void*) unity_task_handle, UNITY_FREERTOS_PRIORITY + 1, NULL, 0);
    // Wait for task to complete
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDelay(10); // Short delay to allow task memory to be freed
}

#define PIE_INSTR_COUNT 2

static void core0_pie_instr_task(void *arg)
{
    pie_params_t *param = (pie_params_t*) arg;

    switch (param->cst) {
    case 0: {
        int32_t a = 1;
        int32_t b = 2;
        int32_t dst = 0;

        /* Opcode of type 0b0110011 */
        __asm__ volatile("esp.addx2 %0, %1, %2" : "=r"(dst) : "r"(a), "r"(b));
        break;
    }
    case 1: {
        int32_t a[4] = { 0xffffff, 0xaaaaaaaa, 0x11111111, 0xffffffff };
        int32_t b[4] = { 0x11111111, 0xaaaaaaaa, 0xffffff, 0xffffffff };
        int32_t dst[4] = { 0 };
        /* Opcode of type 0bxx11x11 (x: don't care) */
        pie_vector_xor(a, b, dst);
        break;
    }
    }
    /* Indicate done and wait for deletion */
    xTaskNotifyGive(param->main);
    vTaskDelay(portMAX_DELAY);
}

/**
 * @brief On the ESP32-S3, core 0 does not natively parse PIE instructions due to a hardware quirk.
 * As such, the EXT_ILL CSR will not have the PIE bit set when a PIE instruction executes on core 0.
 * To handle this, instruction parsing is performed in software. This test case ensures that the software
 * parser correctly recognizes PIE instructions.
 */
TEST_CASE("PIE: Core 0 parses PIE instructions properly", "[freertos]")
{
    TaskHandle_t task_handle;
    pie_params_t param = { 0 };
    param.main = xTaskGetCurrentTaskHandle();

    /* Create tasks that will run on core 0 only. Each of them will execute one PIE instruction.
     * If they don't crash, it's a success.*/
    for (int i = 0; i < PIE_INSTR_COUNT; i++) {
        param.cst = i;
        xTaskCreatePinnedToCore(core0_pie_instr_task, "Core0PIE", 2048, &param, UNITY_FREERTOS_PRIORITY + 1, &task_handle, 0);
        /* Wait for the task to complete */
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        /* Delete the task and start again */
        vTaskDelete(task_handle);
    }
}
#endif /* CONFIG_IDF_TARGET_ESP32S31 */

#endif /* CONFIG_FREERTOS_NUMBER_OF_CORES > 1 */

#if CONFIG_SPIRAM && CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM

/*
Test PIE context switch with the task stacks in PSRAM

Purpose:
    - Test that the PIE context of a task whose stack is in PSRAM is properly saved and restored. The coprocessor
      save area is carved from the task's stack, so the kernel saves and restores the PIE registers to and from
      PSRAM. The test verifies q0..q7.
Procedure:
    - Create two tasks with their stacks in PSRAM, pinned to the same core
    - The tasks take turns: each loads a unique pattern into q0..q7, then blocks while the other task uses the PIE,
      which forces the kernel to save the first task's Q registers into its save area in PSRAM
    - When a task resumes, it reads q0..q7 back and compares them to the pattern it loaded
Expected:
    - The Q registers of each task survive every context switch
*/

#define TEST_PSRAM_STACK_NUM_ITERS      20

typedef struct {
    uint32_t id;
    TaskHandle_t main;
    TaskHandle_t other;
    bool stack_in_psram;
    /* Q registers of the last iteration, or of the first mismatch. Checked by the main task since asserts must not
     * fail in a helper task */
    bool mismatch;
    uint32_t expected[32];
    uint32_t actual[32];
} pie_psram_params_t;

static void pie_psram_stack_task(void *arg)
{
    pie_psram_params_t *param = (pie_psram_params_t *) arg;
    uint32_t expected[32] __attribute__((aligned(16))) = { 0 };
    uint32_t actual[32] __attribute__((aligned(16)));

    // The PIE save area is carved from the same stack as these locals
    param->stack_in_psram = esp_ptr_external_ram(expected);

    for (int iter = 0; iter < TEST_PSRAM_STACK_NUM_ITERS; iter++) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (int i = 0; i < 32; i++) {
            expected[i] = (param->id << 24) | (iter << 8) | i;
        }
        pie_load_q_regs(expected);

        // The other task uses the PIE now, so the kernel saves our Q registers to our stack in PSRAM
        xTaskNotifyGive(param->other);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        pie_store_q_regs(actual);
        if (!param->mismatch) {
            memcpy(param->expected, expected, sizeof(expected));
            memcpy(param->actual, actual, sizeof(actual));
            param->mismatch = (memcmp(expected, actual, sizeof(expected)) != 0);
        }
        xTaskNotifyGive(param->other);
    }

    xTaskNotifyGive(param->main);
    vTaskSuspend(NULL);
}

TEST_CASE("PIE: Context switch between tasks with stacks in PSRAM", "[freertos]")
{
    pie_psram_params_t params[2] = {
        { .id = 1, .main = xTaskGetCurrentTaskHandle() },
        { .id = 2, .main = xTaskGetCurrentTaskHandle() },
    };
    TaskHandle_t tasks[2];

    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCoreWithCaps(pie_psram_stack_task, "pie_psram", 4096, &params[i],
                                                                  UNITY_FREERTOS_PRIORITY + 1, &tasks[i], TEST_PIE_CORE,
                                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    params[0].other = tasks[1];
    params[1].other = tasks[0];

    // Start the first task, the tasks then take turns
    xTaskNotifyGive(tasks[0]);
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_NOT_EQUAL(0, ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(5000)));
    }

    for (int i = 0; i < 2; i++) {
        vTaskDeleteWithCaps(tasks[i]);
        TEST_ASSERT_TRUE(params[i].stack_in_psram);
        TEST_ASSERT_EQUAL_HEX32_ARRAY(params[i].expected, params[i].actual, 32);
    }
}

#endif /* CONFIG_SPIRAM && CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM */

/*
Test that a task using the PIE aborts if its stack is not in SIMD-capable memory

Purpose:
    - The PIE data accesses fault or silently access the wrong words on memories such as RTC RAM and SPM. The kernel
      saves the PIE context on the task's stack, so a task using the PIE must have a SIMD-capable stack.
Procedure:
    - Create a task with its stack in RTC RAM or SPM. The task uses PIE instructions on buffers in internal RAM, so
      only the stack is in the memory under test
Expected:
    - The task aborts on its first PIE instruction
*/

static void check_pie_panic_reset(void)
{
    TEST_ASSERT_EQUAL(ESP_RST_PANIC, esp_reset_reason());
}

static int32_t s_non_simd_a[4] __attribute__((aligned(16))) = { 0, 1, 2, 3 };
static int32_t s_non_simd_b[4] __attribute__((aligned(16))) = { 1, 2, 3, 4 };
static int32_t s_non_simd_dst[4] __attribute__((aligned(16)));

static void pie_non_simd_stack_task(void *arg)
{
    pie_vector_signed_add(s_non_simd_a, s_non_simd_b, s_non_simd_dst);
    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskSuspend(NULL);
}

static void pie_task_with_stack_in(uint32_t caps)
{
    static StaticTask_t tcb;
    const uint32_t stack_size = 2048;
    StackType_t *stack = heap_caps_aligned_alloc(16, stack_size, caps);
    TEST_ASSERT_NOT_NULL(stack);
    TEST_ASSERT_NOT_NULL(xTaskCreateStaticPinnedToCore(pie_non_simd_stack_task, "pie_stack", stack_size,
                                                       xTaskGetCurrentTaskHandle(), UNITY_FREERTOS_PRIORITY + 1,
                                                       stack, &tcb, TEST_PIE_CORE));
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    TEST_FAIL_MESSAGE("task with a non SIMD-capable stack used PIE without rebooting");
}

#if CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP
static void pie_task_with_stack_in_rtc_ram(void)
{
    pie_task_with_stack_in(MALLOC_CAP_RTCRAM);
}

TEST_CASE_MULTIPLE_STAGES("PIE: Task with stack in RTC RAM aborts on PIE use",
                          "[freertos][reset=SW_CPU_RESET]",
                          pie_task_with_stack_in_rtc_ram,
                          check_pie_panic_reset);
#endif /* CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP */

#if SOC_MEM_SPM_SUPPORTED
static void pie_task_with_stack_in_spm(void)
{
    pie_task_with_stack_in(MALLOC_CAP_SPM);
}

TEST_CASE_MULTIPLE_STAGES("PIE: Task with stack in SPM aborts on PIE use",
                          "[freertos][reset=SW_CPU_RESET]",
                          pie_task_with_stack_in_spm,
                          check_pie_panic_reset);
#endif /* SOC_MEM_SPM_SUPPORTED */

/*
Test that the PIE CFG register is part of the task context

Purpose:
    - Test that the writable fields of CFG (MIS_ST, MIS_LD, VXRM, VXSAT_EN) are saved and restored on a PIE context
      switch, so that one task changing them (e.g. clearing the hardware misaligned access bits) does not affect
      another task using the PIE on the same core
Procedure:
    - Create two tasks pinned to the same core, each with its own CFG value
    - The tasks take turns: each writes its CFG value, then blocks while the other task writes its own value, which
      forces the kernel to save the first task's PIE context
    - When a task resumes, it reads CFG back and compares the writable fields to the value it wrote
Expected:
    - The CFG of each task survives every context switch
*/

#define TEST_PIE_CFG_NUM_ITERS      20
#define TEST_PIE_CFG_WRITABLE       0x1f3   /* VXSAT_EN [8], VXRM [7:4], MIS_LD [1], MIS_ST [0] */

typedef struct {
    uint32_t cfg;
    TaskHandle_t main;
    TaskHandle_t other;
    /* CFG of the first mismatch, checked by the main task since asserts must not fail in a helper task */
    bool mismatch;
    uint32_t actual;
} pie_cfg_params_t;

static void pie_cfg_task(void *arg)
{
    pie_cfg_params_t *param = (pie_cfg_params_t *) arg;

    for (int iter = 0; iter < TEST_PIE_CFG_NUM_ITERS; iter++) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        pie_set_cfg(param->cfg);

        // The other task writes its own CFG now, so the kernel saves our PIE context
        xTaskNotifyGive(param->other);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        uint32_t actual = pie_get_cfg() & TEST_PIE_CFG_WRITABLE;
        if (!param->mismatch && actual != param->cfg) {
            param->mismatch = true;
            param->actual = actual;
        }
        xTaskNotifyGive(param->other);
    }

    xTaskNotifyGive(param->main);
    vTaskSuspend(NULL);
}

TEST_CASE("PIE: CFG register is saved and restored on context switch", "[freertos]")
{
    pie_cfg_params_t params[2] = {
        /* hardware misaligned loads and stores, VXRM 6 (half even), saturation tracking */
        { .cfg = 0x163, .main = xTaskGetCurrentTaskHandle() },
        /* force-aligned loads and stores, VXRM 1 (ceiling), no saturation tracking */
        { .cfg = 0x010, .main = xTaskGetCurrentTaskHandle() },
    };
    TaskHandle_t tasks[2];

    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(pie_cfg_task, "pie_cfg", 4096, &params[i],
                                                          UNITY_FREERTOS_PRIORITY + 1, &tasks[i], TEST_PIE_CORE));
    }
    params[0].other = tasks[1];
    params[1].other = tasks[0];

    // Start the first task, the tasks then take turns
    xTaskNotifyGive(tasks[0]);
    bool timed_out = false;
    for (int i = 0; i < 2; i++) {
        if (ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(5000)) == 0) {
            timed_out = true;
        }
    }

    // Clean up before asserting, as the tasks point into this stack frame
    for (int i = 0; i < 2; i++) {
        vTaskDelete(tasks[i]);
    }
    // Let the idle task free the deleted tasks' memory
    vTaskDelay(10);

    TEST_ASSERT_FALSE_MESSAGE(timed_out, "Timed out waiting for the pie_cfg tasks");
    for (int i = 0; i < 2; i++) {
        if (params[i].mismatch) {
            printf("Task %d: CFG 0x%03" PRIx32 " read back as 0x%03" PRIx32 "\n", i, params[i].cfg, params[i].actual);
        }
        TEST_ASSERT_FALSE_MESSAGE(params[i].mismatch, "CFG changed across a context switch");
    }
}

/*
Test that a task using the PIE for the first time starts with CFG at its reset value

Purpose:
    - Test that a new PIE task does not inherit the CFG of the previous PIE owner on the core
Procedure:
    - A writer task sets every writable CFG field, then suspends itself
    - A new task on the same core reads CFG as its first PIE instruction
    - Do this once with the writer still alive (its context gets saved) and once after deleting it (nothing is saved)
Expected:
    - The writable fields read as 0 in both cases
*/

typedef struct {
    TaskHandle_t main;
    uint32_t cfg;
} pie_cfg_first_use_params_t;

static void pie_cfg_writer_task(void *arg)
{
    pie_cfg_first_use_params_t *param = (pie_cfg_first_use_params_t *) arg;

    pie_set_cfg(TEST_PIE_CFG_WRITABLE);
    xTaskNotifyGive(param->main);
    vTaskSuspend(NULL);
}

static void pie_cfg_reader_task(void *arg)
{
    pie_cfg_first_use_params_t *param = (pie_cfg_first_use_params_t *) arg;

    // Must be this task's first PIE instruction
    param->cfg = pie_get_cfg() & TEST_PIE_CFG_WRITABLE;
    xTaskNotifyGive(param->main);
    vTaskSuspend(NULL);
}

TEST_CASE("PIE: CFG register is reset on a task's first PIE use", "[freertos]")
{
    for (int delete_writer = 0; delete_writer < 2; delete_writer++) {
        pie_cfg_first_use_params_t params = {
            .main = xTaskGetCurrentTaskHandle(),
            .cfg = UINT32_MAX,
        };
        TaskHandle_t writer;
        TaskHandle_t reader;

        TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(pie_cfg_writer_task, "pie_cfg_wr", 4096, &params,
                                                          UNITY_FREERTOS_PRIORITY + 1, &writer, TEST_PIE_CORE));
        TEST_ASSERT_NOT_EQUAL(0, ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000)));
        if (delete_writer) {
            vTaskDelete(writer);
        }

        TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(pie_cfg_reader_task, "pie_cfg_rd", 4096, &params,
                                                          UNITY_FREERTOS_PRIORITY + 1, &reader, TEST_PIE_CORE));
        TEST_ASSERT_NOT_EQUAL(0, ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000)));

        vTaskDelete(reader);
        if (!delete_writer) {
            vTaskDelete(writer);
        }
        // Let the idle task free the deleted tasks' memory
        vTaskDelay(10);

        TEST_ASSERT_EQUAL_HEX32_MESSAGE(0, params.cfg, delete_writer ? "Inherited CFG from a deleted task"
                                        : "Inherited CFG from another task");
    }
}

#if CONFIG_FREERTOS_DEBUG_TASK_PIE_BLACKLIST

TEST_CASE("PIE: Blacklist setter and getter", "[freertos]")
{
    BaseType_t before = xTaskGetPieBlacklisted(NULL);
    vTaskSetPieBlacklisted(NULL, pdTRUE);
    BaseType_t set = xTaskGetPieBlacklisted(NULL);
    vTaskSetPieBlacklisted(NULL, pdFALSE);
    BaseType_t cleared = xTaskGetPieBlacklisted(NULL);

    TEST_ASSERT_EQUAL(pdFALSE, before);
    TEST_ASSERT_EQUAL(pdTRUE, set);
    TEST_ASSERT_EQUAL(pdFALSE, cleared);
}

static void pie_after_cleared_blacklist(void *arg)
{
    int32_t a[4] = { 0, 1, 2, 3 };
    int32_t b[4] = { 1, 2, 3, 4 };
    int32_t dst[4] = { 0 };

    vTaskSetPieBlacklisted(NULL, pdTRUE);
    TEST_ASSERT_EQUAL(pdTRUE, xTaskGetPieBlacklisted(NULL));
    vTaskSetPieBlacklisted(NULL, pdFALSE);
    pie_vector_signed_add(a, b, dst);

    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(a[i] + b[i], dst[i]);
    }

    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskDelete(NULL);
}

TEST_CASE("PIE: Cleared blacklist allows PIE use", "[freertos]")
{
    TaskHandle_t unity_task_handle = xTaskGetCurrentTaskHandle();
    TEST_ASSERT_EQUAL(pdTRUE, xTaskCreate(pie_after_cleared_blacklist, "pie_clr", 4096,
                                          (void *)unity_task_handle, UNITY_FREERTOS_PRIORITY + 1, NULL));
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDelay(10);
}

static void pie_blacklist_then_block(void *arg)
{
    vTaskSetPieBlacklisted(NULL, pdTRUE);
    xTaskNotifyGive((TaskHandle_t)arg);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDelete(NULL);
}

static void pie_notify_then_block(void *arg)
{
    xTaskNotifyGive((TaskHandle_t)arg);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDelete(NULL);
}

/*
 * Both helpers block in ulTaskNotifyTake after notifying the parent. The parent
 * never notifies them back, so vTaskDelete(NULL) in the helpers does not run.
 * vTaskDelete() here is what deletes them and runs the blacklist cleanup hook.
 */
TEST_CASE("PIE: Deleted task is removed from blacklist", "[freertos]")
{
    TaskHandle_t unity_task_handle = xTaskGetCurrentTaskHandle();
    TaskHandle_t child = NULL;
    TaskHandle_t child2 = NULL;

    TEST_ASSERT_EQUAL(pdTRUE, xTaskCreate(pie_blacklist_then_block, "pie_del", 4096,
                                          (void *)unity_task_handle, UNITY_FREERTOS_PRIORITY + 1, &child));
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    TEST_ASSERT_EQUAL(pdTRUE, xTaskGetPieBlacklisted(child));
    vTaskDelete(child);
    vTaskDelay(10);
    TEST_ASSERT_EQUAL(pdFALSE, xTaskGetPieBlacklisted(child));

    TEST_ASSERT_EQUAL(pdTRUE, xTaskCreate(pie_notify_then_block, "pie_del2", 4096,
                                          (void *)unity_task_handle, UNITY_FREERTOS_PRIORITY + 1, &child2));
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    TEST_ASSERT_EQUAL(pdFALSE, xTaskGetPieBlacklisted(child2));
    vTaskDelete(child2);
    vTaskDelay(10);
}

static void pie_blacklisted_task_executes_pie(void)
{
    int32_t a[4] = { 0, 1, 2, 3 };
    int32_t b[4] = { 1, 2, 3, 4 };
    int32_t dst[4] = { 0 };

    vTaskSetPieBlacklisted(NULL, pdTRUE);
    pie_vector_signed_add(a, b, dst);
    TEST_FAIL_MESSAGE("blacklisted task executed PIE without rebooting");
}

TEST_CASE_MULTIPLE_STAGES("PIE: Blacklisted task aborts on PIE use",
                          "[freertos][reset=SW_CPU_RESET]",
                          pie_blacklisted_task_executes_pie,
                          check_pie_panic_reset);

static void pie_blacklisted_owner_after_yield(void)
{
    int32_t a[4] = { 0, 1, 2, 3 };
    int32_t b[4] = { 1, 2, 3, 4 };
    int32_t dst[4] = { 0 };

    pie_vector_signed_add(a, b, dst);
    vTaskSetPieBlacklisted(NULL, pdTRUE);
    /* A same-task yield leaves PIE enabled, so the next instruction would not trap.
     * Blocking lets another task run and disables PIE. */
    vTaskDelay(1);
    pie_vector_signed_add(a, b, dst);
    TEST_FAIL_MESSAGE("blacklisted owner used PIE after a switch without rebooting");
}

TEST_CASE_MULTIPLE_STAGES("PIE: Blacklisted owner aborts after yield",
                          "[freertos][reset=SW_CPU_RESET]",
                          pie_blacklisted_owner_after_yield,
                          check_pie_panic_reset);

#endif /* CONFIG_FREERTOS_DEBUG_TASK_PIE_BLACKLIST */

#endif /* SOC_CPU_HAS_PIE */
