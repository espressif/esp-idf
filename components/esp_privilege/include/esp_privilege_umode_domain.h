/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ARCH_RISCV
#include "riscv/sv32.h"
#endif /* CONFIG_IDF_TARGET_ARCH_RISCV */

/**
 * @file
 * @brief U-mode domains, which run code in RISC-V user mode (U-mode)
 *
 * A domain runs code that can access only the memory mapped into the domain.
 *
 * @note U-mode domain functions must be called from a task context.
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief U-mode domain handle
 *
 * A domain runs code in U-mode. Its page tables map virtual addresses to the physical
 * memory that the domain code can access. The application creates a domain, maps memory into it region by
 * region, finalizes it, and then runs it from a task.
 */
typedef struct esp_privilege_umode_domain *esp_privilege_umode_domain_handle_t;

/** The domain code can read the mapped memory. */
#define ESP_PRIVILEGE_UMODE_DOMAIN_READ    1u
/** The domain code can write the mapped memory. Requires ESP_PRIVILEGE_UMODE_DOMAIN_READ. */
#define ESP_PRIVILEGE_UMODE_DOMAIN_WRITE   2u
/** The domain code can execute the mapped memory. Cannot be combined with ESP_PRIVILEGE_UMODE_DOMAIN_WRITE. */
#define ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE 4u

#if CONFIG_IDF_TARGET_ARCH_RISCV
/** Page size. Virtual addresses, and the addresses and sizes of mapped memory, are multiples of it. */
#define ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE RISCV_SV32_PAGE_SIZE

/** Highest end of mapped memory, as a virtual address, which is 0xffffe000. The two pages of
 *  ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE bytes above this address are reserved. The entry function returns to the upper
 *  page. The lower page stays unmapped, so that code that runs past the end of the highest mapped page raises an
 *  exception. */
#define ESP_PRIVILEGE_UMODE_DOMAIN_ADDRESS_LIMIT (0u - 2 * ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE)
#endif /* CONFIG_IDF_TARGET_ARCH_RISCV */

/** Entry point and stack of the domain code, in virtual addresses */
typedef struct {
    uint32_t entry;          /**< Address of the entry function. Must be executable and 2-byte aligned, as RISC-V instructions are. */
    uint32_t stack;          /**< Lowest address of the stack. Must be a multiple of
                                  ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE. The page below must be unmapped or mapped
                                  without ESP_PRIVILEGE_UMODE_DOMAIN_WRITE, so that a stack overflow raises an
                                  exception. */
    uint32_t stack_size;     /**< Stack size in bytes. Must be a nonzero multiple of 16, so that the top of the stack is 16-byte aligned, as the RISC-V calling convention requires. */
} esp_privilege_umode_domain_entry_t;

/** Reason why a run of the domain code ended */
typedef enum {
    ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_RETURN, /**< The entry function returned, or the domain code executed the exit ECALL
                                                 (ESP_PRIVILEGE_ECALL_EXIT). */
    ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_FAULT,  /**< The domain code raised an exception. */
    ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP,   /**< esp_privilege_umode_domain_stop() ended the run. */
} esp_privilege_umode_domain_exit_reason_t;

/** Data of an exception that ended a run of the domain code */
typedef struct {
    uint32_t cause;    /**< Exception cause, numbered as in the RISC-V specification. */
    uint32_t tval;     /**< Trap value, such as the faulting address. */
    uint32_t pc;       /**< Program counter of the domain code at the exception. */
    uint32_t regs[32]; /**< Registers x0 to x31 of the domain code at the exception, where regs[0] is 0 and regs[2] is
                            the stack pointer. */
} esp_privilege_umode_domain_fault_t;

/**
 * @brief Result of a run of the domain code
 *
 * esp_privilege_umode_domain_run() fills it in. It tells why the run ended and gives the data for that reason,
 * such as the value that the entry function returned.
 */
