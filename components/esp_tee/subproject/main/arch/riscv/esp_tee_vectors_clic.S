/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "soc/soc.h"
#include "soc/soc_caps.h"
#include "soc/clic_reg.h"

#include "riscv/encoding.h"
#include "riscv/csr_clic.h"
#include "riscv/rvruntime-frames.h"
#include "esp_private/vectors_const.h"

#include "esp_tee.h"
#include "esp_tee_intr_defs.h"
#include "sdkconfig.h"

#include "esp_tee_asm_utils.inc"

    .equ panic_from_exception, tee_panic_from_exc
    .equ panic_from_isr, tee_panic_from_isr
    .equ RTNVAL, 0xc0de
    .equ ECALL_U_MODE, 0x8
    .equ ECALL_M_MODE, 0xb
    .equ MCAUSE_EXCCODE_SHIFT, 20

    .global esp_tee_global_interrupt_handler
    .global esp_tee_service_dispatcher
    .global _tee_s_entry
    .global syscall_enter_tee
    .global syscall_exit_tee

    .section .data
    .balign 4

    .global _ns_sp
_ns_sp:
    .word 0

    .global _s_sp
_s_sp:
    .word 0

    .global _s_intr_thresh
_s_intr_thresh:
    .word 0

    .global _ns_sp_min
_ns_sp_min:
    .word 0

    .global _ns_sp_max
_ns_sp_max:
    .word 0

    .global _ns_int_rtn
_ns_int_rtn:
    .word 0

    .global _s_svc_lock
_s_svc_lock:
    .word 0

    .section .exception_vectors.text, "ax"

    /* Exception handler. */
    .global _tee_exception_handler
    .global _tee_panic_handler
    .type _tee_panic_handler, @function
_tee_exception_handler:
    /* Backup t0 before using it */
    csrw    mscratch, t0

    /* Check whether the exception is an M-mode/U-mode ecall */
    csrr    t0, mcause
    slli    t0, t0, MCAUSE_EXCCODE_SHIFT
    srli    t0, t0, MCAUSE_EXCCODE_SHIFT
    addi    t0, t0, -ECALL_M_MODE
    beqz    t0, _machine_ecall              /* M-mode ecall */
    addi    t0, t0, (ECALL_M_MODE - ECALL_U_MODE)
    beqz    t0, _user_ecall                 /* U-mode ecall */

    /* Validate a U-mode-origin sp before the handler stores/dumps through it */
    VALIDATE_REE_SP RV_STK_FRMSZ, t0

    /* Restore t0 */
    csrr    t0, mscratch

_tee_panic_handler:
    /* Not an ecall, proceed to the panic handler */
    /* Allocate space on the stack and store general purpose registers */
    save_general_regs RV_STK_FRMSZ

    /* As gp register is not saved by the macro, save it here */
    sw      gp, RV_STK_GP(sp)

    /* Same goes for the SP value before trapping */
    addi    t0, sp, RV_STK_FRMSZ /* restore sp with the value when trap happened */

    /* Save CSRs */
    sw      t0, RV_STK_SP(sp)
    save_mepc
    save_mcsr

    /* Keep mcause in s0, only the exception code and interrupt bit are relevant */
    csrr  s0, mcause
    li    t1, VECTORS_MCAUSE_INTBIT_MASK | VECTORS_MCAUSE_REASON_MASK
    and   s0, s0, t1

    /* Call panic_from_exception(sp) or panic_from_isr(sp)
     * depending on whether we have a pseudo excause or not.
     * If mcause's highest bit is 1, then an interrupt called this routine,
     * so we have a pseudo excause. Else, it is due to a exception, we don't
     * have an pseudo excause */
    mv      a0, sp
    mv      a1, s0
    /* Branches instructions don't accept immediates values, so use t1 to
     * store our comparator */
    li      t0, 0x80000000
    bgeu    a1, t0, _call_panic_handler
    sw      a1, RV_STK_MCAUSE(sp)
    /* exception_from_panic never returns */
    jal     panic_from_exception
    /* We arrive here if the exception handler has returned. */
    j       _return_from_exception

