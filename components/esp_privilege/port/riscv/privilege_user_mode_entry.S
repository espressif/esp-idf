/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Entry into U-mode on the calling task, and the return to its M-mode caller */

#include "sdkconfig.h"
#include "riscv/encoding.h"
#include "esp_private/privilege_trap.h"
#include "esp_privilege_abi.h"

    .section .iram1, "ax"

/**
 * @brief Call a function in U-mode and return its value and the status of the run
 *
 * The caller's context is saved at the top of its stack, which becomes the M-mode stack of
 * the task until the run ends.
 *
 * @param a0 U-mode entry point
 * @param a1 First argument passed to the entry point
 * @param a2 Second argument passed to the entry point
 * @param a3 Initial user sp, 16-byte aligned
 * @param a4 satp value of the page tables that the U-mode code runs with
 * @param a5 Run context
 * @return
 *      - a1. Status of the run, see RV_UEXIT_RETURNED
 *      - a0. Value returned by the entry function or passed to the exit ECALL, if a1 is RV_UEXIT_RETURNED
 */
    .global esp_privilege_umode_call_code
    .type esp_privilege_umode_call_code, @function
esp_privilege_umode_call_code:
    addi    sp, sp, -RV_UCTX_SIZE
    sw      ra, RV_UCTX_RA(sp)
    sw      gp, RV_UCTX_GP(sp)
    sw      tp, RV_UCTX_TP(sp)
    sw      s0, RV_UCTX_S0(sp)
    sw      s1, RV_UCTX_S1(sp)
    sw      s2, RV_UCTX_S2(sp)
    sw      s3, RV_UCTX_S3(sp)
    sw      s4, RV_UCTX_S4(sp)
    sw      s5, RV_UCTX_S5(sp)
    sw      s6, RV_UCTX_S6(sp)
    sw      s7, RV_UCTX_S7(sp)
    sw      s8, RV_UCTX_S8(sp)
    sw      s9, RV_UCTX_S9(sp)
    sw      s10, RV_UCTX_S10(sp)
    sw      s11, RV_UCTX_S11(sp)
    sw      a4, RV_UCTX_SATP(sp)
    /* Start the run with the status RV_UEXIT_RETURNED, which is zero */
    sw      zero, RV_UCTX_STATUS(sp)
    sw      a5, RV_UCTX_RUNTIME(sp)
    /* Start the run with a zero jvt */
    sw      zero, RV_UCTX_USER_JVT(sp)

    /* Disable interrupts until mret, because the switch to U-mode takes several steps. sp is the top of the M-mode
     * stack of the task. */
    csrci   mstatus, MSTATUS_MIE
    /* Start at the entry function. rv_user_trap_resume replaces mepc if a stop is requested. */
    csrw    mepc, a0
    /* Switch the CPU state to the U-mode code */
    csrw    mscratch, a3
    mv      t0, sp
    jal     rv_user_trap_resume
    li      t0, MSTATUS_MPP
    csrc    mstatus, t0
    li      t0, MSTATUS_MPIE
    csrs    mstatus, t0

    mv      a0, a1
    mv      a1, a2
    li      ra, RV_USER_RETURN_ADDRESS
    /* Clear the registers that hold M-mode values, so that the M-mode values stay hidden from U-mode code. */
    li      gp, 0
    li      tp, 0
    li      t0, 0
    li      t1, 0
    li      t2, 0
    li      s0, 0
    li      s1, 0
    li      a2, 0
    li      a3, 0
    li      a4, 0
    li      a5, 0
    li      a6, 0
    li      a7, 0
    li      s2, 0
    li      s3, 0
    li      s4, 0
    li      s5, 0
    li      s6, 0
    li      s7, 0
    li      s8, 0
    li      s9, 0
    li      s10, 0
    li      s11, 0
    li      t3, 0
    li      t4, 0
    li      t5, 0
    li      t6, 0
    csrrw   sp, mscratch, sp
    mret
    .size esp_privilege_umode_call_code, .-esp_privilege_umode_call_code

/**
 * @brief Resume the caller of esp_privilege_umode_call_code, in M-mode
 *
 * Ends a run. sp points to the top of the M-mode stack of the task. After a return of the entry function or an exit
 * ECALL, a0 holds the returned value.
 */
    .global esp_privilege_umode_return_to_caller
    .type esp_privilege_umode_return_to_caller, @function
esp_privilege_umode_return_to_caller:
    lw      ra, RV_UCTX_RA(sp)
    lw      gp, RV_UCTX_GP(sp)
    lw      tp, RV_UCTX_TP(sp)
    lw      s0, RV_UCTX_S0(sp)
    lw      s1, RV_UCTX_S1(sp)
    lw      s2, RV_UCTX_S2(sp)
    lw      s3, RV_UCTX_S3(sp)
    lw      s4, RV_UCTX_S4(sp)
    lw      s5, RV_UCTX_S5(sp)
    lw      s6, RV_UCTX_S6(sp)
    lw      s7, RV_UCTX_S7(sp)
    lw      s8, RV_UCTX_S8(sp)
    lw      s9, RV_UCTX_S9(sp)
    lw      s10, RV_UCTX_S10(sp)
    lw      s11, RV_UCTX_S11(sp)
    /* RV32 returns a uint64_t in a0 and a1. a0 holds the value of the U-mode code, and a1 holds the status */
    lw      a1, RV_UCTX_STATUS(sp)
    addi    sp, sp, RV_UCTX_SIZE
    ret
    .size esp_privilege_umode_return_to_caller, .-esp_privilege_umode_return_to_caller
