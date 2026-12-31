/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Entry into U-mode code, and run context of U-mode code */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_assert.h"
#include "esp_privilege_umode_domain.h"
#include "esp_private/privilege_trap.h"

typedef int (*esp_privilege_umode_fn_t)(uint32_t arg0, uint32_t arg1);

/* Run context of a run of U-mode code, read and filled in by the trap code. The run context must stay valid, in M-mode
 * memory, until esp_privilege_umode_call_code() returns. */
typedef struct privilege_domain_run_context privilege_domain_run_context_t;

struct privilege_domain_run_context {
    uint32_t *stop;                           /*!< Points to the stop flag, which a stop sets */
    esp_privilege_umode_domain_fault_t fault; /*!< Data of a fault */
};

/**
 * @brief Run a function in U-mode on the calling task
 *
 * @param entry  U-mode entry point
 * @param arg0   First argument passed to entry
 * @param arg1   Second argument passed to entry
 * @param sp     Initial user stack pointer, 16-byte aligned
 * @param satp   satp value of the page tables that the U-mode code runs with. Translations and instruction
 *               fetch must have been flushed on every core since the page tables and the code last changed.
 * @param runtime Run context
 * @return Status of the run in the high word
 *      - RV_UEXIT_RETURNED. The entry function returned or the U-mode code executed the exit ECALL. The low word is the
 *        returned value
 *      - RV_UEXIT_FAULT. An exception ended the run. The run context holds the data of the exception
 *      - RV_UEXIT_STOPPED. A stop ended the run
 */
uint64_t esp_privilege_umode_call_code(esp_privilege_umode_fn_t entry, uint32_t arg0, uint32_t arg1, void *sp,
                                       uint32_t satp, privilege_domain_run_context_t *runtime);

/* M-mode code that ends a run and returns to the caller of esp_privilege_umode_call_code(), implemented in
 * privilege_user_mode_entry.S. */
void esp_privilege_umode_return_to_caller(void);

ESP_STATIC_ASSERT(offsetof(privilege_domain_run_context_t, stop) == RV_URUN_STOP, "assembly stop offset");
/* One unmapped page lies between the highest mapped page and the reserved return page */
ESP_STATIC_ASSERT(RV_USER_RETURN_ADDRESS ==
                  ESP_PRIVILEGE_UMODE_DOMAIN_ADDRESS_LIMIT + ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE,
                  "unmapped page below the reserved return page");
