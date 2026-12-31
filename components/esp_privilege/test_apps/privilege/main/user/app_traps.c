/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* U-mode program for the tests in test_privilege_traps.c. The first argument selects what the program does. */

#include <stdint.h>
#include "umode_app.h"
#include "app_traps.h"

/* Calls itself depth times and uses at least 256 bytes of stack per call. The caller passes a depth that needs far
 * more stack than the program has. noinline keeps one frame per call at every optimization level. */
__attribute__((noinline)) static int overflow_stack(volatile uint8_t *caller, uint32_t depth)
{
    volatile uint8_t frame[256];
    frame[0] = caller ? caller[0] + 1 : 0;
    if (depth == 0) {
        return frame[0];
    }
    return overflow_stack(frame, depth - 1) + frame[255];
}

int user_main(uint32_t selector, uint32_t arg)
{
    switch (selector) {
    case APP_TRAPS_RETURN:
        return (int)(arg + 1);
    case APP_TRAPS_LOAD: {
        const volatile uint32_t *word = (const volatile uint32_t *)arg;
        return (int)word[0];
    }
    case APP_TRAPS_STORE: {
        volatile uint32_t *word = (volatile uint32_t *)arg;
        word[0] = 0;
        break;
    }
    case APP_TRAPS_JUMP:
        ((void (*)(void))arg)();
        break;
    case APP_TRAPS_MACHINE_CSR:
        return (int)CSR_READ(MSTATUS_CSR);
    case APP_TRAPS_FPU:
        /* fadd.s ft0, ft0, ft0 as a raw word, because the program is built for the integer instruction set only */
        __asm__ volatile(".word 0x00007053");
        break;
    case APP_TRAPS_WFI:
        __asm__ volatile("wfi");
        break;
    case APP_TRAPS_CYCLE:
        return (int)CSR_READ(CYCLE_CSR);
    case APP_TRAPS_STACK_OVERFLOW:
        return overflow_stack(0, UINT32_MAX);
    case APP_TRAPS_SUM:
        return (int)app_traps_sum(arg);
    case APP_TRAPS_MASK_INTERRUPTS:
        CSR_WRITE(UINTTHRESH_CSR, 255);
        CSR_WRITE(USTATUS_CSR, 0);
        __attribute__((fallthrough));
    case APP_TRAPS_MARK_SPIN:
        *(volatile uint32_t *)arg = 1;
        for (;;) {
        }
    case APP_TRAPS_WRITE_JVT:
        CSR_WRITE(JVT_CSR, arg);
        return 0;
    case APP_TRAPS_WRITE_MIE:
        CSR_WRITE(MIE_CSR, 0);
        break;
    case APP_TRAPS_CRITICAL_SECTION:
        CSR_WRITE(MINTTHRESH_CSR, 255);
        break;
    case APP_TRAPS_ECALL: {
        register uint32_t number __asm__("a7") = arg;
        register uint32_t result __asm__("a0");
        __asm__ volatile("ecall" : "=r"(result) : "r"(number) : "memory");
        return (int)result;
    }
    default:
        break;
    }
    return -1;
}
