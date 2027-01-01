/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 Tests for the interrupt allocator.
*/

#include <stdio.h>
#include "sdkconfig.h"
#include "esp_types.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "unity.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "driver/gptimer.h"
#include "hal/timer_periph.h"
#include "soc/system_intr.h"
#include "soc/soc.h"
#if SOC_GPSPI_SUPPORTED
#include "soc/spi_periph.h"
#include "hal/spi_ll.h"
#endif
#include "hal/gpio_ll.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/gptimer.h"
#if __riscv
#include "esp_cpu.h"
#include "soc/system_reg.h"
#elif __XTENSA__
#include "esp_cpu.h"
#include "soc/dport_reg.h"
#endif

#if SOC_HAS(GPTIMER)
static bool on_timer_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_ctx)
{
    volatile int *count = (volatile int *)user_ctx;
    (*count)++;
    return false;
}

static void timer_test(int flags)
{
    static int count[TIMER_LL_GPTIMERS_TOTAL] = {0};
    gptimer_handle_t gptimers[TIMER_LL_GPTIMERS_TOTAL];
    intr_handle_t inth[TIMER_LL_GPTIMERS_TOTAL];

    gptimer_config_t config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
        .flags.intr_shared = (flags & ESP_INTR_FLAG_SHARED) == ESP_INTR_FLAG_SHARED,
    };
    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        TEST_ESP_OK(gptimer_new_timer(&config, &gptimers[i]));
    }
    gptimer_alarm_config_t alarm_config = {
        .reload_count = 0,
        .alarm_count = 100000,
        .flags.auto_reload_on_alarm = true,
    };
    gptimer_event_callbacks_t cbs = {
        .on_alarm = on_timer_alarm,
    };

    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        TEST_ESP_OK(gptimer_register_event_callbacks(gptimers[i], &cbs, &count[i]));
        alarm_config.alarm_count += 10000 * i;
        TEST_ESP_OK(gptimer_set_alarm_action(gptimers[i], &alarm_config));
        TEST_ESP_OK(gptimer_enable(gptimers[i]));
        TEST_ESP_OK(gptimer_start(gptimers[i]));
        TEST_ESP_OK(gptimer_get_intr_handle(gptimers[i], &inth[i]));
        printf("Interrupts allocated: %d\r\n", esp_intr_get_intno(inth[i]));
    }

    if ((flags & ESP_INTR_FLAG_SHARED)) {
        /* Check that the allocated interrupts are actually shared */
        int intr_num = esp_intr_get_intno(inth[0]);
        for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
            TEST_ASSERT_EQUAL(intr_num, esp_intr_get_intno(inth[i]));
        }
    }

    vTaskDelay(1000 / portTICK_PERIOD_MS);
    printf("Timer values after 1 sec:");
    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        printf(" %d", count[i]);
    }
    printf("\r\n");

    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        TEST_ASSERT_NOT_EQUAL(0, count[i]);
    }

    printf("Disabling timers' interrupt...\r\n");
    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        esp_intr_disable(inth[i]);
        count[i] = 0;
    }

    vTaskDelay(1000 / portTICK_PERIOD_MS);
    printf("Timer values after 1 sec:");
    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        printf(" %d", count[i]);
    }
    printf("\r\n");
    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        TEST_ASSERT_EQUAL(0, count[i]);
    }

    for (int i = 0; i < TIMER_LL_GPTIMERS_TOTAL; i++) {
        TEST_ESP_OK(gptimer_stop(gptimers[i]));
        TEST_ESP_OK(gptimer_disable(gptimers[i]));
        TEST_ESP_OK(gptimer_del_timer(gptimers[i]));
    }
}

TEST_CASE("Intr_alloc test, private ints", "[intr_alloc]")
{
    timer_test(0);
}

TEST_CASE("Intr_alloc test, shared ints", "[intr_alloc]")
{
    timer_test(ESP_INTR_FLAG_SHARED);
}
#endif // SOC_HAS(GPTIMER)

void static test_isr(void*arg)
{
    /* ISR should never be called */
    abort();
}


TEST_CASE("Intr_alloc test, private ints cannot have names", "[intr_alloc]")
{
    intr_handle_t handle_1;

    const char *name = "test_private_interrupt_line";
    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1,
        .handler = test_isr,
        .arg = NULL,
        .bind_by.name = name,
    };

    esp_err_t err = esp_intr_alloc_info(&info, &handle_1);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, err);
}

TEST_CASE("Intr_alloc test, shared interrupts don't affect level", "[intr_alloc]")
{
    intr_handle_t handle_lvl_1;
    intr_handle_t handle_lvl_2;

    /* Allocate an interrupt of level 1 that will be shared with another source */
    esp_err_t err = esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_2_SOURCE,
                                   ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED,
                                   test_isr, NULL, &handle_lvl_1);
    TEST_ESP_OK(err);

    /* Allocate a shared interrupt of a different level */
    err = esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                         ESP_INTR_FLAG_LEVEL2  | ESP_INTR_FLAG_SHARED,
                         test_isr, NULL, &handle_lvl_2);
    TEST_ESP_OK(err);

    /* Make sure the allocated CPU line is NOT the same for both sources */
    const int intlvl1 = esp_intr_get_intno(handle_lvl_1);
    const int intlvl2 = esp_intr_get_intno(handle_lvl_2);
    printf("Level 1 interrupt allocated: %d\n", intlvl1);
    printf("Level 2 interrupt allocated: %d\n", intlvl2);
    TEST_ASSERT(intlvl1 != intlvl2);

    TEST_ESP_OK(esp_intr_free(handle_lvl_1));
    TEST_ESP_OK(esp_intr_free(handle_lvl_2));
}