_call_panic_handler:
    /* Remove highest bit from mcause (a1) register and save it in the
     * structure */
    not     t0, t0
    and     a1, a1, t0
#if CONFIG_SOC_INT_CLIC_SUPPORTED
    /* When CLIC is supported, external interrupts are shifted by 16, deduct this difference from mcause */
    add   a1, a1, -16
#endif // CONFIG_SOC_INT_CLIC_SUPPORTED
    sw      a1, RV_STK_MCAUSE(sp)
    jal     panic_from_isr

    /* We arrive here if the exception handler has returned. This means that
     * the exception was handled, and the execution flow should resume.
     * Restore the registers and return from the exception.
     */
_return_from_exception:
    restore_mepc
    /* MTVEC and SP are assumed to be unmodified.
     * MSTATUS, MHARTID, MTVAL are read-only and not restored. */
    lw      gp, RV_STK_GP(sp)
    restore_general_regs RV_STK_FRMSZ
    mret

    /* Fault if the sp given by the REE is found to be out-of-bounds */
_tee_sp_reject:
    csrr    t0, mscratch
    la      sp, _tee_stack
    j       _tee_panic_handler

    /* Panic-interrupt entry: validate a U-mode-origin sp like the exception path */
    .global _tee_panic_intr_handler
_tee_panic_intr_handler:
    csrw    mscratch, t0
    VALIDATE_REE_SP RV_STK_FRMSZ, t0
    csrr    t0, mscratch
    j       _tee_panic_handler

    .size  _tee_exception_handler, .-_tee_exception_handler

    /* ECALL handler. */
    .type _ecall_handler, @function
_ecall_handler:
    /* M-mode ecall handler */
_machine_ecall:
    /* Enable the U-mode delegation of all interrupts */
    li      t0, INTMTX_SIG_IDX_ASSERT_IN_SEC_REG
    sw      zero, 0(t0)
    fence
    /* Verify the above */
_1:
    lw      t1, 0(t0)
    bnez    t1, _1

    /* Set the privilege mode to transition to after mret to U-mode  */
    li      t0, MSTATUS_MPP
    csrc    mstatus, t0

    /* Check whether this is the first M-mode ecall (see esp_tee_init) and skip context restoration */
    lui     t0, ESP_TEE_M2U_SWITCH_MAGIC
    beq     a1, t0, _skip_ctx_restore

    /* The secure service has returned - the REE may issue the next one */
    SVC_LOCK_RELEASE t0

    /* Check if we need to restore the MINTTHRESH register */
    la      t0, _s_intr_thresh
    lw      t1, 0(t0)
    beqz    t1, _skip_thresh_restore     # if saved threshold == 0, skip

    /* Restore MINTTHRESH_CSR */
    sw      zero, 0(t0)
    csrw    MINTTHRESH_CSR, t1

_skip_thresh_restore:
    /* Backup the A0 register
     * This point is reached after an ecall is triggered after executing the secure service.
     * The A0 register contains the return value of the corresponding service.
     * After restoring the entire register context, we assign A0 the value back to the return value. */
    csrw    mscratch, a0

    /* NOTE: C call (saves ra on the stack); run it on the TEE stack */
    call syscall_exit_tee

    STACK_GUARD_PRE_SWITCH t3 0

    /* Switching back to the saved REE stack */
    la      t0, _ns_sp
    lw      sp, 0(t0)

    STACK_GUARD_POST_SWITCH t3 1 _ns_sp_min _ns_sp_max
    fence

    restore_general_regs
    csrrw   a0, mscratch, zero

_skip_ctx_restore:
    /* Copy the ra register to mepc which contains the user app entry point (i.e. call_start_cpu0) */
    csrw    mepc, ra

    /* Jump to the REE */
    mret

    /* U-mode ecall handler */
_user_ecall:
    /* Check whether we are returning after servicing an U-mode interrupt */
    li      t0, NS_INT_RTN_MAGIC
    bne     a0, t0, _svc_call_enter
    la      t0, _ns_int_rtn
    lw      t0, 0(t0)
    bnez    t0, _rtn_from_ns_int

