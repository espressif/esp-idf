/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "soc/soc_caps.h"
#include "hal/touch_sensor_ll.h"

typedef struct {
#if SOC_IS(ESP32S31)
    uint16_t charge_times[SOC_TOUCH_SAMPLE_CFG_NUM];
#else
    uint8_t unused;
#endif
} lp_touch_sim_state_t;

static inline void lp_touch_sim_press(lp_touch_sim_state_t *state)
{
#if SOC_IS(ESP32S31)
    /* ESP32-S31 has no internal test capacitor; emulate touch via charge cycles. */
    for (int i = 0; i < SOC_TOUCH_SAMPLE_CFG_NUM; i++) {
        uint16_t ct = 0;
        touch_ll_get_charge_times(i, &ct);
        state->charge_times[i] = ct;
        touch_ll_set_charge_times(i, (uint16_t)(ct + (ct >> 3)));
    }
#else
    (void)state;
    touch_ll_set_internal_capacitor(0x7f);
#endif
}

static inline void lp_touch_sim_release(const lp_touch_sim_state_t *state)
{
#if SOC_IS(ESP32S31)
    for (int i = 0; i < SOC_TOUCH_SAMPLE_CFG_NUM; i++) {
        touch_ll_set_charge_times(i, state->charge_times[i]);
    }
#else
    (void)state;
    touch_ll_set_internal_capacitor(0);
#endif
}