TEST_CASE("Intr_alloc test, shared interrupts groups don't affect each other", "[intr_alloc]")
{
    intr_handle_t handle_group1;
    intr_handle_t handle_group2;

    /* Create a first group of interrupts with name "group1" */
    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED,
        .handler = test_isr,
        .arg = NULL,
        .bind_by.name = "group1",
    };
    esp_err_t err = esp_intr_alloc_info(&info, &handle_group1);
    TEST_ESP_OK(err);

    /* Allocate a second group of interrupts with name "group2" */
    info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    info.flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED;
    info.bind_by.name = "group2";
    err = esp_intr_alloc_info(&info, &handle_group2);
    TEST_ESP_OK(err);

    /* Make sure the allocated CPU line is NOT the same for both sources */
    const int intlvl1 = esp_intr_get_intno(handle_group1);
    const int intlvl2 = esp_intr_get_intno(handle_group2);
    printf("Group 1 interrupt allocated: %d\n", intlvl1);
    printf("Group 2 interrupt allocated: %d\n", intlvl2);
    TEST_ASSERT(intlvl1 != intlvl2);

    TEST_ESP_OK(esp_intr_free(handle_group1));
    TEST_ESP_OK(esp_intr_free(handle_group2));
}


#if SOC_CPU_HAS_FLEXIBLE_INTC

/**
 * On targets that have flexible interrupt levels, make sure that a shared interrupt sees its level
 * being cleared (and reconfigurable) uupon remove and reallocation.
 */
TEST_CASE("Intr_alloc test, shared interrupts custom level cleared", "[intr_alloc]")
{
    intr_handle_t handle;

    esp_err_t err = esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_2_SOURCE,
                                   ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED,
                                   test_isr, NULL, &handle);
    TEST_ESP_OK(err);
    const int first_intno = esp_intr_get_intno(handle);
    /* Make sure the priority is correct */
    TEST_ASSERT_EQUAL(1, esp_cpu_intr_get_priority(first_intno));

    /* Free the shared interrupt and try to reallocate it with another level */
    TEST_ESP_OK(esp_intr_free(handle));

    err = esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                         ESP_INTR_FLAG_LEVEL2  | ESP_INTR_FLAG_SHARED,
                         test_isr, NULL, &handle);
    TEST_ESP_OK(err);

    /* Make sure they are both the same and the level has been updated */
    const int second_intno = esp_intr_get_intno(handle);
    TEST_ASSERT_EQUAL(2, esp_cpu_intr_get_priority(second_intno));
    TEST_ASSERT(first_intno == second_intno);

    /* Delete the interrupt */
    TEST_ESP_OK(esp_intr_free(handle));
}

/**
 * On targets that have flexible interrupt levels, make sure that a shared interrupt keeps its level when another
 * source that also allows lower levels is mapped to the same interrupt line.
 */
TEST_CASE("Intr_alloc test, shared interrupt keeps its level when another source joins", "[intr_alloc]")
{
    for (int level = 1; level <= 3; level++) {
        intr_handle_t handle_1;
        intr_handle_t handle_2;

        const int level_flag = esp_intr_level_to_flags(level);
        TEST_ESP_OK(esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_2_SOURCE, level_flag | ESP_INTR_FLAG_SHARED,
                                   test_isr, NULL, &handle_1));
        const int intno = esp_intr_get_intno(handle_1);
        TEST_ASSERT_EQUAL(level, esp_cpu_intr_get_priority(intno));

        /* Map a source that allows any low or medium level to the same interrupt line */
        TEST_ESP_OK(esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE, ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_SHARED,
                                        test_isr, NULL, handle_1, &handle_2));
        TEST_ASSERT_EQUAL(intno, esp_intr_get_intno(handle_2));
        TEST_ASSERT_EQUAL(level, esp_cpu_intr_get_priority(intno));

        /* The allocator must still know the level of the line: a source that needs exactly this level can join */
        TEST_ESP_OK(esp_intr_free(handle_2));
        TEST_ESP_OK(esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE, level_flag | ESP_INTR_FLAG_SHARED,
                                        test_isr, NULL, handle_1, &handle_2));
        TEST_ASSERT_EQUAL(level, esp_cpu_intr_get_priority(intno));

        TEST_ESP_OK(esp_intr_free(handle_2));
        TEST_ESP_OK(esp_intr_free(handle_1));
    }
}

#endif


/**
 * Make sure we can map two given sources to the same interrupt line when their levels match.
 */
TEST_CASE("Intr_alloc test, shared interrupt line for two sources", "[intr_alloc]")
{
    intr_handle_t handle_1;
    intr_handle_t handle_2;

    esp_err_t err = esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_2_SOURCE,
                                   ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED,
                                   test_isr, NULL, &handle_1);
    TEST_ESP_OK(err);

    /* Map another source to the exact same interrupt line */
    err = esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                              ESP_INTR_FLAG_LEVEL1  | ESP_INTR_FLAG_SHARED,
                              test_isr, NULL, handle_1, &handle_2);
    TEST_ESP_OK(err);
    /* Make sure they are both using the same interrupt line */
    TEST_ASSERT_EQUAL(esp_intr_get_intno(handle_1), esp_intr_get_intno(handle_2));

    /* Reallocate the second interrupt source with a higher level, it must fail */
    TEST_ESP_OK(esp_intr_free(handle_2));
    err = esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                              ESP_INTR_FLAG_LEVEL2  | ESP_INTR_FLAG_SHARED,
                              test_isr, NULL, handle_1, &handle_2);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, err);

    /* Try to allocate a new interrupt to the same handler but with IRAM attribute, it must fail */
    err = esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                              ESP_INTR_FLAG_LEVEL1  | ESP_INTR_FLAG_SHARED | ESP_INTR_FLAG_IRAM,
                              test_isr, NULL, handle_1, &handle_2);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, err);

    /* Free the remaining handler */
    TEST_ESP_OK(esp_intr_free(handle_1));
}



