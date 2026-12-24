/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include "esp_rom_caps.h"
#include "esp32c6/rom/cache.h"

#if ESP_ROM_CACHE_PRELOAD_SIZE_NEEDS_CONVERSION
// renamed for patch
extern uint32_t rom_Cache_Start_ICache_Preload(uint32_t addr, uint32_t size, uint32_t order);

/**
 * The hardware unit for ESP32-C6 cache prefetching is bytes,
 * but the ROM interface incorrectly divides this value by the
 * cache line size. Therefore, we need to multiply by the cache
 * line size before calling the ROM interface.
 */
uint32_t Cache_Start_ICache_Preload(uint32_t addr, uint32_t size, uint32_t order)
{
    return rom_Cache_Start_ICache_Preload(addr, size * MIN_CACHE_LINE_SIZE, order);
}
#endif  //#if ESP_ROM_CACHE_PRELOAD_SIZE_NEEDS_CONVERSION
