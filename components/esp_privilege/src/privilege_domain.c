/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* U-mode domain API. Creates domains, maps the memory provided by the caller into their page tables,
 * checks the entry point and the stack, runs the domain code on the calling task, stops runs and destroys domains. */

#include <assert.h>
#include <inttypes.h>
#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "riscv/rv_utils.h"
#include "esp_privilege_umode_domain.h"
#include "esp_private/privilege_domain_address_space.h"
#include "esp_private/privilege_entry.h"

#define DOMAIN_PERMISSIONS (ESP_PRIVILEGE_UMODE_DOMAIN_READ | ESP_PRIVILEGE_UMODE_DOMAIN_WRITE | ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE)
/* Largest region, which needs at most two second-level page tables */
#define DOMAIN_MAX_REGION_SIZE (4u * 1024 * 1024)

static const char *TAG = "esp_privilege";

struct esp_privilege_umode_domain {
    privilege_domain_address_space_t *space;  /*!< Address space of the domain, with its page tables */
    esp_privilege_umode_domain_entry_t start; /*!< Entry point and stack */
    bool finalized;                           /*!< The memory map is fixed, and the domain can run */
    uint32_t stop;                            /*!< Set to 1 by the first stop and never cleared. Ends the run in
                                                   progress and every later run */
    SemaphoreHandle_t lock;                   /*!< Mutex that a run holds until the run ends */
    StaticSemaphore_t lock_storage;           /*!< Storage of the mutex */
};

/* The esp_privilege_umode_domain API allocates, blocks and signals other cores, so it needs a task with interrupts
 * enabled. MIE is checked directly, because the IDF interrupt-mask API reports individual
 * sources. */
static bool domain_in_task_context(void)
{
    return !xPortInIsrContext() && xPortCanYield() &&
           (RV_READ_CSR(mstatus) & MSTATUS_MIE) != 0 &&
           xTaskGetSchedulerState() == taskSCHEDULER_RUNNING &&
           RV_READ_CSR(medeleg) == 0 && RV_READ_CSR(mideleg) == 0;
}

/* The address is in memory that the cache maps from flash, which the domain code can only read and execute */
static bool in_flash(const void *p)
{
    return (intptr_t)p >= SOC_DROM_LOW && (intptr_t)p < SOC_DROM_HIGH;
}

/* The domain code can use the memory with the permissions. The memory is internal RAM, external RAM through
 * the cache, or flash through the cache, and does not span two of them. */
static bool usable_memory(const void *memory, size_t size, uint32_t permissions)
{
    const void *last = (const uint8_t *)memory + (size - 1);
    const bool internal = esp_ptr_internal(memory) && esp_ptr_internal(last);
    const bool external_ram = esp_ptr_external_ram(memory) && esp_ptr_external_ram(last);
    const bool flash = in_flash(memory) && in_flash(last);
    if (!internal && !external_ram && !(flash && !(permissions & ESP_PRIVILEGE_UMODE_DOMAIN_WRITE))) {
        return false;
    }
    return !(permissions & ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE) || (esp_ptr_executable(memory) && esp_ptr_executable(last));
}

/* Syncs the caches so that the domain code sees what the CPU wrote into memory that it maps. Call this
 * whenever memory is mapped or changes permissions, after the caller wrote it.
 *
 * External RAM: instruction fetch bypasses the data cache, which all cores share, so code is written back
 * from the data cache, and stale instructions of earlier users of the memory are dropped from the
 * instruction cache of every core. Data needs nothing: U-mode reads it through the same data cache.
 * Internal RAM is not cached, and flash is read-only.
 *
 * valid_region() checked that the memory is page-aligned and does not wrap, so esp_cache_msync() cannot fail
 * for memory in external RAM. */
