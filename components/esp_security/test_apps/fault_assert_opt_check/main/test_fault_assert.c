/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Regression guard for ESP_FAULT_ASSERT() under optimization.
 *
 * Each function below places ESP_FAULT_ASSERT() after a normal check of the same value. Before
 * the assert runs, the compiler has proven the value, so an implementation that evaluates the
 * condition inline lets GCC replace it with a constant: the three checks then always pass and a
 * fault that skips the normal check is not detected.
 *
 * Two checks run on this app:
 * - With GCC, esp_fault.h makes the build fail if any condition below is known at compile time.
 * - check_fault_asserts.py disassembles the app and checks that each function calls its
 *   condition-evaluation function three times, and that the evaluation function has a reset path.
 *
 * Inputs come from volatile globals so that only the normal check proves the value. Keep the
 * functions noinline so each is a separate symbol the checker can find.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_fault.h"
#include "esp_attr.h"

volatile bool     fa_test_flag = true;
volatile bool     fa_test_forbidden = false;
volatile int      fa_test_status = 0;
volatile uint8_t  fa_test_cmd = 0x9F;
volatile uint32_t fa_test_addr = 0x2000;
volatile uint32_t fa_test_hw_version = 1;
volatile uint32_t fa_test_app_version = 2;
volatile int      fa_test_sink;

/* Cached bool guarded by an early return */
bool NOINLINE_ATTR test_fa_guarded_flag(void)
{
    bool valid = fa_test_flag;
    if (!valid) {
        return false;
    }
    ESP_FAULT_ASSERT(valid);
    return true;
}

/* Cached status compared with a constant, guarded by an early return */
int NOINLINE_ATTR test_fa_guarded_status(void)
{
    int status = fa_test_status;
    if (status != 0) {
        return status;
    }
    ESP_FAULT_ASSERT(status == 0);
    return 0;
}

/* Cached bool tested the other way round (the bootloader_flash_write() address check) */
int NOINLINE_ATTR test_fa_guarded_inverted(void)
{
    bool forbidden = fa_test_forbidden;
    if (forbidden) {
        return -1;
    }
    ESP_FAULT_ASSERT(!forbidden);
    return 0;
}

/* Inline helper that only uses its argument, called again inside the assert */
static inline bool test_fa_cmd_allowed(uint8_t cmd)
{
    switch (cmd) {
    case 0x05:
    case 0x35:
    case 0x9F:
        return true;
    default:
        return false;
    }
}

int NOINLINE_ATTR test_fa_inline_helper(void)
{
    uint8_t cmd = fa_test_cmd;
    if (!test_fa_cmd_allowed(cmd)) {
        return -1;
    }
    ESP_FAULT_ASSERT(test_fa_cmd_allowed(cmd));
    return 0;
}

/* Out-of-line static helper that only uses its argument: GCC still knows its result */
static NOINLINE_ATTR bool test_fa_in_range(uint32_t addr)
{
    return addr >= 0x1000 && addr < 0x8000;
}

int NOINLINE_ATTR test_fa_static_helper(void)
{
    uint32_t addr = fa_test_addr;
    if (!test_fa_in_range(addr)) {
        return -1;
    }
    ESP_FAULT_ASSERT(test_fa_in_range(addr));
    return 0;
}

/* Result checked against the same comparison (the secure version check shape) */
bool NOINLINE_ATTR test_fa_compare(void)
{
    uint32_t hw_version = fa_test_hw_version;
    uint32_t app_version = fa_test_app_version;
    bool ok = (app_version >= hw_version);
    ESP_FAULT_ASSERT(ok == (app_version >= hw_version));
    return ok;
}

/* Check that the compiler cannot see into, like a check defined in another file */
volatile uint32_t fa_test_forbidden_addr = 0x3000;

static __attribute__((noipa)) bool test_fa_ext_check(uint32_t addr)
{
    return addr != fa_test_forbidden_addr;
}

/* Check built with &&. With ESP_FAULT_ASSERT(valid), the compiler stores the 1 it proved for
 * valid and every evaluation reloads that constant, so the assert re-evaluates the check. */
int NOINLINE_ATTR test_fa_guarded_and(void)
{
    uint32_t addr = fa_test_addr;
    bool valid = (addr >= 0x1000 && addr < 0x8000) && test_fa_ext_check(addr);
    if (!valid) {
        return -1;
    }
    ESP_FAULT_ASSERT((addr >= 0x1000 && addr < 0x8000) && test_fa_ext_check(addr));
    return 0;
}

/* C++ cases, in test_fault_assert_cpp.cpp */
bool test_fa_cpp_guarded_flag(void);
int test_fa_cpp_inline_helper(void);
int test_fa_cpp_member(void);

void app_main(void)
{
    /* Reference the test functions so they are linked (not GC'd). */
    fa_test_sink = (int)test_fa_guarded_flag() + test_fa_guarded_status() + test_fa_guarded_inverted() +
                   test_fa_guarded_and() +
                   test_fa_inline_helper() + test_fa_static_helper() + (int)test_fa_compare() +
                   (int)test_fa_cpp_guarded_flag() + test_fa_cpp_inline_helper() + test_fa_cpp_member();
}
