/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <xtensa_context.h>

/* Offsets of shared_stack_ctx_t fields, see expression_with_stack.c */
#define SHARED_STACK_CTX_STACK_TOP  0
#define SHARED_STACK_CTX_FUNCTION   4
#define SHARED_STACK_CTX_ENV        8

    .extern longjmp
    .text


/* extern void esp_shared_stack_invoke_function(shared_stack_ctx_t *ctx) */

    .globl     esp_shared_stack_invoke_function
    .type       esp_shared_stack_invoke_function,@function
    .align      4
esp_shared_stack_invoke_function:

    #ifndef __XTENSA_CALL0_ABI__
    entry   sp, 16
    l32i    a3, a2, SHARED_STACK_CTX_FUNCTION
    l32i    sp, a2, SHARED_STACK_CTX_STACK_TOP  /* switch to the shared stack */
    movi    a0, 0                       /* this function never returns, terminate backtraces here */
    callx4  a3                          /* call user function */
    addi    a6, a2, SHARED_STACK_CTX_ENV
    movi    a7, 1
    movi    a3, longjmp
    callx4  a3                          /* longjmp(ctx->env, 1): return to the state saved by setjmp() */
    #else
    #error "this code is written for Window ABI"
    #endif