_svc_call_enter:
    /* Reject an sp whose frame would be out-of-bounds */
    VALIDATE_REE_SP CONTEXT_SIZE, t0, 0

    /* Restore t0 */
    csrr    t0, mscratch

    /* This point is reached when a secure service call is issued from the REE */
    /* Save register context and mepc */
    save_general_regs
    save_mepc

    /* Claim the TEE before touching any of its state */
    SVC_LOCK_ACQUIRE t0, _svc_call_reject

    # Check if REE is in a critical section
    csrr    t0, UINTTHRESH_CSR      # t0 = current UINTTHRESH
    /* NOTE: REE level = max(UINTTHRESH, UIL): an REE ISR taken in U-mode runs at UIL with UINTTHRESH 0 */
    csrr    t1, UINTSTATUS_CSR
    andi    t1, t1, UINTSTATUS_UIL_V
    bgeu    t0, t1, 1f
    mv      t0, t1
1:
    beqz    t0, _process_ecall      # if threshold == 0 -> continue

    # Save current MINTTHRESH and mirror UINTTHRESH into MINTTHRESH
    csrr    t1, MINTTHRESH_CSR      # t1 = current MINTTHRESH
    la      t2, _s_intr_thresh
    sw      t1, 0(t2)               # save old MINTTHRESH
    csrw    MINTTHRESH_CSR, t0      # set MINTTHRESH = UINTTHRESH

_process_ecall:
    /* Save the U-mode (i.e. REE) stack pointer */
    la      t0, _ns_sp
    sw      sp, 0(t0)

    STACK_GUARD_PRE_SWITCH t3 1 _ns_sp_min _ns_sp_max

    /* Switch to the M-mode (i.e. TEE) stack */
    la      sp, _tee_stack

    STACK_GUARD_POST_SWITCH t3 0 _tee_stack_bottom _tee_stack

    /* Load the TEE entry point (see _tee_s_entry) in the mepc */
    la      t0, _tee_s_entry
    csrw    mepc, t0

    /* Disable the U-mode delegation of all interrupts */
    li      t0, INTMTX_SIG_IDX_ASSERT_IN_SEC_REG
    li      t1, TEE_PASS_INUM + CLIC_EXT_INTR_NUM_OFFSET
    sw      t1, 0(t0)
    fence
    /* Verify the above */
_2:
    lw      t2, 0(t0)
    bne     t2, t1, _2

    /* Set the privilege mode to transition to after mret to M-mode  */
    li      t0, MSTATUS_MPP
    csrs    mstatus, t0

    /* NOTE: keep the service arguments (a0/a1) across the C call in the (saved) s7/s8 */
    mv      s7, a0
    mv      s8, a1
    call    syscall_enter_tee
    mv      a0, s7
    mv      a1, s8

    mret

    /* This point is reached after servicing a U-mode interrupt occurred
     * while executing a secure service */
_rtn_from_ns_int:
    /* Consume the U-mode-interrupt-return sentinel (checked in _user_ecall). */
    la      t0, _ns_int_rtn
    sw      zero, 0(t0)

    /* Disable the U-mode interrupt delegation */
    li      t0, INTMTX_SIG_IDX_ASSERT_IN_SEC_REG
    li      t1, TEE_PASS_INUM + CLIC_EXT_INTR_NUM_OFFSET
    sw      t1, 0(t0)
    fence
    /* Verify the above */
_3:
    lw      t2, 0(t0)
    bne     t2, t1, _3

    STACK_GUARD_PRE_SWITCH t3 0

    /* Restore the secure stack pointer */
    la      t0, _s_sp
    lw      sp, 0(t0)

    STACK_GUARD_POST_SWITCH t3 0 _tee_stack_bottom _tee_stack

    /* Set the privilege mode to transition to after mret to M-mode */
    li      t0, MSTATUS_MPP
    csrs    mstatus, t0

    call syscall_enter_tee

    /* Restore register context and resume the secure service */
    restore_mepc
    restore_general_regs

    mret

    /* Discard a service call that arrived while another one was active */
