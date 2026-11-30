/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include "soc/soc_caps.h"
#include "hal/lp_core_ll.h"
#include "hal/touch_sensor_ll.h"
#include "ulp_lp_core_utils.h"
#if SOC_RTC_TIMER_SUPPORTED
#include "ulp_lp_core_lp_timer_shared.h"
#endif
#include "lp_sleep_payload.h"
#include "lp_touch_sim.h"

volatile uint32_t touch_wkup_active_mask;

int main(void)
{
    uint32_t active = 0;
    lp_touch_sim_state_t sim = {0};
    const uint32_t bit = 1U << LP_SLEEP_TOUCH_CHANNEL;
    const uint32_t max_polls = (LP_SLEEP_TOUCH_TIMEOUT_MS * 1000U) / LP_SLEEP_TOUCH_POLL_US;

    ulp_lp_core_delay_us(LP_SLEEP_SETTLE_US);

    lp_touch_sim_press(&sim);
    for (uint32_t i = 0; i < max_polls; i++) {
        ulp_lp_core_delay_us(LP_SLEEP_TOUCH_POLL_US);
        touch_ll_get_active_channel_mask(&active);
        if (active & bit) {
            break;
        }
    }
    touch_wkup_active_mask = active;
    lp_touch_sim_release(&sim);

    /* Do not call ulp_lp_core_wakeup_main_processor(); HP must wake solely
     * from the touch sensor hardware trigger. */
#if SOC_RTC_TIMER_SUPPORTED
    ulp_lp_core_lp_timer_disable();
#endif
    lp_core_ll_set_wakeup_source(0);
    ulp_lp_core_halt();
}