typedef struct {
    esp_privilege_umode_domain_exit_reason_t reason; /**< Exit reason of the run. */
    union {
        int32_t value;                            /**< Value returned by the entry function or passed to the exit
                                                       ECALL, for ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_RETURN. */
        esp_privilege_umode_domain_fault_t fault; /**< Data of the exception, for
                                                       ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_FAULT. */
    };
} esp_privilege_umode_domain_result_t;

/**
 * @brief Create a domain
 *
 * Allocates the handle and the page tables of a new domain. esp_privilege_umode_domain_map() adds memory to it.
 *
 * @param[out] domain Handle of the new domain
 * @return
 *      - ESP_OK. The domain was created
 *      - ESP_ERR_INVALID_ARG. The pointer or the calling context is invalid
 *      - ESP_ERR_NO_MEM. Out of memory for the page tables
 */
esp_err_t esp_privilege_umode_domain_create(esp_privilege_umode_domain_handle_t *domain);

/**
 * @brief Map memory provided by the caller into the address space of a domain
 *
 * Makes physical memory accessible to the domain code at a virtual address, with the given permissions.
 * Call this function once for each region of the domain code, such as its code, its data and its stack,
 * before esp_privilege_umode_domain_finalize().
 *
 * The caller does four things with the memory it provides.
 *
 * - Allocates the memory page-aligned, for example with heap_caps_aligned_calloc(), which also clears it.
 * - Writes the code and data into it before esp_privilege_umode_domain_finalize(). Code in external RAM is
 *   written before this call.
 * - Uses each page for one region of one domain.
 * - Frees the memory after esp_privilege_umode_domain_destroy() returns ESP_OK.
 *
 * @note The memory is internal RAM, external RAM or flash, and a region does not span two of them. Flash is
 *       mapped without ESP_PRIVILEGE_UMODE_DOMAIN_WRITE. Memory mapped with ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE is
 *       memory that the CPU can execute from.
 * @note For a region in external RAM mapped with ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE, this function writes the
 *       code back from the cache and invalidates the instruction cache, so the caller does not sync the cache.
 *       Code written into such a region after this call may not be seen by the domain.
 * @note Virtual address, memory and size are multiples of ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE, and a region is at most
 *       4 MiB. The region ends at or below ESP_PRIVILEGE_UMODE_DOMAIN_ADDRESS_LIMIT and is separate from the other regions
 *       of the domain. If the mapping fails, the domain is unchanged.
 *
 * @param[in] domain Domain handle
 * @param[in] virtual_address Virtual address at which the domain code accesses the physical memory
 * @param[in] memory Start of the physical memory
 * @param[in] size Size of the region in bytes
 * @param[in] permissions Combination of ESP_PRIVILEGE_UMODE_DOMAIN_READ, ESP_PRIVILEGE_UMODE_DOMAIN_WRITE and ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE.
 *            ESP_PRIVILEGE_UMODE_DOMAIN_WRITE requires ESP_PRIVILEGE_UMODE_DOMAIN_READ and cannot be combined with
 *            ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE.
 * @return
 *      - ESP_OK. The region was mapped successfully
 *      - ESP_ERR_INVALID_ARG. An address, the size, the memory, the permissions, an overlap or the calling
 *        context is invalid
 *      - ESP_ERR_INVALID_SIZE. The region is larger than 4 MiB
 *      - ESP_ERR_INVALID_STATE. The domain is already finalized
 *      - ESP_ERR_NO_MEM. Out of memory for the page tables
 */
esp_err_t esp_privilege_umode_domain_map(esp_privilege_umode_domain_handle_t domain, uint32_t virtual_address, void *memory,
                                         size_t size, uint32_t permissions);

