/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_private/cache_arbiter_livelock_workaround.h"
#include "hal/cache_ll.h"

#if CONFIG_CACHE_ARBITER_LIVELOCK_FIX
static cache_ll_preload_strategy_t s_l1_dcache_arbiter_strategy;

void IRAM_ATTR esp_cache_arbiter_sleep_prepare(void)
{
    // Set the arbiter strategy to strategy 0 before sleep to avoid a cache arbiter livelock.
    s_l1_dcache_arbiter_strategy = cache_ll_dcache_arbiter_get_strategy();
    cache_ll_dcache_arbiter_set_strategy(CACHE_LL_PRELOAD_UNTIL_FETCH_DONE);
}

void IRAM_ATTR esp_cache_arbiter_sleep_restore(void)
{
    // Restore the arbiter strategy after waking up from sleep.
    cache_ll_dcache_arbiter_set_strategy(s_l1_dcache_arbiter_strategy);
}
#endif // CONFIG_CACHE_ARBITER_LIVELOCK_FIX

/*
 * For chips affected by the cache arbiter livelock issue, L1 D-cache arbitration
 * strategy defaults to 0 during boot. After every core has completed FreeRTOS
 * startup, interrupts are enabled and the ASSIST_DEBUG/BUS_MONITOR DRAM0
 * exception monitor workaround is active, so switch to strategy 2 to improve
 * cache performance.
 * A single-core system has no cross-core cache arbiter contention and can also
 * safely use strategy 2.
 */
void esp_cache_arbiter_livelock_workaround_init(void)
{
    cache_ll_dcache_arbiter_set_strategy(CACHE_LL_PRELOAD_ARBITRARY);
}
