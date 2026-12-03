/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_FREERTOS_IDLE_SHOULD_YIELD
#include "esp_private/freertos_idf_additions_priv.h"
#endif
#include "esp_attr.h"
#include "esp_freertos_hooks.h"

#include "sdkconfig.h"
#include "esp_cpu.h"

// Strong definitions in esp_pm/pm_impl.c override these weak defaults at
// link time when esp_pm is in the build. Declared locally to avoid an
// esp_system -> esp_pm dependency.
void __attribute__((weak)) esp_pm_impl_idle_hook(void);
void __attribute__((weak)) esp_pm_impl_waiti(void);
#if CONFIG_PM_TICKLESS_IDLE_WAITI
bool __attribute__((weak)) esp_pm_impl_tickless_waiti(void);
#endif

void __attribute__((weak)) esp_pm_impl_idle_hook(void)
{
}

void __attribute__((weak)) esp_pm_impl_waiti(void)
{
    esp_cpu_wait_for_intr();
}

#if CONFIG_PM_TICKLESS_IDLE_WAITI
bool __attribute__((weak)) esp_pm_impl_tickless_waiti(void)
{
    return false;
}
#endif

//We use just a static array here because it's not expected many components will need
//an idle or tick hook.
#define MAX_HOOKS 8

static portMUX_TYPE hooks_spinlock = portMUX_INITIALIZER_UNLOCKED;
static esp_freertos_idle_cb_t idle_cb[CONFIG_FREERTOS_NUMBER_OF_CORES][MAX_HOOKS] = {0};
static esp_freertos_tick_cb_t tick_cb[CONFIG_FREERTOS_NUMBER_OF_CORES][MAX_HOOKS] = {0};

void esp_vApplicationTickHook(void)
{
    int n;
    int core = xPortGetCoreID();
    for (n = 0; n < MAX_HOOKS; n++) {
        if (tick_cb[core][n] != NULL) {
            tick_cb[core][n]();
        }
    }
}

void esp_vApplicationIdleHook(void)
{
    int core = xPortGetCoreID();

#if CONFIG_PM_TICKLESS_IDLE_WAITI
    /* Two-phase WAITI: plan is armed in vApplicationSleep(); execute it here (kernel lock free). */
    if (esp_pm_impl_tickless_waiti()) {
        return;
    }
#endif

    bool can_go_idle = true;
    for (int n = 0; n < MAX_HOOKS; n++) {
        if (idle_cb[core][n] != NULL && !idle_cb[core][n]()) {
            can_go_idle = false;
        }
    }

#if CONFIG_FREERTOS_IDLE_SHOULD_YIELD
    /* Give the CPU to the other tasks at the idle priority that are ready on this core, and do not wait for an
     * interrupt: when the idle task gets the CPU back (end of a time slice, or preemption by a higher priority task),
     * the idle loop runs again and checks again. */
    if (xTaskIdlePriorityTaskReady()) {
        /* With CONFIG_PM_ENABLE, the idle task may have released the RTOS PM lock (before or after a WFI). Yield
         * through an interrupt, so that the interrupt entry takes the lock back, or the task would run at the minimum
         * CPU frequency until the next interrupt. On Xtensa, taskYIELD() switches tasks directly, and
         * portYIELD_WITHIN_API() uses the cross-core interrupt. On RISC-V both yield through an interrupt. */
        portYIELD_WITHIN_API();
        can_go_idle = false;
    }
#endif

    if (!can_go_idle) {
        return;
    }

    esp_pm_impl_idle_hook();
    esp_pm_impl_waiti();
}

esp_err_t esp_register_freertos_idle_hook_for_cpu(esp_freertos_idle_cb_t new_idle_cb, UBaseType_t cpuid)
{
    if (cpuid >= CONFIG_FREERTOS_NUMBER_OF_CORES) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&hooks_spinlock);
    for (int n = 0; n < MAX_HOOKS; n++) {
        if (idle_cb[cpuid][n] == NULL) {
            idle_cb[cpuid][n] = new_idle_cb;
            portEXIT_CRITICAL(&hooks_spinlock);
            return ESP_OK;
        }
    }
    portEXIT_CRITICAL(&hooks_spinlock);
    return ESP_ERR_NO_MEM;
}

esp_err_t esp_register_freertos_idle_hook(esp_freertos_idle_cb_t new_idle_cb)
{
    return esp_register_freertos_idle_hook_for_cpu(new_idle_cb, xPortGetCoreID());
}

esp_err_t esp_register_freertos_tick_hook_for_cpu(esp_freertos_tick_cb_t new_tick_cb, UBaseType_t cpuid)
{
    if (cpuid >= CONFIG_FREERTOS_NUMBER_OF_CORES) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&hooks_spinlock);
    for (int n = 0; n < MAX_HOOKS; n++) {
        if (tick_cb[cpuid][n] == NULL) {
            tick_cb[cpuid][n] = new_tick_cb;
            portEXIT_CRITICAL(&hooks_spinlock);
            return ESP_OK;
        }
    }
    portEXIT_CRITICAL(&hooks_spinlock);
    return ESP_ERR_NO_MEM;
}

esp_err_t esp_register_freertos_tick_hook(esp_freertos_tick_cb_t new_tick_cb)
{
    return esp_register_freertos_tick_hook_for_cpu(new_tick_cb, xPortGetCoreID());
}

void esp_deregister_freertos_idle_hook_for_cpu(esp_freertos_idle_cb_t old_idle_cb, UBaseType_t cpuid)
{
    if (cpuid >= CONFIG_FREERTOS_NUMBER_OF_CORES) {
        return;
    }
    portENTER_CRITICAL(&hooks_spinlock);
    for (int n = 0; n < MAX_HOOKS; n++) {
        if (idle_cb[cpuid][n] == old_idle_cb) {
            idle_cb[cpuid][n] = NULL;
        }
    }
    portEXIT_CRITICAL(&hooks_spinlock);
}

void esp_deregister_freertos_idle_hook(esp_freertos_idle_cb_t old_idle_cb)
{
    portENTER_CRITICAL(&hooks_spinlock);
    for (int m = 0; m < CONFIG_FREERTOS_NUMBER_OF_CORES; m++) {
        esp_deregister_freertos_idle_hook_for_cpu(old_idle_cb, m);
    }
    portEXIT_CRITICAL(&hooks_spinlock);
}

void esp_deregister_freertos_tick_hook_for_cpu(esp_freertos_tick_cb_t old_tick_cb, UBaseType_t cpuid)
{
    if (cpuid >= CONFIG_FREERTOS_NUMBER_OF_CORES) {
        return;
    }
    portENTER_CRITICAL(&hooks_spinlock);
    for (int n = 0; n < MAX_HOOKS; n++) {
        if (tick_cb[cpuid][n] == old_tick_cb) {
            tick_cb[cpuid][n] = NULL;
        }
    }
    portEXIT_CRITICAL(&hooks_spinlock);
}

void esp_deregister_freertos_tick_hook(esp_freertos_tick_cb_t old_tick_cb)
{
    portENTER_CRITICAL(&hooks_spinlock);
    for (int m = 0; m < CONFIG_FREERTOS_NUMBER_OF_CORES; m++) {
        esp_deregister_freertos_tick_hook_for_cpu(old_tick_cb, m);
    }
    portEXIT_CRITICAL(&hooks_spinlock);
}
