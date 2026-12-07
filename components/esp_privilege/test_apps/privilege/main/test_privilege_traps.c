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

/* The U-mode program in user/app_traps.c, see umode_elf_add_program() in CMakeLists.txt */
extern const uint8_t app_traps_elf_start[] asm("_binary_app_traps_elf_start");
extern const uint8_t app_traps_elf_end[] asm("_binary_app_traps_elf_end");

static esp_privilege_umode_domain_handle_t load_app(void)
{
    esp_privilege_umode_domain_handle_t domain = NULL;
    TEST_ESP_OK(test_domain_load_app(app_traps_elf_start, app_traps_elf_end - app_traps_elf_start, &domain));
    return domain;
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
