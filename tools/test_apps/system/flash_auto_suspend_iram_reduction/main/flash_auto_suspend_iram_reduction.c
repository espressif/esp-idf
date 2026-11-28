/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "sdkconfig.h"
#include "soc/soc.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "esp_private/esp_memprot_internal.h"

static void esp32s3_check_mprot(void)
{
#if CONFIG_FREERTOS_UNICORE && CONFIG_ESP_SYSTEM_MEMPROT && CONFIG_ESP_SYSTEM_MEMPROT_PMS
    extern int _iram_text_end;
    if ((uintptr_t)&_iram_text_end >= SOC_DIRAM_IRAM_LOW) {
        printf("ERROR: _iram_text_end (%p) >= SOC_DIRAM_IRAM_LOW (0x%08x), test no longer exercises ICACHE_1-only IRAM\n",
               &_iram_text_end, SOC_DIRAM_IRAM_LOW);
        abort();
    }

    void *iram_split_addr = NULL;
    void *dram_split_addr = NULL;
    if (esp_mprot_get_default_main_split_addr(MEMPROT_TYPE_IRAM0_SRAM, &iram_split_addr) != ESP_OK ||
            iram_split_addr != (void *)SOC_DIRAM_IRAM_LOW) {
        printf("ERROR: unexpected IRAM0 default split addr: %p (expected 0x%08x)\n",
               iram_split_addr, SOC_DIRAM_IRAM_LOW);
        abort();
    }
    if (esp_mprot_get_default_main_split_addr(MEMPROT_TYPE_DRAM0_SRAM, &dram_split_addr) != ESP_OK ||
            dram_split_addr != (void *)SOC_DIRAM_DRAM_LOW) {
        printf("ERROR: unexpected DRAM0 default split addr: %p (expected 0x%08x)\n",
               dram_split_addr, SOC_DIRAM_DRAM_LOW);
        abort();
    }

    printf("ESP32-S3 low-IRAM memprot check passed (_iram_text_end=%p < 0x%08x, iram_split=%p, dram_split=%p)\n",
           &_iram_text_end, SOC_DIRAM_IRAM_LOW, iram_split_addr, dram_split_addr);
#endif
}
#endif

void app_main(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    esp32s3_check_mprot();
#endif
    printf("Hello World!\n");
}