/**
 * Make sure we can map two given sources to the same interrupt line thanks to a name.
 */
TEST_CASE("Intr_alloc test, shared interrupt line for two sources using name", "[intr_alloc]")
{
    intr_handle_t handle_1;
    intr_handle_t handle_2;

    const char *name = "test_shared_interrupt_line";
    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED,
        .handler = test_isr,
        .arg = NULL,
        .bind_by.name = name,
    };
    esp_err_t err = esp_intr_alloc_info(&info, &handle_1);
    TEST_ESP_OK(err);

    /* Map another source to the exact same interrupt line */
    info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    info.flags = ESP_INTR_FLAG_LEVEL1  | ESP_INTR_FLAG_SHARED;
    err = esp_intr_alloc_info(&info, &handle_2);
    TEST_ESP_OK(err);
    /* Make sure they are both using the same interrupt line */
    TEST_ASSERT_EQUAL(esp_intr_get_intno(handle_1), esp_intr_get_intno(handle_2));

    /* Reallocate the second interrupt source with a higher level, it must fail */
    TEST_ESP_OK(esp_intr_free(handle_2));
    info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    info.flags = ESP_INTR_FLAG_LEVEL2  | ESP_INTR_FLAG_SHARED;
    err = esp_intr_alloc_info(&info, &handle_2);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, err);

    /* Free the remaining handler */
    TEST_ESP_OK(esp_intr_free(handle_1));
}


/**
 * Make sure we can allocate a privately shared interrupt line and map two given sources to it.
 */
 TEST_CASE("Intr_alloc test, privately shared interrupt line for two sources", "[intr_alloc]")
 {
    intr_handle_t handle_1;
    intr_handle_t handle_2;

    esp_err_t err = esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_2_SOURCE,
                                ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE,
                                test_isr, NULL, &handle_1);
    TEST_ESP_OK(err);

    /* Map another source to the exact same interrupt line */
    err = esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                            ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE,
                            test_isr, NULL, handle_1, &handle_2);
    TEST_ESP_OK(err);
    /* Make sure they are both using the same interrupt line */
    TEST_ASSERT_EQUAL(esp_intr_get_intno(handle_1), esp_intr_get_intno(handle_2));

    /* Free the remaining handler */
    TEST_ESP_OK(esp_intr_free(handle_2));
    TEST_ESP_OK(esp_intr_free(handle_1));
}

/**
 * Make sure we can allocate a privately shared interrupt line and map two given sources to it thanks to a name.
 */
 TEST_CASE("Intr_alloc test, privately shared interrupt line for two sources using name", "[intr_alloc]")
 {
    intr_handle_t handle_1;
    intr_handle_t handle_2;

    const char *name = "test_shared_interrupt_line";
    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE,
        .handler = test_isr,
        .arg = NULL,
        .bind_by.name = name,
    };

    esp_err_t err = esp_intr_alloc_info(&info, &handle_1);
    TEST_ESP_OK(err);

    /* Map another source to the exact same interrupt line */
    info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    info.flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE;
    err = esp_intr_alloc_info(&info, &handle_2);
    TEST_ESP_OK(err);

    /* Make sure they are both using the same interrupt line */
    TEST_ASSERT_EQUAL(esp_intr_get_intno(handle_1), esp_intr_get_intno(handle_2));

    /* Free the remaining handler */
    TEST_ESP_OK(esp_intr_free(handle_2));
    TEST_ESP_OK(esp_intr_free(handle_1));
}

/**
 * Make sure we can allocate a privately shared interrupt line and other shared interrupts would NOT be mapped to it.
 */
TEST_CASE("Intr_alloc test, privately shared interrupt line does not affect other shared interrupts", "[intr_alloc]")
{
    intr_handle_t handle_1;
    intr_handle_t handle_2;

    esp_err_t err = esp_intr_alloc(SYS_CPU_INTR_FROM_CPU_2_SOURCE,
                                ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE,
                                test_isr, NULL, &handle_1);
    TEST_ESP_OK(err);

    /* Try to map the other interrupt source to the same interrupt line, it should fail because of the different flags */
    err = esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                            ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED,
                            test_isr, NULL, handle_1, &handle_2);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, err);

    /* Map another source to any other interrupt line */
    printf("Allocating second source to the same interrupt line...\n");
    err = esp_intr_alloc_bind(SYS_CPU_INTR_FROM_CPU_3_SOURCE,
                            ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED,
                            test_isr, NULL, NULL, &handle_2);
    TEST_ESP_OK(err);

    /* Make sure the allocated interrupt lines are different */
    TEST_ASSERT_NOT_EQUAL(esp_intr_get_intno(handle_1), esp_intr_get_intno(handle_2));

    /* Free the remaining handler */
    TEST_ESP_OK(esp_intr_free(handle_2));
    TEST_ESP_OK(esp_intr_free(handle_1));
}


