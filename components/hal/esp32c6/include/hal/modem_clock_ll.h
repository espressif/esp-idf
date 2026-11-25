/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_attr.h"
#include "soc/pcr_struct.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Pulse PCR modem domain reset. */
FORCE_INLINE_ATTR void modem_clock_ll_reset(void)
{
    PCR.modem_apb_conf.modem_rst_en = 1;
    PCR.modem_apb_conf.modem_rst_en = 0;
}

#ifdef __cplusplus
}
#endif
