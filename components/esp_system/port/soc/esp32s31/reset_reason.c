/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_system.h"
#include "esp_rom_sys.h"
#include "esp_private/system_internal.h"
#include "soc/rtc_periph.h"
#include "soc/chip_revision.h"
#include "hal/efuse_hal.h"
#include "esp32s31/rom/rtc.h"

esp_reset_reason_t esp_reset_reason_get_hw_reason(void)
{
    switch (esp_rom_get_reset_reason(PRO_CPU_NUM)) {
    case RESET_REASON_CHIP_POWER_ON:
        return ESP_RST_POWERON;

    case RESET_REASON_CPU0_SW:
    case RESET_REASON_CORE_SW:
        return ESP_RST_SW;

    case RESET_REASON_CORE_PMU_PWR_DOWN:
    case RESET_REASON_CPU_PMU_PWR_DOWN: // TODO: ESP32-S31 IDF-15181
        return ESP_RST_DEEPSLEEP;

    case RESET_REASON_CORE_MWDT0:
        return ESP_RST_TASK_WDT;

    case RESET_REASON_CORE_MWDT1:
        return ESP_RST_INT_WDT;

    case RESET_REASON_CPU_MWDT:
    case RESET_REASON_CPU_RWDT:
    case RESET_REASON_SYS_SUPER_WDT:
    case RESET_REASON_SYS_RWDT:
    case RESET_REASON_CORE_RWDT:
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
        return ESP_RST_EFUSE;

    case RESET_REASON_SYS_PWR_GLITCH:
        return ESP_RST_PWR_GLITCH;

    default:
        return ESP_RST_UNKNOWN;
    }
}
