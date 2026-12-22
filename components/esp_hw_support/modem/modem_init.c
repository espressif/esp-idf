/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_private/modem_init.h"
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "soc/soc_caps.h"
#include "soc/reset_reasons.h"
#include "hal/modem_clock_ll.h"
#if SOC_MODEM_DOMAIN_ICG_ACTIVE_PREINIT_SUPPORTED
#include "hal/modem_syscon_ll.h"
#include "hal/modem_lpcon_ll.h"
#include "hal/pmu_ll.h"
#endif

#if SOC_MODEM_DOMAIN_RESET_WITH_CHIP_RESET
/* Pulse the modem domain reset. Any modem configuration must come after it. */
FORCE_INLINE_ATTR void modem_domain_reset(void)
{
    modem_clock_ll_reset();
}
#endif

#if SOC_MODEM_CLK_SOURCE_SELECTABLE
/* Ungate the modem root clock and select XTAL: a retained gate or a mux still
 * pointing at a stopped PLL must be fixed before any modem register is read. */
FORCE_INLINE_ATTR void modem_domain_ungate_and_select_xtal(void)
{
    _modem_clock_ll_ungate();
    _modem_clock_ll_select_clock_source(SOC_MOD_CLK_XTAL);
}
#endif

#if SOC_MODEM_DOMAIN_ICG_ACTIVE_PREINIT_SUPPORTED
/* Ungate MODEM_APB / I2C_MST / LP_APB and program the ACTIVE ICG code.
 * Needed in the bootloader only: it runs before pmu_init, so the PMU ICG code
 * may still be SLEEP. The application runs after pmu_init, and the complete
 * per-domain ICG map is applied by modem_clock_module_enable() when the first
 * modem module is brought up; since these map writes are assignments, doing
 * them in the application would narrow the map until that point. */
FORCE_INLINE_ATTR void modem_domain_icg_active(void)
{
    modem_syscon_ll_set_modem_apb_icg_bitmap(&MODEM_SYSCON, BIT(PMU_HP_ICG_MODEM_CODE_ACTIVE));
    modem_lpcon_ll_set_i2c_master_icg_bitmap(&MODEM_LPCON, BIT(PMU_HP_ICG_MODEM_CODE_ACTIVE));
    modem_lpcon_ll_set_lp_apb_icg_bitmap(&MODEM_LPCON, BIT(PMU_HP_ICG_MODEM_CODE_ACTIVE));
    /* Configure modem ICG code in PMU_ACTIVE state */
    pmu_ll_hp_set_icg_modem(&PMU, PMU_MODE_HP_ACTIVE, PMU_HP_ICG_MODEM_CODE_ACTIVE);
    /* Software trigger force update modem ICG code and ICG switch */
    pmu_ll_imm_update_dig_icg_modem_code(&PMU, true);
    pmu_ll_imm_update_dig_icg_switch(&PMU, true);
}
#endif

void IRAM_ATTR esp_modem_domain_init_early(void)
{
#if SOC_MODEM_DOMAIN_RESET_WITH_CHIP_RESET
    modem_domain_reset();
#endif
#if SOC_MODEM_CLK_SOURCE_SELECTABLE
    modem_domain_ungate_and_select_xtal();
#endif
#if SOC_MODEM_DOMAIN_ICG_ACTIVE_PREINIT_SUPPORTED
    modem_domain_icg_active();
#endif
}

void IRAM_ATTR esp_modem_domain_init_late(void)
{
#if SOC_MODEM_DOMAIN_RESET_WITH_CHIP_RESET
    /* SYS-level and above already clear the modem domain in hardware. */
    if (soc_reset_get_level(esp_rom_get_reset_reason(0)) < SOC_RESET_LEVEL_SYSTEM) {
        /* Workaround: CPU- and CORE-level resets leave modem domain uncleared.
         * !!! Order: reset clears the modem domain; any modem config must come after it.
         */
        modem_domain_reset();
    }
#endif
#if SOC_MODEM_CLK_SOURCE_SELECTABLE
    modem_domain_ungate_and_select_xtal();
#endif
}