TEST_CASE("Intr_alloc test, public shared interrupt cannot be allocated to a private group using a name", "[intr_alloc]")
{
    intr_handle_t handle_1;
    intr_handle_t handle_2;

    const char *name = "test_shared_interrupt_line";
    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE,
        .handler = test_isr,
        .arg = NULL,
        .bind_by.name = name,
    };

    esp_err_t err = esp_intr_alloc_info(&info, &handle_1);
    TEST_ESP_OK(err);

    /* Mark this interrupt source as looking for a publicly shared interrupt line */
    info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    info.flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED;
    err = esp_intr_alloc_info(&info, &handle_2);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, err);

    /* Free the remaining handler */
    TEST_ESP_OK(esp_intr_free(handle_1));
}


TEST_CASE("Intr_alloc test, shared ints fails giving both handler and name", "[intr_alloc]")
{
    intr_handle_t handle_1;
    intr_handle_t handle_2;

    const char *name = "test_shared_interrupt_line";
    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE,
        .handler = test_isr,
        .arg = NULL,
        .bind_by.name = name,
    };

    esp_err_t err = esp_intr_alloc_info(&info, &handle_1);
    TEST_ESP_OK(err);

    /* Provide the returned handle and a name, it should fail */
    info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    info.bind_by.handle = handle_1;
    info.flags = ESP_INTR_FLAG_LEVEL1  | ESP_INTR_FLAG_SHARED_PRIVATE;
    err = esp_intr_alloc_info(&info, &handle_2);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, err);

    /* Free the remaining handler */
    TEST_ESP_OK(esp_intr_free(handle_1));
}

/* Allocate an interrupt bound to a group owned by the other core */
#if !CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE

#if __XTENSA__
#define TEST_FROM_CPU_REG_WRITE(reg, val) DPORT_REG_WRITE((reg), (val))
#else
#define TEST_FROM_CPU_REG_WRITE(reg, val) REG_WRITE((reg), (val))
#endif

typedef struct {
    TaskHandle_t main_task;
    esp_intr_alloc_info_t info;
    intr_handle_t handle;
    esp_err_t result;
} args_t;

static volatile int s_remote_bind_isr_cpu;
static volatile int s_remote_bind_isr_count;

static void IRAM_ATTR test_remote_bind_isr(void *arg)
{
    (void)arg;
    s_remote_bind_isr_cpu = (int)esp_cpu_get_core_id();
    s_remote_bind_isr_count++;
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, 0);
}

static void test_alloc_other_core(void *arg)
{
    args_t *args = (args_t *)arg;
    printf("Binding to the interrupt group from CPU%d, group is on CPU%d.\n",
           esp_cpu_get_core_id(), esp_cpu_get_core_id() == 0 ? 1 : 0);

    /* The group resides on the other core: the allocator must still attach
     * this source to that group and keep the interrupt on the group's core */
    args->result = esp_intr_alloc_info(&args->info, &args->handle);

    /* Send a signal to the main task to continue */
    xTaskNotifyGive(args->main_task);
    vTaskDelete(NULL);
}

TEST_CASE("Intr_alloc test, shared ints bind to a group owned by the other core", "[intr_alloc]")
{
    intr_handle_t isr_handle;
    args_t args = {
        .main_task = NULL,
        .info = {
            .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
            /* Leave this source disabled so firing FROM_CPU_3 does not walk it. */
            .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE | ESP_INTR_FLAG_INTRDISABLED,
            .handler = test_isr,
            .arg = NULL,
            .bind_by.name = "test_shared_interrupt_line",
        },
        .handle = NULL,
        .result = ESP_FAIL,
    };
    args.main_task = xTaskGetCurrentTaskHandle();

    /* Create the named group on the current core */
    esp_err_t err = esp_intr_alloc_info(&args.info, &isr_handle);
    TEST_ESP_OK(err);
    const int core_id = esp_cpu_get_core_id();
    const int other_core = core_id == 0 ? 1 : 0;

    /* Attach another source to the same group from a task pinned to the other core */
    args.info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    args.info.flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE;
    args.info.handler = test_remote_bind_isr;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(test_alloc_other_core, "test_alloc_other_core",
                                                      2048, (void *)&args, 10, NULL, other_core));

    /* Wait for the task to finish */
    TEST_ASSERT_NOT_EQUAL(0, ulTaskNotifyTake(pdTRUE, portMAX_DELAY));

    /* The cross-core allocation must have succeeded, on the same interrupt line,
     * owned by the core the group was created on */
    TEST_ESP_OK(args.result);
    TEST_ASSERT_NOT_NULL(args.handle);
    TEST_ASSERT_EQUAL(esp_intr_get_intno(isr_handle), esp_intr_get_intno(args.handle));
    TEST_ASSERT_EQUAL(core_id, esp_intr_get_cpu(args.handle));

    /* FROM_CPU_3 is also the IPC ISR source on CPU1. Disconnect it there so
     * triggering the bit only hits the group we just bound on `core_id`. */
    esp_rom_route_intr_matrix(other_core, SYS_CPU_INTR_FROM_CPU_3_SOURCE, ETS_INVALID_INUM);

    s_remote_bind_isr_cpu = -1;
    s_remote_bind_isr_count = 0;
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, SYSTEM_CPU_INTR_FROM_CPU_3);
    for (int i = 0; i < 10 && s_remote_bind_isr_count == 0; i++) {
        vTaskDelay(1);
    }
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, 0);
    const int isr_count = s_remote_bind_isr_count;
    const int isr_cpu = s_remote_bind_isr_cpu;

    /* Free the handlers */
    TEST_ESP_OK(esp_intr_free(args.handle));
    TEST_ESP_OK(esp_intr_free(isr_handle));