/**
 * @brief Finish mapping a domain and set its entry point and stack
 *
 * Call after every region is mapped with esp_privilege_umode_domain_map(). It checks these conditions.
 *
 * - The entry point is executable.
 * - The stack is readable, writable and not executable.
 * - The page right below the stack is not writable, so that a stack overflow raises an exception.
 *
 * After this function returns ESP_OK, the memory map of the domain is fixed, and the domain can run.
 *
 * @param[in] domain Domain handle
 * @param[in] start Entry point and stack
 * @return
 *      - ESP_OK. The domain is ready to run
 *      - ESP_ERR_INVALID_ARG. The entry point, the stack, a mapping, a pointer or the calling context is invalid
 *      - ESP_ERR_INVALID_STATE. The domain is already finalized
 *      - Other errors from signalling the other cores. The domain is not finalized.
 */
esp_err_t esp_privilege_umode_domain_finalize(esp_privilege_umode_domain_handle_t domain, const esp_privilege_umode_domain_entry_t *start);

/**
 * @brief Run the domain code on the calling task
 *
 * Calls the entry function with two arguments. Returns when the entry function returns, when the domain code
 * executes the exit ECALL or raises an exception, or when esp_privilege_umode_domain_stop() stops the run.
 * A run of a stopped domain returns at once and reports ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP.
 *
 * @note Do not delete the calling task until this function returns.
 *
 * @param[in] domain Finalized domain handle
 * @param[in] arg0 First argument of the entry function
 * @param[in] arg1 Second argument of the entry function
 * @param[out] result Result of the run. Must stay valid until this function returns.
 *
 * @return
 *      - ESP_OK. The result holds the reason why the run ended
 *      - ESP_ERR_INVALID_ARG. A pointer or the calling context is invalid
 *      - ESP_ERR_INVALID_STATE. The domain is not finalized, or its code is already running and no stop was
 *        requested
 */
esp_err_t esp_privilege_umode_domain_run(esp_privilege_umode_domain_handle_t domain, uint32_t arg0, uint32_t arg1,
                                         esp_privilege_umode_domain_result_t *result);

/**
 * @brief Stop a domain
 *
 * Stops the run of the domain code that is in progress, and can wait for the run to end. The stopped run reports
 * ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP. A stop is final. Every later run of the domain reports
 * ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP without running the domain code.
 *
 * @note The run ends when the task that runs the domain code next takes an interrupt or enters the domain code. The
 *       task needs CPU time for the run to end, so a suspended task must be resumed first.
 * @note A run that ends before the stop takes effect reports its own exit reason.
 * @note The stop stays requested after ESP_ERR_TIMEOUT. Call this function again to wait longer.
 * @note Several tasks can stop the same domain and wait for the end of the run.
 * @note The domain handle must stay valid until this function returns.
 *
 * @param[in] domain Domain handle
 * @param[in] ticks_to_wait Maximum time to wait for the end of the run, in ticks. 0 requests the stop and returns at
 *                          once. portMAX_DELAY waits until the run ends.
 * @return
 *      - ESP_OK. No run is in progress, or the stop was requested successfully with no wait
 *      - ESP_ERR_INVALID_ARG. The pointer or the calling context is invalid
 *      - ESP_ERR_TIMEOUT. The run did not end in time
 */
esp_err_t esp_privilege_umode_domain_stop(esp_privilege_umode_domain_handle_t domain, TickType_t ticks_to_wait);

/**
 * @brief Destroy a domain
 *
 * Removes the address translations of the domain and frees its handle and page tables. The caller must free
 * the mapped memory only after this function returns ESP_OK.
 *
 * @note Must be called when no other task uses the domain handle. The only exception is a run in progress, for which
 *       this function returns ESP_ERR_INVALID_STATE and leaves the domain unchanged.
 *
 * @param[in] domain Domain handle. Invalid after ESP_OK.
 * @return
 *      - ESP_OK. The domain was destroyed
 *      - ESP_ERR_INVALID_ARG. The pointer or the calling context is invalid
 *      - ESP_ERR_INVALID_STATE. A run is in progress
 *      - Other. Flushing translations failed. The domain still exists and destruction can be retried.
 */
esp_err_t esp_privilege_umode_domain_destroy(esp_privilege_umode_domain_handle_t domain);

#ifdef __cplusplus
}
#endif
