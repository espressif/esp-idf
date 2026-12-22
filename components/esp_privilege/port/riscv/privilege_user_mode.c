/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Exception handler for U-mode code and the registration of the handler at startup */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "esp_assert.h"
#include "soc/soc_caps.h"
#include "riscv/rv_utils.h"
#include "riscv/rvruntime-frames.h"
#include "riscv/encoding.h"
#include "esp_privilege_abi.h"
#include "esp_private/privilege_entry.h"
#include "esp_err.h"
#include "esp_private/startup_internal.h"

/* Checks that ra to t6 (x1 to x31) are consecutive words of the trap frame, so that one copy fills regs[1] to regs[31]
 * of a fault */
ESP_STATIC_ASSERT(offsetof(RvExcFrame, t6) - offsetof(RvExcFrame, ra) == 30 * sizeof(uint32_t), "trap frame layout");

/* Changes a trap frame, so that the trap returns to an M-mode address with the M-mode gp and tp of the task. Clears
 * s0, so that a frame-pointer backtrace of the M-mode code ends. */
static void resume_in_machine_mode(void *frame, void (*address)(void))
{
    RvExcFrame *regs = frame;
    const RvUserCallCtx *context = rv_user_call_ctx_from_frame(frame);
    regs->mepc = (uint32_t)address;
    regs->gp = context->gp;
    regs->tp = context->tp;
    regs->s0 = 0;
    regs->mstatus |= MSTATUS_MPP;
}

/* Ends the run on an exception from U-mode. The exit ECALL and the return of the entry function, which is an
 * instruction page fault at RV_USER_RETURN_ADDRESS, end the run as a return. Any other exception is a fault. */
static void exception_handler(void *frame, uint32_t cause)
{
    RvExcFrame *regs = (RvExcFrame *)frame;
    /* Find the call context from the trap frame, because the domain code controls the user stack pointer. */
    RvUserCallCtx *context = rv_user_call_ctx_from_frame(frame);
    context->user_gp = regs->gp;
    context->user_tp = regs->tp;
    const bool exit_ecall = cause == CAUSE_USER_ECALL && regs->a7 == ESP_PRIVILEGE_ECALL_EXIT;
    const bool entry_returned = cause == CAUSE_FETCH_PAGE_FAULT && regs->mepc == RV_USER_RETURN_ADDRESS;
    if (!exit_ecall && !entry_returned) {
        context->status = RV_UEXIT_FAULT;
#if SOC_ASYNCHRONOUS_BUS_ERROR_MODE
        /* Acknowledge the bus error */
        RV_CLEAR_CSR(MEXSTATUS, MEXSTATUS_BUSEER);
#endif /* SOC_ASYNCHRONOUS_BUS_ERROR_MODE */
        privilege_domain_run_context_t *runtime = context->runtime;
        esp_privilege_umode_domain_fault_t *fault = &runtime->fault;
        fault->cause = cause;
        fault->tval = regs->mtval;
        fault->pc = regs->mepc;
        fault->regs[0] = 0;
        memcpy(&fault->regs[1], &regs->ra, 31 * sizeof(uint32_t));
    }
    /* Resume the task in M-mode, on the M-mode stack, where the task entered U-mode. If the run ended as a return, a0
     * holds the returned value. */
    resume_in_machine_mode(frame, esp_privilege_umode_return_to_caller);
}

ESP_SYSTEM_INIT_FN(init_privilege_user_traps, SECONDARY, BIT(0), 170)
{
    rv_user_trap_set_handler(exception_handler);
    return ESP_OK;
}

void esp_privilege_init_include_func(void)
{
    // Hook to force the linker to keep the init function
}