#if CONFIG_ESP_IPC_ISR_ENABLE
    /* Restore CPU1's IPC ISR routing if this test had to steal FROM_CPU_3 from it. */
    if (other_core == 1) {
        esp_rom_route_intr_matrix(1, SYS_CPU_INTR_FROM_CPU_3_SOURCE, ETS_IPC_ISR_INUM);
    }
#endif

    TEST_ASSERT_EQUAL(1, isr_count);
    TEST_ASSERT_EQUAL(core_id, isr_cpu);
}

#if __XTENSA__
#define TEST_FROM_CPU_REG_READ(reg) DPORT_REG_READ(reg)
#else
#define TEST_FROM_CPU_REG_READ(reg) REG_READ(reg)
#endif

#define TEST_EDGE_BIND_ROUNDS       100
#define TEST_EDGE_BIND_TIMEOUT_US   10000

typedef struct {
    TaskHandle_t main_task;
    esp_err_t result;
    int lost;
} edge_bind_args_t;

static volatile bool s_edge_bind_stop;
static volatile uint32_t s_edge_bind_b_count;

static void IRAM_ATTR test_edge_bind_a_isr(void *arg)
{
    (void)arg;
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_2_REG, 0);
}

static void IRAM_ATTR test_edge_bind_b_isr(void *arg)
{
    (void)arg;
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, 0);
    s_edge_bind_b_count++;
}

/* Raises source A again as soon as its handler has cleared it, so that the
 * group's ISR runs often while the other core binds to the group. */
static void test_edge_bind_trigger_task(void *arg)
{
    TaskHandle_t main_task = (TaskHandle_t)arg;
    while (!s_edge_bind_stop) {
        TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_2_REG, SYSTEM_CPU_INTR_FROM_CPU_2);
        while (!s_edge_bind_stop &&
                (TEST_FROM_CPU_REG_READ(SYSTEM_CPU_INTR_FROM_CPU_2_REG) & SYSTEM_CPU_INTR_FROM_CPU_2)) {
        }
    }
    xTaskNotifyGive(main_task);
    vTaskDelete(NULL);
}

static void test_edge_bind_task(void *arg)
{
    edge_bind_args_t *args = (edge_bind_args_t *)arg;
#if CONFIG_ESP_IPC_ISR_ENABLE
    /* FROM_CPU_3 is also the IPC ISR source of this core. Masking the IPC ISR
     * line here stops this core from taking source B as an IPC ISR request. */
    esp_cpu_intr_disable(BIT(ETS_IPC_ISR_INUM));
#endif
    for (int i = 0; i < TEST_EDGE_BIND_ROUNDS; i++) {
        esp_intr_alloc_info_t info = {
            .source = SYS_CPU_INTR_FROM_CPU_3_SOURCE,
            .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE | ESP_INTR_FLAG_EDGE | ESP_INTR_FLAG_IRAM,
            .handler = test_edge_bind_b_isr,
            .arg = NULL,
            .bind_by.name = "test_edge_bind_group",
        };
        intr_handle_t handle = NULL;
        const uint32_t b_count = s_edge_bind_b_count;
        /* Source B is pending before it is bound, so the group's ISR must call
         * its handler once the bind returns. */
        TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, SYSTEM_CPU_INTR_FROM_CPU_3);
        args->result = esp_intr_alloc_info(&info, &handle);
        if (args->result != ESP_OK) {
            TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, 0);
            break;
        }
        const int64_t start = esp_timer_get_time();
        while (s_edge_bind_b_count == b_count && esp_timer_get_time() - start < TEST_EDGE_BIND_TIMEOUT_US) {
        }
        if (s_edge_bind_b_count == b_count) {
            args->lost++;
        }
        TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, 0);
        args->result = esp_intr_free(handle);
        if (args->result != ESP_OK) {
            break;
        }
    }
#if CONFIG_ESP_IPC_ISR_ENABLE
    /* Clear the IPC ISR request that raising source B latched if the IPC ISR line is edge-triggered */
    esp_cpu_intr_edge_ack(ETS_IPC_ISR_INUM);
    esp_cpu_intr_enable(BIT(ETS_IPC_ISR_INUM));
#endif
    /* The trigger task runs at a higher priority than the main task, so the bind task stops it. */
    s_edge_bind_stop = true;
    xTaskNotifyGive(args->main_task);
    vTaskDelete(NULL);
}

TEST_CASE("Intr_alloc test, edge-triggered private group serves a handler bound from the other core", "[intr_alloc]")
{
    TEST_ASSERT_EQUAL(0, esp_cpu_get_core_id());
    edge_bind_args_t args = {
        .main_task = xTaskGetCurrentTaskHandle(),
        .result = ESP_FAIL,
        .lost = 0,
    };
    s_edge_bind_stop = false;
    s_edge_bind_b_count = 0;
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_2_REG, 0);
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_3_REG, 0);

    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE | ESP_INTR_FLAG_EDGE | ESP_INTR_FLAG_IRAM,
        .handler = test_edge_bind_a_isr,
        .arg = NULL,
        .bind_by.name = "test_edge_bind_group",
    };
    intr_handle_t a_handle;
    TEST_ESP_OK(esp_intr_alloc_info(&info, &a_handle));

    /* The trigger task preempts this task on core 0, so it is created last. */
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(test_edge_bind_task, "edge_bind", 4096, &args, 5, NULL, 1));
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(test_edge_bind_trigger_task, "edge_trigger", 2048,
                                                      xTaskGetCurrentTaskHandle(), 5, NULL, 0));
    ulTaskNotifyTake(pdFALSE, portMAX_DELAY);
    ulTaskNotifyTake(pdFALSE, portMAX_DELAY);

    TEST_ESP_OK(esp_intr_free(a_handle));
    TEST_FROM_CPU_REG_WRITE(SYSTEM_CPU_INTR_FROM_CPU_2_REG, 0);
