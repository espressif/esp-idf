/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define PMU_VDDBAT_RECOVER_WAKEUP_EN BIT(0)
#define PMU_EXT1_WAKEUP_EN          BIT(1)
#define PMU_GPIO_WAKEUP_EN          BIT(2)
#define PMU_MODEM_BEACON_WAKEUP_EN  BIT(3)
#define PMU_RTC_TIMER_WAKEUP_EN     BIT(4)
#define PMU_MODEM_SOC_WAKEUP_EN     BIT(5)
#define PMU_UART0_WAKEUP_EN         BIT(6)
#define PMU_UART1_WAKEUP_EN         BIT(7)
#define PMU_TOUCH_WAKEUP_EN         BIT(9)
#define PMU_BLE_SOC_WAKEUP_EN       BIT(10)
#define PMU_USB_WAKEUP_EN           BIT(14)

#ifdef __cplusplus
}
#endif
