/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_system.h"
#include "esp_rom_sys.h"
#include "esp_private/system_internal.h"
#include "soc/chip_revision.h"
#include "hal/efuse_hal.h"
#include "esp32p4/rom/rtc.h"

esp_reset_reason_t esp_reset_reason_get_hw_reason(void)
{
    switch (esp_rom_get_reset_reason(PRO_CPU_NUM)) {
    case RESET_REASON_CHIP_POWER_ON:
        return ESP_RST_POWERON;

    case RESET_REASON_CPU0_SW:
    case RESET_REASON_CORE_SW:
        return ESP_RST_SW;

    case RESET_REASON_CORE_PMU_PWR_DOWN:
        return ESP_RST_DEEPSLEEP;

    case RESET_REASON_CPU_MWDT:
    case RESET_REASON_CPU_RWDT:
    case RESET_REASON_SYS_SUPER_WDT:
    case RESET_REASON_SYS_RWDT:
    case RESET_REASON_CORE_MWDT:
    case RESET_REASON_CORE_RWDT:
        /* Code is the same for INT vs Task WDT */
        return ESP_RST_WDT;

    case RESET_REASON_SYS_BROWN_OUT:
        return ESP_RST_BROWNOUT;

    case RESET_REASON_CORE_USB_UART:
    case RESET_REASON_CORE_USB_JTAG:
        return ESP_RST_USB;

    case RESET_REASON_CPU_JTAG:
        return ESP_RST_JTAG;

    case RESET_REASON_CPU_LOCKUP:
        return ESP_RST_CPU_LOCKUP;

    case RESET_REASON_CORE_EFUSE_CRC:
#if CONFIG_IDF_TARGET_ESP32P4
        if (!ESP_CHIP_REV_ABOVE(efuse_hal_chip_revision(), 1)) {
            return ESP_RST_DEEPSLEEP;
        }
#endif
        return ESP_RST_EFUSE;

    case RESET_REASON_SYS_PWR_GLITCH:
        return ESP_RST_PWR_GLITCH;

    default:
        return ESP_RST_UNKNOWN;
    }
}