#if CONFIG_ESP_IPC_ISR_ENABLE
    esp_rom_route_intr_matrix(0, SYS_CPU_INTR_FROM_CPU_2_SOURCE, ETS_IPC_ISR_INUM);
#endif

    TEST_ESP_OK(args.result);
    TEST_ASSERT_EQUAL(0, args.lost);
}
#endif


TEST_CASE("Intr_alloc test, named group gets freed when the last interrupt is freed", "[intr_alloc]")
{
    intr_handle_t handle;

    esp_intr_alloc_info_t info = {
        .source = SYS_CPU_INTR_FROM_CPU_2_SOURCE,
        .flags = ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_SHARED_PRIVATE,
        .handler = test_isr,
        .arg = NULL,
        .bind_by.name = "test_shared_interrupt_line_1",
    };

    esp_err_t err = esp_intr_alloc_info(&info, &handle);
    TEST_ESP_OK(err);

    /* ave the interrupt number */
    int intno = esp_intr_get_intno(handle);
    TEST_ASSERT_NOT_EQUAL(-1, intno);

    /* Free the interrupt we just allocated and make sure we can get it back with another name right after */
    TEST_ESP_OK(esp_intr_free(handle));

    /* Allocate a new interrupt with the same name, it should succeed */
    info.source = SYS_CPU_INTR_FROM_CPU_3_SOURCE;
    /* Change the name to make sure the former interrupt name got renamed */
    info.bind_by.name = "test_shared_interrupt_line_2";
    err = esp_intr_alloc_info(&info, &handle);
    TEST_ESP_OK(err);

    /* Make sure that the interrupt number is the same */
    TEST_ASSERT_EQUAL(intno, esp_intr_get_intno(handle));

    TEST_ESP_OK(esp_intr_free(handle));
}

TEST_CASE("Allocate previously freed interrupt, with different flags", "[intr_alloc]")
{
    intr_handle_t intr;
    int test_intr_source = GPIO_LL_INTR_SOURCE0;
    int isr_flags = ESP_INTR_FLAG_LEVEL2;

    TEST_ESP_OK(esp_intr_alloc(test_intr_source, isr_flags, test_isr, NULL, &intr));
    TEST_ESP_OK(esp_intr_free(intr));

    isr_flags = ESP_INTR_FLAG_LEVEL3;
    TEST_ESP_OK(esp_intr_alloc(test_intr_source, isr_flags, test_isr, NULL, &intr));
    TEST_ESP_OK(esp_intr_free(intr));
}

#if SOC_GPSPI_SUPPORTED
typedef struct {
    bool flag1;
    bool flag2;
    bool flag3;
    bool flag4;
} intr_alloc_test_ctx_t;

void IRAM_ATTR int_handler1(void *arg)
{
    intr_alloc_test_ctx_t *ctx = (intr_alloc_test_ctx_t *)arg;
    esp_rom_printf("handler 1 called.\n");
    if (ctx->flag1) {
        ctx->flag3 = true;
    } else {
        ctx->flag1 = true;
    }

#ifdef CONFIG_IDF_TARGET_ESP32
    spi_ll_clear_int_stat(&SPI2);
#else
    spi_ll_clear_int_stat(&GPSPI2);
#endif
}

void IRAM_ATTR int_handler2(void *arg)
{
    intr_alloc_test_ctx_t *ctx = (intr_alloc_test_ctx_t *)arg;
    esp_rom_printf("handler 2 called.\n");
    if (ctx->flag2) {
        ctx->flag4 = true;
    } else {
        ctx->flag2 = true;
    }
}

TEST_CASE("allocate 2 handlers for a same source and remove the later one", "[intr_alloc]")
{
    intr_alloc_test_ctx_t ctx = {false, false, false, false };
    intr_handle_t handle1, handle2;

    // enable SPI2
    PERIPH_RCC_ATOMIC() {
        spi_ll_enable_clock(1, true);
        spi_ll_enable_bus_clock(1, true);
        spi_ll_reset_register(1);
    }

    esp_err_t r;
    r = esp_intr_alloc(spi_periph_signal[1].irq, ESP_INTR_FLAG_SHARED, int_handler1, &ctx, &handle1);
    TEST_ESP_OK(r);
    //try an invalid assign first
    r = esp_intr_alloc(spi_periph_signal[1].irq, 0, int_handler2, NULL, &handle2);
    TEST_ASSERT_EQUAL_INT(ESP_ERR_NOT_FOUND, r);
    //assign shared then
    r = esp_intr_alloc(spi_periph_signal[1].irq, ESP_INTR_FLAG_SHARED, int_handler2, &ctx, &handle2);
    TEST_ESP_OK(r);

#ifdef CONFIG_IDF_TARGET_ESP32
    spi_ll_enable_int(&SPI2);
#else
    spi_ll_enable_int(&GPSPI2);
#endif

    printf("trigger first time.\n");

#ifdef CONFIG_IDF_TARGET_ESP32
    spi_ll_set_int_stat(&SPI2);
#else
    spi_ll_set_int_stat(&GPSPI2);
#endif

    vTaskDelay(100);
    TEST_ASSERT(ctx.flag1 && ctx.flag2);

    printf("remove intr 1.\n");
    r = esp_intr_free(handle2);

    printf("trigger second time.\n");

#ifdef CONFIG_IDF_TARGET_ESP32
    spi_ll_set_int_stat(&SPI2);
#else
    spi_ll_set_int_stat(&GPSPI2);
#endif

    vTaskDelay(500);
    TEST_ASSERT(ctx.flag3 && !ctx.flag4);
    printf("test passed.\n");
    esp_intr_free(handle1);
}

