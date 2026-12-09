/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "dac_test_utils.h"
#include "esp_phy_init.h"
#include "hal/dac_ll.h"
#include "soc/soc.h"

#define FE_CTRL_REG_08 0x20100808U
#define FE_CTRL_REG_0C 0x2010080CU

extern int phy_get_sar2_vol(int atten);

static uint32_t saved_fe_ctrl_08;
static uint32_t saved_fe_ctrl_0c;

void adc_init(void)
{
    dac_ll_enable_adc_mux(DAC_CHAN_0, true);

    esp_phy_enable(PHY_MODEM_WIFI);

    saved_fe_ctrl_0c = REG_READ(FE_CTRL_REG_0C);
    saved_fe_ctrl_08 = REG_READ(FE_CTRL_REG_08);
    REG_WRITE(FE_CTRL_REG_0C, 0x0007F800U);
    REG_WRITE(FE_CTRL_REG_08, 0x01A94501U);
}

int adc_read(void)
{
    return phy_get_sar2_vol(3);
}

void adc_deinit(void)
{
    REG_WRITE(FE_CTRL_REG_08, saved_fe_ctrl_08);
    REG_WRITE(FE_CTRL_REG_0C, saved_fe_ctrl_0c);

    esp_phy_disable(PHY_MODEM_WIFI);

    dac_ll_enable_adc_mux(DAC_CHAN_0, false);
}
