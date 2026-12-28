/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Interface of the U-mode program app_traps.c, shared with the tests. The first argument of a run selects
 * what the program does with the second argument, arg. */

#pragma once

#include <stdint.h>

/* CSR number of jvt, the jump table base of the Zcmt extension */
#define JVT_CSR 0x017

/* Returns arg + 1 */
#define APP_TRAPS_RETURN           0
/* Loads the word at the address arg */
#define APP_TRAPS_LOAD             1
/* Stores 0 at the address arg */
#define APP_TRAPS_STORE            2
/* Jumps to the address arg */
#define APP_TRAPS_JUMP             3
/* Reads mstatus, which only M-mode code can access */
#define APP_TRAPS_MACHINE_CSR      4
/* Executes a floating-point instruction */
#define APP_TRAPS_FPU              5
/* Executes WFI */
#define APP_TRAPS_WFI              6
/* Reads the cycle counter */
#define APP_TRAPS_CYCLE            7
/* Calls itself until the stack overflows */
#define APP_TRAPS_STACK_OVERFLOW   8
/* Returns app_traps_sum(arg) */
#define APP_TRAPS_SUM              9
/* Writes 1 to the word at the virtual address arg, then loops until the run is stopped */
#define APP_TRAPS_MARK_SPIN        12
/* Sets uintthresh to 255 and clears ustatus, as code that masks interrupts does. Then writes 1 to the word at the
 * virtual address arg and loops until the run is stopped */
#define APP_TRAPS_MASK_INTERRUPTS  13
/* Writes arg to jvt, then returns 0 */
#define APP_TRAPS_WRITE_JVT        14
/* Clears mie, which only M-mode code can access */
#define APP_TRAPS_WRITE_MIE        15
/* Writes 255 to mintthresh, the CSR that a critical section of M-mode code raises to mask interrupts */
#define APP_TRAPS_CRITICAL_SECTION 16
/* Executes ECALL with arg in a7, then returns a0 */
#define APP_TRAPS_ECALL            17

/* Computes a value from arg in a long loop with several values held in registers, so that interrupts preempt the
 * computation. The tests compute the same value in M-mode and compare the results. */
static inline uint32_t app_traps_sum(uint32_t arg)
{
    uint32_t a = arg, b = arg ^ 0x55555555u, c = arg + 7, d = ~arg;
    for (uint32_t i = 0; i < 500000; i++) {
        a += b ^ i;
        b = (b << 3) | (b >> 29);
        c ^= a + d;
        d += c * 3;
    }
    return a ^ b ^ c ^ d;
}