static void dummy(void *arg)
{
}
static IRAM_ATTR void dummy_iram(void *arg)
{
}

// RTC not supported on all target (e.g., esp32c2)
#if SOC_RTC_FAST_MEM_SUPPORTED
static RTC_IRAM_ATTR void dummy_rtc(void *arg)
{
}
#endif

TEST_CASE("Can allocate IRAM int only with an IRAM handler", "[intr_alloc]")
{
    intr_handle_t ih;
    esp_err_t err = esp_intr_alloc(spi_periph_signal[1].irq,
                                   ESP_INTR_FLAG_IRAM, &dummy, NULL, &ih);
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_ARG, err);
    err = esp_intr_alloc(spi_periph_signal[1].irq,
                         ESP_INTR_FLAG_IRAM, &dummy_iram, NULL, &ih);
    TEST_ESP_OK(err);
    err = esp_intr_free(ih);
    TEST_ESP_OK(err);

// RTC not supported on all target (e.g., esp32c2)
#if SOC_RTC_FAST_MEM_SUPPORTED
    err = esp_intr_alloc(spi_periph_signal[1].irq,
                         ESP_INTR_FLAG_IRAM, &dummy_rtc, NULL, &ih);
    TEST_ESP_OK(err);
    err = esp_intr_free(ih);
    TEST_ESP_OK(err);
#endif
}

#ifndef CONFIG_FREERTOS_UNICORE
void isr_free_task(void *param)
{
    esp_err_t ret = ESP_FAIL;
    intr_handle_t *test_handle = (intr_handle_t *)param;
    if (*test_handle != NULL) {
        ret = esp_intr_free(*test_handle);
        if (ret == ESP_OK) {
            *test_handle = NULL;
        }
    }
    vTaskDelete(NULL);
}