_svc_call_reject:
    addi    sp, sp, CONTEXT_SIZE    /* t0 is the only register clobbered past the context save */
    csrr    t0, mepc
    addi    t0, t0, 4               /* resume the REE after its ecall */
    csrw    mepc, t0
    csrr    t0, mscratch
    li      a0, -1
    mret

    .size  _ecall_handler, .-_ecall_handler

    /* This is the interrupt handler for the U-mode interrupts.
     * It saves the registers on the stack, re-enables the interrupt delegation,
     * then jumps to the U-mode global interrupt handler, */
    .global _tee_ns_intr_handler
    .type _tee_ns_intr_handler, @function
_tee_ns_intr_handler:
    /* Start by saving the general purpose registers and the PC value before
     * the interrupt happened. */
    save_general_regs
    save_mepc

    /* Though it is not necessary we save GP and SP here.
     * SP is necessary to help GDB to properly unwind
     * the backtrace of threads preempted by interrupts (OS tick etc.).
     * GP is saved just to have its proper value in GDB. */
    /* As gp register is not saved by the macro, save it here */
    sw      gp, RV_STK_GP(sp)
    /* Same goes for the SP value before trapping */
    addi    t0, sp, CONTEXT_SIZE /* restore sp with the value when interrupt happened */
    /* Save SP */
    sw      t0, RV_STK_SP(sp)

    /*
     * NOTE: Since this is a delegated U-mode interrupt routed through M-mode, the U-mode CSRs
     * (like ucause, uintstatus, and uintthresh) are not automatically populated by hardware.
     *
     * To correctly simulate the U-mode interrupt context, we must explicitly update:
     * - ucause: to reflect the interrupt source (including EXCCODE, INTBIT, and PIE).
     * - uintthresh: to the level of the interrupt being serviced.
     *
     * uintstatus is read-only and will be zero in this scenario.
     * However, CLIC uses max(uintstatus.uil, uintthresh.th) to determine active interrupt level.
     * So, setting uintthresh to the current interrupt level ensures that only higher-priority
     * U-mode interrupts can preempt while this one is being handled.
     */
    /* Pass the interrupt ID to be serviced to U-mode */
    li      t2, INTMTX_SEC_STATUS_REG
    lw      t0, 0(t2)
    li      t1, 0

_find_intr_loop:
    and     t2, t0, 1
    bnez    t2, _found_intr
    srai    t0, t0, 1
    addi    t1, t1, 1
    bnez    t0, _find_intr_loop

    /* should not reach here */
    li      t1, -1
    unimp
_found_intr:
    addi    t6, t1, CLIC_EXT_INTR_NUM_OFFSET

    /* Update ucause */
    csrr    t0, ucause
    /* Clear the cause and UPIL fields */
    li      t1, ~(VECTORS_MCAUSE_REASON_MASK | (UCAUSE_UPIL_V << UCAUSE_UPIL_S))
    and     t0, t0, t1
    /* Set UPIL to the current REE interrupt level (uil), restored by uret on ISR exit */
    csrr    t1, UINTSTATUS_CSR
    andi    t1, t1, UINTSTATUS_UIL_V
    slli    t1, t1, UCAUSE_UPIL_S
    or      t0, t0, t1
    /* Set the interrupt ID as the cause, along with the interrupt bit */
    or      t0, t0, t6
    li      t1, VECTORS_MCAUSE_INTBIT_MASK
    or      t0, t0, t1
    csrw    ucause, t0

    /* Update the new the U-mode interrupt threshold */
    li      t1, DR_REG_CLIC_CTRL_BASE
    slli    t2, t6, 2
    add     t1, t1, t2
    lw      t2, 0(t1)
    fence
    srli    t2, t2, CLIC_INT_CTL_S
    csrw    UINTTHRESH_CSR, t2

    /* Enable the U-mode interrupt delegation */
    li      t0, INTMTX_SIG_IDX_ASSERT_IN_SEC_REG
    sw      zero, 0(t0)
    fence
    /* Verify the above */
