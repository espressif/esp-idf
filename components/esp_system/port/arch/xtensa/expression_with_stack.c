/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <esp_expression_with_stack.h>
#include <setjmp.h>
#include <stddef.h>
#include <string.h>
#include "esp_assert.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

/*
 * State of one esp_execute_shared_stack_function() call. It is kept on the caller's stack,
 * so that the function can be used by several tasks at the same time and can be nested.
 */
typedef struct {
    StackType_t *stack_top;
    shared_stack_function function;
    jmp_buf env;
    void *task_stack;
} shared_stack_ctx_t;

/* These offsets are hardcoded in expression_with_stack_asm.S */
ESP_STATIC_ASSERT(offsetof(shared_stack_ctx_t, stack_top) == 0, "update expression_with_stack_asm.S");
ESP_STATIC_ASSERT(offsetof(shared_stack_ctx_t, function) == 4, "update expression_with_stack_asm.S");
ESP_STATIC_ASSERT(offsetof(shared_stack_ctx_t, env) == 8, "update expression_with_stack_asm.S");

static portMUX_TYPE xtensa_shared_stack_spinlock = portMUX_INITIALIZER_UNLOCKED;

/* Calls ctx->function on ctx->stack_top and then returns by longjmp(ctx->env, 1) */
extern void esp_shared_stack_invoke_function(shared_stack_ctx_t *ctx) __attribute__((noreturn));

static void esp_switch_stack_setup(shared_stack_ctx_t *ctx, StackType_t *stack, size_t stack_size)
{
    //We need also to tweak current task stackpointer to avoid erroneous
    //stack overflow indication, so fills the stack with freertos known pattern:
    memset(stack, 0xa5U, stack_size * sizeof(StackType_t));

    StaticTask_t *current = (StaticTask_t *)xTaskGetCurrentTaskHandle();
    //Then put the fake stack inside of TCB:
    ctx->task_stack = current->pxDummy6;
    current->pxDummy6 = (void *)stack;

    StackType_t *top_of_stack = stack + stack_size;

    //Align stack to a 16byte boundary, as required by CPU specific:
    top_of_stack = (StackType_t *)(((UBaseType_t)(top_of_stack - 16) & ~0xf));

#if CONFIG_FREERTOS_WATCHPOINT_END_OF_STACK
    vPortSetStackWatchpoint(stack);
#endif

    ctx->stack_top = top_of_stack;
}

void esp_execute_shared_stack_function(SemaphoreHandle_t lock, void *stack, size_t stack_size, shared_stack_function function)
{
    assert(lock);
    assert(stack);
    assert(stack_size > 0 && stack_size >= CONFIG_ESP_MINIMAL_SHARED_STACK_SIZE);
    assert(function);

    shared_stack_ctx_t ctx = {
        .function = function,
    };

    xSemaphoreTake(lock, portMAX_DELAY);
    portENTER_CRITICAL(&xtensa_shared_stack_spinlock);
    esp_switch_stack_setup(&ctx, stack, stack_size);
    portEXIT_CRITICAL(&xtensa_shared_stack_spinlock);

    if (setjmp(ctx.env) == 0) {
        esp_shared_stack_invoke_function(&ctx);
    }

    portENTER_CRITICAL(&xtensa_shared_stack_spinlock);
    StaticTask_t *current = (StaticTask_t *)xTaskGetCurrentTaskHandle();

    //Restore current task stack:
    current->pxDummy6 = ctx.task_stack;
#if CONFIG_FREERTOS_WATCHPOINT_END_OF_STACK
    vPortSetStackWatchpoint(current->pxDummy6);
#endif
    portEXIT_CRITICAL(&xtensa_shared_stack_spinlock);

    xSemaphoreGive(lock);
}
