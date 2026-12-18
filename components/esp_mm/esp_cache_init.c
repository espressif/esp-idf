/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hal/cache_hal.h"
#include "hal/cache_ll.h"

void esp_cache_init(void)
{
    cache_hal_config_t config = {
#if CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
        .core_nums = 1,
#else
        .core_nums = SOC_CPU_CORES_NUM,
#endif
#if SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
        .l2_cache_size = CONFIG_CACHE_L2_CACHE_SIZE,
        .l2_cache_line_size = CONFIG_CACHE_L2_CACHE_LINE_SIZE,
#endif
    };
    //cache hal ctx needs to be initialised
    cache_hal_init(&config);

    /* DIG-890: In a multi-core environment, setting the L1 DCache arbitration mode to anything other than
     * `CACHE_LL_ARBITER_UNTIL_FETCH_DONE` will result in a deadlock.
     * - Multicore cases are maintained by `configure_dcache_arbiter_strategy` init hook;
     * - Single-core environment, other values ​​can be configured to achieve better performance.
     */
#if SOC_CACHE_HAS_ARBITER_LIVELOCK_BUG && (BOOTLOADER_BUILD || CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE)
    cache_ll_dcache_arbiter_set_strategy(CACHE_LL_ARBITER_ARBITRARY);
#endif
}