_4:
    lw      t1, 0(t0)
    bnez    t1, _4

    /* For U-mode interrupts, we use mret to switch to U-mode after executing the below steps - */
    /* Disable the U-mode global interrupts */
    csrci    ustatus, USTATUS_UIE

    /* Configure `uepc` with the U-mode ecall handler (see u2m_switch) so that we can
     * return to M-mode after handling the interrupt */
    la      t0, esp_tee_app_config
    lw      t1, ESP_TEE_CFG_OFFS_NS_ENTRY_ADDR(t0)
    csrw    uepc, t1

    /* Set the program counter to the U-mode global interrupt handler (see _interrupt_handler) */
    lw      t1, ESP_TEE_CFG_OFFS_NS_INTR_HANDLER(t0)
    csrw    mepc, t1

    /* Set the privilege mode to transition to after mret to U-mode */
    li      t1, MSTATUS_MPP
    csrc    mstatus, t1

    /* Save the current secure stack pointer */
    la     t0, _s_sp
    sw     sp, 0(t0)

    /* NOTE: C call (saves ra on the stack); run it on the TEE stack */
    call syscall_exit_tee

    STACK_GUARD_PRE_SWITCH t3 0

    /* Switch to the saved U-mode stack */
    la     t1, _ns_sp
    lw     sp, 0(t1)
    fence

    /* Set a flag to identify the next U2M switch would be after handling a U-mode interrupt */
    la      t0, _ns_int_rtn
    li      t1, RTNVAL
    sw      t1, 0(t0)

    STACK_GUARD_POST_SWITCH t3 1 _ns_sp_min _ns_sp_max

    /* Place magic bytes in all the general registers */
    store_magic_general_regs

    mret

    .size  _tee_ns_intr_handler, .-_tee_ns_intr_handler

    /* This is the interrupt handler for the M-mode interrupts.
     * It saves the registers on the stack, prepares for interrupt nesting,
     * re-enables the interrupts, then jumps to the C dispatcher in esp_tee_intr.c. */
    .global _tee_s_intr_handler
    .type _tee_s_intr_handler, @function
_tee_s_intr_handler:
    /* Check sp if trapped from U-mode */
    csrw    mscratch, t0
    VALIDATE_REE_SP RV_STK_FRMSZ, t0
    csrr    t0, mscratch                                 /* restore the preempted t0 */

    /* Start by saving the general purpose registers and the PC value before
     * the interrupt happened. */
    save_general_regs RV_STK_FRMSZ
    save_mepc

    /* Though it is not necessary we save GP and SP here.
     * SP is necessary to help GDB to properly unwind
     * the backtrace of threads preempted by interrupts (OS tick etc.).
     * GP is saved just to have its proper value in GDB. */
    /* As gp register is not saved by the macro, save it here */
    sw      gp, RV_STK_GP(sp)
    /* Same goes for the SP value before trapping */
    addi    t0, sp, RV_STK_FRMSZ /* restore sp with the value when interrupt happened */
    /* Save SP */
    sw      t0, RV_STK_SP(sp)

    /* Check if the interrupt source is related to an APM exception */
    /* Define the addresses of the registers */
    li      t0, INTMTX_STATUS_REG_0
    /* Load the values from the registers */
    lw      t1, 0(t0)
    /* Define the masks */
    li      t2, TEE_SECURE_INT_APM_MASK_0
    /* Apply the masks */
    and     t1, t1, t2
    /* Check if any of the masked bits are set */
    bnez    t1, _save_reg_ctx

    /* Repeat for the other status register */
    li      t0, INTMTX_STATUS_REG_1
    lw      t1, 0(t0)
    li      t2, TEE_SECURE_INT_APM_MASK_1
    and     t1, t1, t2
    bnez    t1, _save_reg_ctx

    /* Continue normal execution */
    j       _continue

_save_reg_ctx:
    /* Save CSR context here */
    save_mcsr
    /* NOTE: With ESP-TEE, since APM violations trigger a panic, it's safe to use the mscratch
     * register to pass on the stack pointer to the APM violation handler */
    csrw    mscratch, sp
    j       _intr_hdlr_exec

