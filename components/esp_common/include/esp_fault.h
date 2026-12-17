/*
 * SPDX-FileCopyrightText: 2020-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include "sdkconfig.h"
#include "esp_rom_sys.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Assert a condition is true, in a way that should be resistant to fault injection for
 * single fault attacks.
 *
 * - Evaluates CONDITION three times (condition must have no side effects).
 * - Each evaluation runs in a separate function that is not inlined and that reads the caller's
 *   variables from memory: a GNU C nested function, or in C++ a lambda that captures by reference.
 *   The compiler therefore cannot reuse a value it has already proven. Without this, in
 *
 *       bool valid = check();
 *       if (!valid) { return ESP_FAIL; }
 *       ESP_FAULT_ASSERT(valid);
 *
 *   the compiler knows that valid is true after the "if" and compiles all three evaluations as a
 *   test of the constant true, so a fault that skips the "if" is not detected.
 * - If CONDITION is ever false, a system reset is triggered.
 *
 * @note Place this macro after a "normal" check of CONDITION that will fail with a normal error
 * message. This is the fallback in case a fault injection attack skips or corrupts the result of
 * that check. (Although ensure that an attacker can't use fault injection to skip past the "normal"
 * error message, to avoid this check entirely.)
 *
 * @note A value computed once and stored in a variable is reloaded by each evaluation, but not
 * recomputed. A fault that corrupts the computation itself (for example the return value of
 * check()) is stored before this macro runs and is not detected. Where that matters and the check
 * is cheap, evaluate the check inside CONDITION, e.g. ESP_FAULT_ASSERT(check()).
 *
 * @note If the normal check fully determines the variable, for example a bool built with && or ||
 * (`valid = a && b; if (!valid) return;`) or an equality test, the compiler may store the value it
 * proved instead of computing one, and every evaluation then reloads that constant. In that case,
 * evaluate the check inside CONDITION: ESP_FAULT_ASSERT(a && b). If the check cannot be repeated,
 * declare the variable volatile: each evaluation then reloads the value that was computed, but it
 * is still computed only once (see the note above). Prefer a magic value to a bool for such a
 * variable, so that a corrupted value fails the check.
 *
 * @note C code compiled with Clang has no nested functions, so it uses inline evaluation, and the
 * compiler can reuse a value proven by a preceding check as described above.
 *
 * @note The function that evaluates CONDITION is placed with the object file that contains the
 * assert, and does not inherit IRAM_ATTR from the function that contains it. For code that runs
 * while the flash cache is disabled, place the whole object file in IRAM with a linker fragment
 * (noflash). Do not use this macro in a function that is placed in IRAM on its own, with IRAM_ATTR
 * or with a linker fragment entry for that function, in an object file that is otherwise placed in
 * flash.
 *
 * @note This macro increases binary size and is slow and should be used sparingly.
 *
 * @note This macro does not guarantee fault injection resistance. In particular CONDITION must be
 * chosen carefully - a fault injection attack which sets CONDITION to true will not be detected by
 * this macro. Care must also be taken that an attacker can't use a fault to completely bypass calling
 * whatever function tests ESP_FAULT_ASSERT.
 *
 * @note This is difficult to debug as a failure triggers an instant software reset, and UART output
 * is often truncated (as FIFO is not flushed). Define the ESP_FAULT_ASSERT_DEBUG macro to debug any
 * failures of this macro due to software bugs.
 *
 * @note With GCC at any optimization level other than -O0, the build fails if CONDITION is constant
 * without depending on any variable of the calling function, for example ESP_FAULT_ASSERT(1) or a
 * check of a feature that is disabled in the current configuration. Such a check cannot detect a
 * fault; build it only when the condition is computed at run time. The build does not fail when a
 * variable of the calling function holds a value the compiler has proven (see the note on && above),
 * or a parameter that is constant at every call site.
 *
 * @param CONDITION A condition which will evaluate true unless an attacker used fault injection to skip or corrupt some other critical system calculation.
 *
 */
#if defined(__cplusplus) || (defined(__GNUC__) && !defined(__clang__))
#define ESP_FAULT_ASSERT(CONDITION) do {                                        \
        _ESP_FAULT_EVAL_DEFINE(CONDITION)                                       \
        esp_fault_assert_eval();                                                \
        esp_fault_assert_eval();                                                \
        esp_fault_assert_eval();                                                \
} while(0)
#else
/* C with Clang: no nested functions, so CONDITION is evaluated inline (see the note above) */
#define ESP_FAULT_ASSERT(CONDITION) do {                                        \
        bool esp_fault_assert_chk;                                              \
        asm volatile ("" ::: "memory");                                         \
        esp_fault_assert_chk = (CONDITION);                                     \
        asm volatile ("" : "+r"(esp_fault_assert_chk));                         \
        if(_ESP_FAULT_FAILED(esp_fault_assert_chk)) _ESP_FAULT_RESET();         \
        asm volatile ("" ::: "memory");                                         \
        esp_fault_assert_chk = (CONDITION);                                     \
        asm volatile ("" : "+r"(esp_fault_assert_chk));                         \
        if(_ESP_FAULT_FAILED(esp_fault_assert_chk)) _ESP_FAULT_RESET();         \
        asm volatile ("" ::: "memory");                                         \
        esp_fault_assert_chk = (CONDITION);                                     \
        asm volatile ("" : "+r"(esp_fault_assert_chk));                         \
        if(_ESP_FAULT_FAILED(esp_fault_assert_chk)) _ESP_FAULT_RESET();         \
} while(0)
#endif

