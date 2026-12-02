/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include "esp_private/esp_sys_event_app_init.h"
#include "hal/cache_ll.h"

/*
 * For chips affected by the cache arbiter livelock issue, L1 D-cache arbitration
 * strategy defaults to 0 during boot. After every core has completed FreeRTOS
 * startup, interrupts are enabled and the ASSIST_DEBUG/BUS_MONITOR DRAM0
 * exception monitor workaround is active, so switch to strategy 2 to improve
 * cache performance.
 * A single-core system has no cross-core cache arbiter contention and can also
 * safely use strategy 2.
 */
ESP_PRE_APP_MAIN_HANDLER_REGISTER(configure_dcache_arbiter_strategy, 0)
{
    (void)user_arg;
    (void)ctx;

    cache_ll_dcache_arbiter_set_strategy(CACHE_LL_PRELOAD_ARBITRARY);
    return ESP_OK;
}

void esp_cache_arbiter_livelock_workaround_include(void) {}