static void cache_sync(void *memory, size_t size, uint32_t permissions)
{
    if (!(permissions & ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE) || !esp_ptr_external_ram(memory)) {
        return;
    }
    esp_err_t err = esp_cache_msync(memory, size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    assert(err == ESP_OK);
    err = esp_cache_msync(memory, size, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST);
    assert(err == ESP_OK);
    (void)err;
}

/* Checks the region of esp_privilege_umode_domain_map() */
static bool valid_region(uint32_t virtual_address, const void *memory, size_t size, uint32_t permissions)
{
    if (size == 0 || ((virtual_address | (uintptr_t)memory | size) & (ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE - 1))) {
        return false;
    }
    /* The region ends at or below ESP_PRIVILEGE_UMODE_DOMAIN_ADDRESS_LIMIT, and its memory does not wrap around */
    if ((uint64_t)virtual_address + size > ESP_PRIVILEGE_UMODE_DOMAIN_ADDRESS_LIMIT || size - 1 > UINTPTR_MAX - (uintptr_t)memory) {
        return false;
    }
    if (!permissions || (permissions & ~DOMAIN_PERMISSIONS)) {
        return false;
    }
    /* Writable memory is readable and never executable */
    const bool writable = permissions & ESP_PRIVILEGE_UMODE_DOMAIN_WRITE;
    if (writable && (!(permissions & ESP_PRIVILEGE_UMODE_DOMAIN_READ) || (permissions & ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE))) {
        return false;
    }
    return usable_memory(memory, size, permissions);
}

/* Checks the entry point and the stack of esp_privilege_umode_domain_finalize() before the page tables are read */
static bool valid_start(const esp_privilege_umode_domain_entry_t *start)
{
    /* RISC-V instructions are 2-byte aligned. The stack starts at a page, and its size keeps the top of the stack
     * 16-byte aligned, as the calling convention requires. */
    if ((start->entry & 1) || (start->stack & (ESP_PRIVILEGE_UMODE_DOMAIN_PAGE_SIZE - 1)) || (start->stack_size & 15)) {
        return false;
    }
    return start->stack_size != 0 && start->stack_size <= UINT32_MAX - start->stack;
}

esp_err_t esp_privilege_umode_domain_create(esp_privilege_umode_domain_handle_t *domain)
{
    if (!domain || !domain_in_task_context()) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The handle and the page tables are the bookkeeping of the domain, so they are allocated here */
    esp_privilege_umode_domain_handle_t created = heap_caps_calloc(1, sizeof(*created), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!created) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = privilege_domain_address_space_create(&created->space);
    if (err != ESP_OK) {
        heap_caps_free(created);
        return err;
    }
    created->lock = xSemaphoreCreateMutexStatic(&created->lock_storage);
    *domain = created;
    return ESP_OK;
}

esp_err_t esp_privilege_umode_domain_map(esp_privilege_umode_domain_handle_t domain, uint32_t virtual_address, void *memory, size_t size,
                                         uint32_t permissions)
{
    if (!domain || !memory || !domain_in_task_context()) {
        return ESP_ERR_INVALID_ARG;
    }
    if (size > DOMAIN_MAX_REGION_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!valid_region(virtual_address, memory, size, permissions)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (domain->finalized) {
        return ESP_ERR_INVALID_STATE;
    }
    cache_sync(memory, size, permissions);
    esp_err_t err = privilege_domain_address_space_map(domain->space, virtual_address, size, (uintptr_t)memory, permissions);
    /* The page tables refuse a range that overlaps a region of the domain */
    return err == ESP_ERR_INVALID_STATE ? ESP_ERR_INVALID_ARG : err;
}

esp_err_t esp_privilege_umode_domain_finalize(esp_privilege_umode_domain_handle_t domain, const esp_privilege_umode_domain_entry_t *start)
{
    if (!domain || !start || !domain_in_task_context() || !valid_start(start)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (domain->finalized) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    /* The entry point is executable, and the stack is readable and writable */
    if (!privilege_domain_address_space_check(domain->space, start->entry, 2, ESP_PRIVILEGE_UMODE_DOMAIN_EXECUTE) ||
            !privilege_domain_address_space_check(domain->space, start->stack, start->stack_size,
                                                  ESP_PRIVILEGE_UMODE_DOMAIN_READ | ESP_PRIVILEGE_UMODE_DOMAIN_WRITE)) {
        err = ESP_ERR_INVALID_ARG;
    }
    /* A stack overflow must raise an exception, so U-mode code must not be able to write right below its stack */
    if (err == ESP_OK && start->stack != 0 &&
            privilege_domain_address_space_check(domain->space, start->stack - 1, 1, ESP_PRIVILEGE_UMODE_DOMAIN_WRITE)) {
        err = ESP_ERR_INVALID_ARG;
    }
    /* Page tables and executable pages do not change after finalization, so address translation and
     * instruction fetch on every core are synchronized once here instead of on each entry to U-mode. */
    if (err == ESP_OK) {
        err = privilege_domain_address_space_flush_all_cores(NULL);
    }
    if (err == ESP_OK) {
        domain->start = *start;
        domain->finalized = true;
    }
    return err;
}

esp_err_t esp_privilege_umode_domain_run(esp_privilege_umode_domain_handle_t domain, uint32_t arg0, uint32_t arg1,
                                         esp_privilege_umode_domain_result_t *result)
{
    if (!domain || !result || !domain_in_task_context()) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!domain->finalized) {
        return ESP_ERR_INVALID_STATE;
    }
    /* A domain has one stack, so only one run at a time can use the domain. The run holds the mutex until it ends. A
     * second run and a destroy see that the domain is in use, and a stop can wait for the end of the run. */
    const bool taken = xSemaphoreTake(domain->lock, 0) == pdTRUE;
    memset(result, 0, sizeof(*result));
    if (!taken) {
        /* The mutex is held by another run, or for a moment by a stop that waited */
        if (!__atomic_load_n(&domain->stop, __ATOMIC_RELAXED)) {
            return ESP_ERR_INVALID_STATE;
        }
        result->reason = ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP;
        return ESP_OK;
    }
    privilege_domain_run_context_t context = {
        .stop = &domain->stop,
    };
    /* Runs the entry function in U-mode on this task and returns when the run ends */
    uint64_t returned = esp_privilege_umode_call_code((esp_privilege_umode_fn_t)domain->start.entry, arg0, arg1,
                                                      (void *)(domain->start.stack + domain->start.stack_size),
                                                      privilege_domain_address_space_satp(domain->space), &context);
    switch (returned >> 32) {
    case RV_UEXIT_FAULT:
        result->reason = ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_FAULT;
        result->fault = context.fault;
        ESP_LOGE(TAG, "Run of domain %p ended: exception cause %" PRIu32 ", pc 0x%08" PRIx32 ", sp 0x%08" PRIx32
                 ", tval 0x%08" PRIx32, domain, result->fault.cause, result->fault.pc, result->fault.regs[2],
                 result->fault.tval);
        break;
    case RV_UEXIT_STOPPED:
        result->reason = ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_STOP;
        break;
    default:
        result->reason = ESP_PRIVILEGE_UMODE_DOMAIN_EXIT_RETURN;
        result->value = (int32_t)returned;
        break;
    }
    /* Last access of the run to the domain, because another task can destroy the domain once the mutex is given */
    xSemaphoreGive(domain->lock);
    return ESP_OK;
}

esp_err_t esp_privilege_umode_domain_destroy(esp_privilege_umode_domain_handle_t domain)
{
    if (!domain || !domain_in_task_context()) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(domain->lock, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Stale translations are flushed on every core before the page tables are freed and the caller may free
     * the memory they map. */
    esp_err_t err = privilege_domain_address_space_flush_all_cores(domain->space);
    /* A task gives a mutex that it holds before the mutex is deleted */
    xSemaphoreGive(domain->lock);
    if (err != ESP_OK) {
        return err;
    }
    privilege_domain_address_space_delete(domain->space);
    vSemaphoreDelete(domain->lock);
    heap_caps_free(domain);
    return ESP_OK;
}

esp_err_t esp_privilege_umode_domain_stop(esp_privilege_umode_domain_handle_t domain, TickType_t ticks_to_wait)
{
    if (!domain || !domain_in_task_context()) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The flag is set without the mutex, which the run in progress holds. Every entry and return to U-mode checks
     * the flag, so the next interrupt of the task that runs the domain code ends the run. */
    __atomic_store_n(&domain->stop, 1, __ATOMIC_RELAXED);
    if (ticks_to_wait == 0) {
        return ESP_OK;
    }
    /* The run in progress gives the mutex when it ends */
    if (xSemaphoreTake(domain->lock, ticks_to_wait) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreGive(domain->lock);
    return ESP_OK;
}