void isr_alloc_free_test(bool isr_free_task_no_affinity)
{
    intr_handle_t test_handle = NULL;
    esp_err_t ret = esp_intr_alloc(spi_periph_signal[1].irq, 0, int_handler1, NULL, &test_handle);
    if (ret != ESP_OK) {
        printf("alloc isr handle fail\n");
    } else {
        printf("alloc isr handle on core %d\n", esp_intr_get_cpu(test_handle));
    }
    TEST_ESP_OK(ret);
    if (isr_free_task_no_affinity) {
        xTaskCreate(isr_free_task, "isr_free_task", 1024 * 2, (void *)&test_handle, 3, NULL);
        esp_rom_delay_us(500);
        vTaskDelay(500 / portTICK_PERIOD_MS);
    } else {
        xTaskCreatePinnedToCore(isr_free_task, "isr_free_task", 1024 * 2, (void *)&test_handle, 10, NULL, !xPortGetCoreID());
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
    TEST_ASSERT_NULL(test_handle);
    printf("test passed\n");
}

TEST_CASE("alloc and free isr handle on different core", "[intr_alloc]")
{
    isr_alloc_free_test(false);
}

TEST_CASE("alloc and free isr handle on different core when isr_free_task is NO_AFFINITY", "[intr_alloc]")
{
    isr_alloc_free_test(true);
}
#endif //CONFIG_FREERTOS_UNICORE
#endif //SOC_GPSPI_SUPPORTED

#if __riscv || __XTENSA__
#if SOC_CPU_CORES_NUM > 1 && defined(SYSTEM_CPU_INTR_FROM_CPU_1_REG)
#define EDGE_TEST_INTR_SOURCE   SYS_CPU_INTR_FROM_CPU_1_SOURCE
#define EDGE_TEST_INTR_REG      SYSTEM_CPU_INTR_FROM_CPU_1_REG
#define EDGE_TEST_INTR_BIT      SYSTEM_CPU_INTR_FROM_CPU_1
#elif SOC_CPU_CORES_NUM > 1
#define EDGE_TEST_INTR_SOURCE   SYS_CPU_INTR_FROM_CPU_1_SOURCE
#define EDGE_TEST_INTR_REG      DPORT_CPU_INTR_FROM_CPU_1_REG
#define EDGE_TEST_INTR_BIT      DPORT_CPU_INTR_FROM_CPU_1
#elif defined(INTPRI_CPU_INTR_FROM_CPU_2_REG)
#define EDGE_TEST_INTR_SOURCE   SYS_CPU_INTR_FROM_CPU_2_SOURCE
#define EDGE_TEST_INTR_REG      INTPRI_CPU_INTR_FROM_CPU_2_REG
#define EDGE_TEST_INTR_BIT      INTPRI_CPU_INTR_FROM_CPU_2
#elif defined(SYSTEM_CPU_INTR_FROM_CPU_2_REG)
#define EDGE_TEST_INTR_SOURCE   SYS_CPU_INTR_FROM_CPU_2_SOURCE
#define EDGE_TEST_INTR_REG      SYSTEM_CPU_INTR_FROM_CPU_2_REG
#define EDGE_TEST_INTR_BIT      SYSTEM_CPU_INTR_FROM_CPU_2
#else
#define EDGE_TEST_INTR_SOURCE   SYS_CPU_INTR_FROM_CPU_2_SOURCE
#define EDGE_TEST_INTR_REG      DPORT_CPU_INTR_FROM_CPU_2_REG
#define EDGE_TEST_INTR_BIT      DPORT_CPU_INTR_FROM_CPU_2
#endif

#if __XTENSA__
#define EDGE_TEST_INTR_WRITE(v) DPORT_REG_WRITE(EDGE_TEST_INTR_REG, (v))
#else
#define EDGE_TEST_INTR_WRITE(v) REG_WRITE(EDGE_TEST_INTR_REG, (v))
#endif

#define EDGE_TEST_MAX_ENTRIES   50

static volatile int edge_test_intno;
static volatile int edge_test_count;

static void IRAM_ATTR edge_test_isr(void *arg)
{
    edge_test_count++;
    esp_cpu_intr_edge_ack(edge_test_intno);
    if (edge_test_count >= EDGE_TEST_MAX_ENTRIES) {
        EDGE_TEST_INTR_WRITE(0);
        esp_cpu_intr_disable(1 << edge_test_intno);
    }
}

TEST_CASE("Intr_alloc test, acknowledged edge interrupt fires once per rising edge", "[intr_alloc]")
{
    intr_handle_t handle;

    EDGE_TEST_INTR_WRITE(0);
    edge_test_count = 0;
    esp_err_t err = esp_intr_alloc(EDGE_TEST_INTR_SOURCE,
                                   ESP_INTR_FLAG_EDGE | ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_INTRDISABLED,
                                   edge_test_isr, NULL, &handle);
#if __XTENSA__
    if (err == ESP_ERR_NOT_FOUND) {
        TEST_IGNORE_MESSAGE("no free edge-type interrupt line");
    }
#endif
    TEST_ESP_OK(err);
    edge_test_intno = esp_intr_get_intno(handle);
    printf("Edge interrupt allocated: %d\n", edge_test_intno);
    TEST_ESP_OK(esp_intr_enable(handle));

    EDGE_TEST_INTR_WRITE(EDGE_TEST_INTR_BIT);
    vTaskDelay(2);
    const int after_first_edge = edge_test_count;

    EDGE_TEST_INTR_WRITE(0);
    vTaskDelay(2);
    EDGE_TEST_INTR_WRITE(EDGE_TEST_INTR_BIT);
    vTaskDelay(2);
    const int after_second_edge = edge_test_count;

    EDGE_TEST_INTR_WRITE(0);
    TEST_ESP_OK(esp_intr_free(handle));

    printf("ISR entries: %d after the first rising edge, %d after the second\n", after_first_edge, after_second_edge);
    TEST_ASSERT_EQUAL(1, after_first_edge);
    TEST_ASSERT_EQUAL(2, after_second_edge);
}
#endif

#if __XTENSA__
static volatile int int_timer_ctr;

void int_timer_handler(void *arg)
{
    xthal_set_ccompare(1, xthal_get_ccount() + 8000000);
    int_timer_ctr++;
}

static void local_timer_test(void)
{
    intr_handle_t ih;
    esp_err_t r;
    r = esp_intr_alloc(ETS_INTERNAL_TIMER1_INTR_SOURCE, 0, int_timer_handler, NULL, &ih);
    TEST_ASSERT(r == ESP_OK);
    printf("Int timer 1 intno %d\n", esp_intr_get_intno(ih));
    xthal_set_ccompare(1, xthal_get_ccount() + 8000000);
    int_timer_ctr = 0;
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    printf("Timer val after 1 sec: %d\n", int_timer_ctr);
    TEST_ASSERT(int_timer_ctr != 0);
    printf("Disabling int\n");
    esp_intr_disable(ih);
    int_timer_ctr = 0;
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    printf("Timer val after 1 sec: %d\n", int_timer_ctr);
    TEST_ASSERT(int_timer_ctr == 0);
    printf("Re-enabling\n");
    esp_intr_enable(ih);
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    printf("Timer val after 1 sec: %d\n", int_timer_ctr);
    TEST_ASSERT(int_timer_ctr != 0);

    printf("Free int, re-alloc disabled\n");
    r = esp_intr_free(ih);
    TEST_ASSERT(r == ESP_OK);
    r = esp_intr_alloc(ETS_INTERNAL_TIMER1_INTR_SOURCE, ESP_INTR_FLAG_INTRDISABLED, int_timer_handler, NULL, &ih);
    TEST_ASSERT(r == ESP_OK);
    int_timer_ctr = 0;
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    printf("Timer val after 1 sec: %d\n", int_timer_ctr);
    TEST_ASSERT(int_timer_ctr == 0);
    printf("Re-enabling\n");
    esp_intr_enable(ih);
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    printf("Timer val after 1 sec: %d\n", int_timer_ctr);
    TEST_ASSERT(int_timer_ctr != 0);
    r = esp_intr_free(ih);
    TEST_ASSERT(r == ESP_OK);
    printf("Done.\n");
}


TEST_CASE("Intr_alloc test, CPU-local int source", "[intr_alloc]")
{
    local_timer_test();
}

#endif // #if __XTENSA__
