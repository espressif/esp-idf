/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef _BTDM_CPU_OFFLOADED_H_
#define _BTDM_CPU_OFFLOADED_H_

#include <stdbool.h>
#include "esp_err.h"
#include "btdm_user_cfg.h"

#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED

void btdm_cpu_offloaded_config(void);

esp_err_t btdm_cpu_offloaded_mac_retention_create(void);

esp_err_t btdm_cpu_offloaded_power_ctrl_retention_create(void);

bool btdm_cpu_offloaded_rf_enabled_check(void);

void btdm_cpu_offloaded_rf_flag_clear(void);

#endif /* UC_BT_CTRL_CPU_OFFLOADED_ENABLED */

#endif /* _BTDM_CPU_OFFLOADED_H_ */