/* Internal: build-time check that CONDITION is not known at compile time (GCC, optimized builds) */
#if defined(__GNUC__) && !defined(__clang__) && defined(__OPTIMIZE__)
extern void esp_fault_assert_condition_is_constant(void)
__attribute__((error("ESP_FAULT_ASSERT(): CONDITION is known at compile time here, so this check cannot detect a fault "
                     "(see esp_fault.h)")));
#define _ESP_FAULT_CHECK_NOT_CONST(chk) do {                                    \
        if (__builtin_constant_p(chk)) esp_fault_assert_condition_is_constant(); \
    } while(0)
#else
#define _ESP_FAULT_CHECK_NOT_CONST(chk) do { } while(0)
#endif

/* Internal: true if chk is false. The failure is marked as the expected outcome, as the ROM's
 * ETS_FAULT_ASSERT() does with likely(). */
#define _ESP_FAULT_FAILED(chk) __builtin_expect(!(chk), 1)

/* Internal: defines esp_fault_assert_eval(), which evaluates CONDITION once and triggers a reset
 * if it is false. ESP_FAULT_ASSERT() calls it three times.
 *
 * The function reaches the caller's variables through memory (the nested function's frame
 * pointer, or the lambda's references), and is excluded from inlining and inter-procedural
 * analysis, so each call reloads them. The memory barrier at the start keeps the compiler from
 * turning those loads into values passed in by the caller. Keeping the reset inside the function
 * means each assert has one reset sequence instead of three.
 *
 * __extension__ keeps -Wpedantic from warning that ISO C forbids nested functions. */
#if defined(__cplusplus)
#if defined(__clang__)
#define _ESP_FAULT_EVAL_ATTR __attribute__((noinline))
#else
#define _ESP_FAULT_EVAL_ATTR __attribute__((noipa))
#endif
#define _ESP_FAULT_EVAL_DEFINE(CONDITION)                                       \
        auto esp_fault_assert_eval = [&]() _ESP_FAULT_EVAL_ATTR {               \
            asm volatile ("" ::: "memory");                                     \
            bool esp_fault_assert_chk = (CONDITION);                            \
            _ESP_FAULT_CHECK_NOT_CONST(esp_fault_assert_chk);                   \
            if(_ESP_FAULT_FAILED(esp_fault_assert_chk)) _ESP_FAULT_RESET();     \
        };
#elif defined(__GNUC__) && !defined(__clang__)
#define _ESP_FAULT_EVAL_DEFINE(CONDITION)                                       \
        __extension__ void __attribute__((noipa)) esp_fault_assert_eval(void) { \
            asm volatile ("" ::: "memory");                                     \
            bool esp_fault_assert_chk = (CONDITION);                            \
            _ESP_FAULT_CHECK_NOT_CONST(esp_fault_assert_chk);                   \
            if(_ESP_FAULT_FAILED(esp_fault_assert_chk)) _ESP_FAULT_RESET();     \
        }
#endif

#if CONFIG_IDF_TARGET_ARCH_XTENSA
#define _ESP_FAULT_ILLEGAL_INSTRUCTION asm volatile("ill.n; ill.n; ill.n; ill.n; ill.n; ill.n; ill.n;")
#elif CONFIG_IDF_TARGET_ARCH_RISCV
#define _ESP_FAULT_ILLEGAL_INSTRUCTION asm volatile("unimp; unimp; unimp; unimp; unimp;")
#elif CONFIG_IDF_TARGET_LINUX
#define _ESP_FAULT_ILLEGAL_INSTRUCTION
#else
#error "_ESP_FAULT_ILLEGAL_INSTRUCTION is not defined for this TARGET"
#endif

// Uncomment this macro to get debug output if ESP_FAULT_ASSERT() fails
//
// Note that uncommenting this macro reduces the anti-FI effectiveness
//
//#define ESP_FAULT_ASSERT_DEBUG

/* Internal macro, purpose is to trigger a system reset if an inconsistency due to fault injection
   is detected.

   Illegal instruction opcodes are there as a fallback to crash the CPU in case it doesn't
   reset as expected.
*/
#ifndef ESP_FAULT_ASSERT_DEBUG

#define _ESP_FAULT_RESET()  do {        \
        esp_rom_software_reset_system();       \
        _ESP_FAULT_ILLEGAL_INSTRUCTION; \
    } while(0)

#else // ESP_FAULT_ASSERT_DEBUG

#warning "Enabling ESP_FAULT_ASSERT_DEBUG makes ESP_FAULT_ASSERT() less effective"

#define _ESP_FAULT_RESET()  do {                                        \
        esp_rom_printf("ESP_FAULT_ASSERT %s:%d\n", __FILE__, __LINE__); \
        _ESP_FAULT_ILLEGAL_INSTRUCTION;                                 \
    } while(0)

#endif // ESP_FAULT_ASSERT_DEBUG

#ifdef __cplusplus
}
#endif
