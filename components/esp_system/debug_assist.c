/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "sdkconfig.h"
#include "esp_attr.h"
#include "hal/assist_debug_hal.h"
#include "hal/assist_debug_ll.h"
#include "esp_private/debug_assist.h"
#include "esp_private/hw_stack_guard.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/startup_internal.h"
#include "soc/soc_caps.h"
#include "soc/system_intr.h"
#include "esp_rom_sys.h"
#include "esp_cpu.h"

static void esp_hw_debug_assist_enable_module(uint32_t core_id)
{
#if SOC_CPU_CORES_NUM > 1
    PERIPH_RCC_ATOMIC()
#endif
    {
        assist_debug_ll_enable_bus_clock(core_id, true);
        assist_debug_ll_reset_register(core_id);
    }
}

#if CONFIG_CACHE_ARBITER_LIVELOCK_FIX
static void IRAM_ATTR esp_debug_assist_dram0_monitor_config_core(uint32_t core_id)
{
    /* Configure DRAM0 exception monitor to fire on DBUS stall before DBUS timeout. */
    assist_debug_hal_dram0_set_limit_cycle(CONFIG_CACHE_LIVELOCK_BUS_MONITOR_LIMIT_CYCLES);
    assist_debug_hal_dram0_int_clear(core_id);
    assist_debug_hal_dram0_mon_enable(core_id);
    assist_debug_hal_dram0_int_enable(core_id);
}

void IRAM_ATTR esp_debug_assist_dram0_monitor_restore(void)
{
    /* Called from light sleep wake path with interrupts disabled and the other
     * core stalled, while flash may not yet be ready. Avoid PERIPH_RCC_ATOMIC()
     * so we do not call periph_rcc_enter/exit from flash. */
    int __DECLARE_RCC_ATOMIC_ENV __attribute__((unused));
    for (uint32_t core_id = 0; core_id < SOC_CPU_CORES_NUM; core_id++) {
        assist_debug_ll_enable_bus_clock(core_id, true);
    }
    for (uint32_t core_id = 0; core_id < SOC_CPU_CORES_NUM; core_id++) {
        esp_debug_assist_dram0_monitor_config_core(core_id);
    }
}
#endif

#if CONFIG_ESP_SYSTEM_HW_STACK_GUARD || CONFIG_CACHE_ARBITER_LIVELOCK_FIX
static void esp_hw_debug_assist_intr_init(uint32_t core_id)
{
    ESP_INTR_DISABLE(ETS_ASSIST_DEBUG_INUM);

    /* Set interrupt to matrix. */
    esp_rom_route_intr_matrix(core_id, ETS_ASSIST_DEBUG_INTR_SOURCE, ETS_ASSIST_DEBUG_INUM);
    esprv_int_set_type(ETS_ASSIST_DEBUG_INUM, INTR_TYPE_LEVEL);
    esprv_int_set_priority(ETS_ASSIST_DEBUG_INUM, SOC_INTERRUPT_LEVEL_MEDIUM);

#if CONFIG_ESP_SYSTEM_HW_STACK_GUARD
    /*
     * Enable interrupt.
     * Note: to control hw_stack_guard use monitor enable/disable because in case:
     * - monitor == active
     * - interrupt != active
     * - trigger event happened
     * - you get an interrupt right after enabling interrupts
     * So, use monitor to disable hw_guard to avoid false-positives.
     * And keep interrupt always enabled for better performance (don't spend cpu time for enable/disable)
     */
    assist_debug_hal_sp_int_enable(core_id);
#endif

#if CONFIG_CACHE_ARBITER_LIVELOCK_FIX
    esp_debug_assist_dram0_monitor_config_core(core_id);
#endif

    ESP_INTR_ENABLE(ETS_ASSIST_DEBUG_INUM);
}
#endif

ESP_SYSTEM_INIT_FN(esp_hw_debug_assist_init, SECONDARY, ESP_SYSTEM_INIT_ALL_CORES, 101)
{
    uint32_t core_id = esp_cpu_get_core_id();

    esp_hw_debug_assist_enable_module(core_id);

#if CONFIG_ESP_SYSTEM_HW_PC_RECORD
    assist_debug_ll_enable_pc_recording(core_id, true);
#endif

#if CONFIG_ESP_SYSTEM_HW_STACK_GUARD || CONFIG_CACHE_ARBITER_LIVELOCK_FIX
    esp_hw_debug_assist_intr_init(core_id);
#endif

#if SOC_CPU_LOCKUP_DEBUG_SUPPORTED
    assist_debug_ll_lockup_monitor_enable(core_id, true);
#endif

    return ESP_OK;
}

/* The functions below are designed to be used in interrupt/panic handler
 * In case using them in user's code put them into critical section */

void esp_hw_stack_guard_monitor_start(void)
{
    uint32_t core_id = esp_cpu_get_core_id();

    /* Enable monitor. Interrupt is configured during assist-debug init. */
    assist_debug_hal_sp_mon_enable(core_id);
}

void esp_hw_stack_guard_monitor_stop(void)
{
    uint32_t core_id = esp_cpu_get_core_id();

    /* Disable monitor. Interrupt is configured during assist-debug init. */
    assist_debug_hal_sp_mon_disable(core_id);
}

void esp_hw_stack_guard_set_bounds(uint32_t sp_min, uint32_t sp_max)
{
    uint32_t core_id = esp_cpu_get_core_id();

    assist_debug_hal_set_sp_bounds(core_id, sp_min, sp_max);
}

void esp_hw_stack_guard_get_bounds(uint32_t core_id, uint32_t *sp_min, uint32_t *sp_max)
{
    assist_debug_hal_get_sp_bounds(core_id, sp_min, sp_max);
}

uint32_t esp_hw_stack_guard_get_fired_cpu(void)
{
    for (uint32_t i = 0; i < SOC_CPU_CORES_NUM; i++) {
        if (assist_debug_hal_is_sp_ovf_fired(i)) {
            return i;
        }
    }
    return ESP_HW_STACK_GUARD_NOT_FIRED;
}

uint32_t esp_hw_stack_guard_get_pc(uint32_t core_id)
{
    return assist_debug_hal_get_sp_ovf_pc(core_id);
}

/* Hook to force the linker to include this file */
void esp_hw_debug_assist_include(void)
{
}