_continue:
    /* Before doing anything preserve the stack pointer */
    mv      s11, sp

    /* NOTE: Cannot use the stack-guard macros here because they expect
     * static symbols, not register-based bounds. */
#if CONFIG_ESP_SYSTEM_HW_STACK_GUARD
    /* Check if stack monitoring is enabled */
    ESP_HW_STACK_GUARD_MONITOR_QUERY_CUR_CORE t2 t3
    beqz    t3, 1f

    /* Save the REE stack guard bounds in s9/s10 (callee-saved registers) */
    ESP_HW_STACK_GUARD_GET_BOUNDS_CUR_CORE t2 s9 s10
    /* Stop the stack monitoring */
    ESP_HW_STACK_GUARD_MONITOR_STOP_CUR_CORE t0 t1
    fence
1:
#endif

    /* Switch to the TEE interrupt stack */
    la      sp, _tee_intr_stack

    STACK_GUARD_POST_SWITCH t3 0 _tee_intr_stack_bottom _tee_intr_stack
    fence

    /* If this is a non-nested interrupt, SP now points to the interrupt stack */

    /* Before dispatch c handler, restore interrupt to enable nested intr */
    csrr    s1, mcause
    csrr    s2, mstatus

    /* TODO: [IDF-9972] Nested interrupts are not supported yet */
    # csrsi   mstatus, MSTATUS_MIE
    # /* MIE set. Nested interrupts can now occur */

    #ifdef CONFIG_PM_TRACE
    li      a0, 0       /* = ESP_PM_TRACE_IDLE */
    #if SOC_CPU_CORES_NUM == 1
    li      a1, 0       /* No need to check core ID on single core hardware */
    #else
    csrr    a1, mhartid
    #endif
    la      t0, esp_pm_trace_exit
    jalr    t0          /* absolute jump, avoid the 1 MiB range constraint */
    #endif

    #ifdef CONFIG_PM_ENABLE
    la      t0, esp_pm_impl_isr_hook
    jalr    t0          /* absolute jump, avoid the 1 MiB range constraint */
    #endif

_intr_hdlr_exec:
    /* call the C dispatcher */
    mv      a0, sp      /* argument 1, stack pointer */
    mv      a1, s1      /* argument 2, interrupt number (mcause) */
    /* mask off the interrupt flag of mcause */
    li      t0, VECTORS_MCAUSE_REASON_MASK
    and     a1, a1, t0

    jal     esp_tee_global_interrupt_handler

    /* TODO: [IDF-9972] Nested interrupts are not supported yet */
    # csrci   mstatus, MSTATUS_MIE
    # /* MIE cleared. Nested interrupts are disabled */

    /* restore the rest of the registers */
    csrw    mcause, s1
    csrw    mstatus, s2

    STACK_GUARD_PRE_SWITCH t3 0

    /* Restoring the stack pointer */
    mv      sp, s11

    /* NOTE: Cannot use the stack-guard macros here because they expect
     * static symbols, not register-based bounds. */
#if CONFIG_ESP_SYSTEM_HW_STACK_GUARD
    /* Check if stack monitoring was enabled (using saved state from t3) */
    beqz    t3, 2f  # Skip if monitoring was not enabled

    /* Restore the REE stack bounds from s9/s10 (callee-saved registers) */
    ESP_HW_STACK_GUARD_SET_BOUNDS_CUR_CORE t2 s9 s10
    /* Resume stack monitoring */
    ESP_HW_STACK_GUARD_MONITOR_START_CUR_CORE t0 t1
2:
#endif

    restore_mepc
    restore_general_regs RV_STK_FRMSZ
    /* exit, this will also re-enable the interrupts */
    mret

    .size  _tee_s_intr_handler, .-_tee_s_intr_handler

    .section .text, "ax"

    .balign  4
    .type _tee_s_entry, @function
_tee_s_entry:
    /* Jump to the secure service dispatcher */
    jal     esp_tee_service_dispatcher

    /* Fire an M-ecall */
    mv      a1, zero
    ecall
    fence

    .size  _tee_s_entry, .-_tee_s_entry
