/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdbool.h>

#include "soc/soc.h"
#include "soc/soc_caps.h"
#include "soc/ext_mem_defs.h"
#include "soc/spi_mem_c_reg.h"
#include "soc/efuse_reg.h"
#include "soc/pcr_reg.h"
#include "soc/bus_monitor_reg.h"
#include "soc/cache_reg.h"
#include "soc/lp_analog_peri_reg.h"
#include "soc/lp_wdt_reg.h"

#include "soc/apm_defs.h"
#include "hal/apm_types.h"
#include "hal/apm_hal.h"

#include "esp_log.h"
#include "esp_bit_defs.h"
#include "esp_macros.h"
#include "esp_tee.h"
#include "esp_tee_intr.h"
#include "rom/rom_layout.h"

extern void tee_apm_violation_isr(void *arg);

static const char *TAG = "esp_tee_apm_prot_cfg";

/* NOTE: Figuring out the eFuse protection range based on where the TEE secure storage key is stored */
#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
#if CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID < 0
#error "TEE: eFuse protection region for APM out of range! (see CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID)"
#endif
#define LP_APM_EFUSE_REG_START \
    (EFUSE_RD_KEY0_DATA0_REG + (CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID * 0x20))

#define LP_APM_EFUSE_REG_END \
    (EFUSE_RD_KEY1_DATA0_REG + (CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID * 0x20))
#elif CONFIG_SECURE_TEE_SEC_STG_MODE_DEVELOPMENT
#define LP_APM_EFUSE_REG_START EFUSE_RD_KEY5_DATA0_REG
#if CONFIG_SECURE_TEE_TEST_MODE
#define LP_APM_EFUSE_REG_END   EFUSE_RD_SYS_PART2_DATA0_REG
#else
#define LP_APM_EFUSE_REG_END   LP_APM_EFUSE_REG_START
#endif
#endif

/* NOTE: Flash protection over the SPI1 controller */
#define HP_APM_SPI1_REG_START    DR_REG_SPIMEM1_BASE
#if CONFIG_SECURE_TEE_EXT_FLASH_MEMPROT_SPI1
#define HP_APM_SPI1_REG_END      DR_REG_I2C_BASE
#else
#define HP_APM_SPI1_REG_END      HP_APM_SPI1_REG_START
#endif

/* NOTE: ASSIST_DEBUG (Region monitoring) module protection */
#define HP_APM_ASSIST_DBG_REG_START    BUS_MONITOR_CORE_0_AREA_DRAM0_0_MIN_REG
#if CONFIG_ESP_SYSTEM_HW_STACK_GUARD
#define HP_APM_ASSIST_DBG_REG_END      BUS_MONITOR_CORE_0_SP_MIN_REG
#else
#define HP_APM_ASSIST_DBG_REG_END      BUS_MONITOR_CORE_0_RCD_EN_REG
#endif

/* NOTE: Cache debug bus protection */
#define HP_APM_CACHE_DBG_REG_START     (CACHE_L1_CACHE_OBJECT_CTRL_REG)
#define HP_APM_CACHE_DBG_REG_END       (CACHE_L1_CACHE_DEBUG_BUS_REG + 4U)

/* NOTE: Super-Watchdog and Brownout Detector protection */
#define LP_APM_SWD_REG_START      (LP_WDT_SWD_CONFIG_REG)
#define LP_APM_SWD_REG_END        (LP_WDT_INT_CLR_REG + 4U)
#define LP_APM_BOD_REG_START      (LP_ANA_BOD_MODE0_CNTL_REG)
#define LP_APM_BOD_REG_END        (LP_ANA_LP_INT_CLR_REG + 4U)

/* NOTE: Following are the master IDs for setting the security mode and access through APM:
 * +---------+-------------+
 * |   Bit   |   Source    |
 * +---------+-------------+
 * | 0       | HP CPU      |
 * | 1       | LP CPU      |
 * | 2       | reserved    |
 * | 3       | SDIO_SLV    |
 * | 4       | reserved    |
 * | 5       | MEM_MONITOR |
 * | 6       | TRACE       |
 * | 7~15    | reserved    |
 * | 16      | SPI2        |
 * | 17      | Dummy-1     |
 * | 18      | UHCI        |
 * | 19      | I2S         |
 * | 20      | Dummy-4     |
 * | 21      | Dummy-5     |
 * | 22      | AES         |
 * | 23      | SHA         |
 * | 24      | ADC         |
 * | 25      | PARLIO      |
 * | 26~31   | Dummy-10~15 |
 * +---------+-------------+
 */

#define APM_MASTERS_ALL               (UINT32_MAX)
#define APM_MASTERS_HP_CPU            (BIT(APM_MASTER_HPCORE))
#define APM_MASTERS_LP_CPU            (BIT(APM_MASTER_LPCORE))
#define APM_MASTERS_GDMA_CRYPTO       (BIT(APM_MASTER_GDMA_AES) | BIT(APM_MASTER_GDMA_SHA))
#define APM_MASTERS_TEE               (APM_MASTERS_HP_CPU | APM_MASTERS_GDMA_CRYPTO)
#define APM_MASTERS_REE               (APM_MASTERS_ALL & ~(APM_MASTERS_TEE))

#define APM_PERIPH_ALL                (UINT64_MAX)
#define APM_PERIPH_HP_PMS             (BIT64(APM_TEE_HP_PERIPH_HP_APM) | BIT64(APM_TEE_HP_PERIPH_CPU_APM) | BIT64(APM_TEE_HP_PERIPH_TEE))
#define APM_PERIPH_LP_PMS             (BIT64(APM_TEE_LP_PERIPH_LP_TEE) | BIT64(APM_TEE_LP_PERIPH_LP_APM))
/* NOTE: Key Manager is not supported with ESP-TEE yet; it and the HUK stay TEE-owned */
#define APM_PERIPH_HP_KEY_MGMT        (BIT64(APM_TEE_HP_PERIPH_KEY_MANAGER))
#define APM_PERIPH_LP_KEY_MGMT        (BIT64(APM_TEE_LP_PERIPH_HUK))
/* NOTE: MEM_MONITOR and TRACE stay TEE-owned */
#define APM_PERIPH_HP_DEBUG_MON       (BIT64(APM_TEE_HP_PERIPH_MEM_MON) | BIT64(APM_TEE_HP_PERIPH_TRACE))
#define APM_PERIPH_HP_REE             (APM_PERIPH_ALL & ~(APM_PERIPH_HP_PMS | APM_PERIPH_HP_KEY_MGMT | APM_PERIPH_HP_DEBUG_MON))
#define APM_PERIPH_LP_REE             (APM_PERIPH_ALL & ~(APM_PERIPH_LP_PMS | APM_PERIPH_LP_KEY_MGMT))

/*----------------------- REE0 mode configuration -----------------------*/

/*----------------------- HP_APM configuration -----------------------*/

/* HP_APM: REE0 mode accessible regions */
static apm_hal_ctrl_region_cfg_t hp_apm_regn_cfg_ree0[] = {
    /* Region 0/1/2: CPU peripherals (RW) - Protected: ASSIST_DEBUG (Region monitoring), cache debug bus */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M0, 0, DR_REG_TRACE_BASE, HP_APM_ASSIST_DBG_REG_START, APM_PERM_R | APM_PERM_W, true),
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M0, 1, HP_APM_ASSIST_DBG_REG_END, HP_APM_CACHE_DBG_REG_START, APM_PERM_R | APM_PERM_W, true),
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M0, 2, HP_APM_CACHE_DBG_REG_END, 0x600D0000, APM_PERM_R | APM_PERM_W, true),

    /* Region 3: Peripherals [Start - MMU] (RW) */
    /* Protected: MMU */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 3, SOC_PERIPHERAL_LOW, SPI_MEM_MMU_ITEM_CONTENT_REG(0), APM_PERM_R | APM_PERM_W, true),

    /* Region 4: Peripherals [MMU - SPI1] (RW) */
    /* Protected: SPI1 */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 4, SPI_MEM_MMU_POWER_CTRL_REG(0), HP_APM_SPI1_REG_START, APM_PERM_R | APM_PERM_W, true),

    /* Region 5: Peripherals [SPI1 - Interrupt Matrix] (RW) */
    /* Protected: Interrupt Matrix */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 5, HP_APM_SPI1_REG_END, DR_REG_INTMTX_BASE, APM_PERM_R | APM_PERM_W, true),

    /* Region 6/7/8: Peripherals [H/W Lock - HMAC] (RW) */
    /* Protected: AES, SHA, ECC, HMAC */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 6, DR_REG_PCNT_BASE, DR_REG_AES_BASE, APM_PERM_R | APM_PERM_W, true),
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 7, DR_REG_RSA_BASE, DR_REG_ECC_MULT_BASE, APM_PERM_R | APM_PERM_W, true),
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 8, DR_REG_DS_BASE, DR_REG_HMAC_BASE, APM_PERM_R | APM_PERM_W, true),

    /* Region 9/10/11: Peripherals [ECDSA - PMU] (RW) */
    /* Protected: the whole crypto PCR block, Key Manager PCR */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 9, DR_REG_ECDSA_BASE, PCR_AES_CONF_REG, APM_PERM_R | APM_PERM_W, true),
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 10, PCR_IOMUX_CONF_REG, PCR_KM_CONF_REG, APM_PERM_R | APM_PERM_W, true),
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M3, 11, PCR_TCM_MEM_MONITOR_CONF_REG, DR_REG_PMU_BASE, APM_PERM_R | APM_PERM_W, true),

    /* Region 12: EXT_MEM region (RW) */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M4, 12, SOC_S_DROM_HIGH, SOC_S_MMU_MMAP_RESV_START_VADDR, APM_PERM_R | APM_PERM_W, true),

    /* Region 13/14: Unused */

    /* Region 15: REE SRAM (RW) - configured at runtime (see configure_ree_sram_regions) */
};

/* HP_APM: REE0 mode masters' configuration */
static apm_hal_ctrl_sec_mode_cfg_t hp_apm_ctrl_sec_mode_cfg_ree0 =
    APM_HAL_SEC_MODE_CFG(APM_CTRL_HP_APM, APM_SEC_MODE_REE0, hp_apm_regn_cfg_ree0);

/* NOTE: The ROM .data/.bss start differs per ROM revision; non-CPU masters get no access to it */
static void configure_ree_sram_regions(void)
{
    const uint32_t rom_data_start = ESP_ALIGN_DOWN((uint32_t)ets_rom_layout_p->dram0_rtos_reserved_start, sizeof(uint32_t));
    assert(rom_data_start > SOC_NS_IRAM_START && rom_data_start < SOC_IRAM_HIGH);

    /* NOTE: Without the REE SRAM region, the MODEM master hits an APM violation during Wi-Fi init */
    apm_hal_ctrl_region_cfg_t regns[] = {
        /* Region 15: REE SRAM region (RW) - for all other masters except LP_CORE */
        APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M1, 15, SOC_NS_IRAM_START, rom_data_start, APM_PERM_R | APM_PERM_W, true),
        /* Region 15: REE SRAM region (RW) - for LP_CORE */
        APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M2, 15, SOC_NS_IRAM_START, rom_data_start, APM_PERM_R | APM_PERM_W, true),
    };
    apm_hal_ctrl_sec_mode_cfg_t cfg = APM_HAL_SEC_MODE_CFG(APM_CTRL_HP_APM, APM_SEC_MODE_REE0, regns);
    apm_hal_set_ctrl_sec_mode_cfg(&cfg);
}

/*----------------------- LP_APM configuration -----------------------*/

static apm_hal_ctrl_region_cfg_t lp_apm_regn_cfg_ree0[] = {
    /* Region 0: RTC memory (RWX) */
    /* NOTE: LP_MEM gets automatically remapped to an offset of 0x20000000
     * when accessed in low-speed mode */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M0, 0, SOC_RTC_IRAM_LOW + 0x20000000, SOC_RTC_IRAM_HIGH + 0x20000000, APM_PERM_ALL, true),

    /* Region 1: LP Peripherals [PMU - SWDT] (RW) */
    /* Protected: SWDT */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M1, 1, DR_REG_PMU_BASE, LP_APM_SWD_REG_START, APM_PERM_R | APM_PERM_W, true),

    /* Region 2: LP Peripherals [SWDT - BOD] (RW) */
    /* Protected: BOD */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M1, 2, LP_APM_SWD_REG_END, LP_APM_BOD_REG_START, APM_PERM_R | APM_PERM_W, true),

    /* Region 3: LP Peripherals [BOD - eFuse BLK x] (RW) */
    /* Protected: eFuse BLK x */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M1, 3, LP_APM_BOD_REG_END, LP_APM_EFUSE_REG_START, APM_PERM_R | APM_PERM_W, true),

    /* Region 4: LP Peripherals [eFuse - OTP debug] (RW) */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M1, 4, LP_APM_EFUSE_REG_END, DR_REG_OTP_DEBUG_BASE, APM_PERM_R | APM_PERM_W, true),
};

/* LP_APM: REE0 mode masters' configuration */
static apm_hal_ctrl_sec_mode_cfg_t lp_apm_ctrl_sec_mode_cfg_ree0 =
    APM_HAL_SEC_MODE_CFG(APM_CTRL_LP_APM, APM_SEC_MODE_REE0, lp_apm_regn_cfg_ree0);

/*----------------------- LP_APM0 configuration -----------------------*/

/* LP_APM0: REE0 mode accessible regions */
static apm_hal_ctrl_region_cfg_t lp_apm0_regn_cfg_ree0[] = {
    /* Region 0: RTC memory (RWX) */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M0, 0, SOC_RTC_IRAM_LOW, SOC_RTC_IRAM_HIGH, APM_PERM_ALL, true),
};

/* LP_APM0: REE0 mode masters' configuration */
static apm_hal_ctrl_sec_mode_cfg_t lp_apm0_ctrl_sec_mode_cfg_ree0 =
    APM_HAL_SEC_MODE_CFG(APM_CTRL_LP_APM0, APM_SEC_MODE_REE0, lp_apm0_regn_cfg_ree0);

/*----------------------- CPU_APM configuration -----------------------*/

/* CPU_APM: REE0 mode accessible regions */
static apm_hal_ctrl_region_cfg_t cpu_apm_regn_cfg_ree0[] = {
    /* Region 0: All SRAM access (RWX) */
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M0, 0, SOC_IRAM_LOW, SOC_DRAM_HIGH, APM_PERM_ALL, true),
    APM_HAL_REGION_ENTRY(APM_CTRL_ACCESS_PATH_M1, 0, SOC_IRAM_LOW, SOC_DRAM_HIGH, APM_PERM_ALL, true),
};

/* CPU_APM: REE0 mode masters' configuration */
static apm_hal_ctrl_sec_mode_cfg_t cpu_apm_ctrl_sec_mode_cfg_ree0 =
    APM_HAL_SEC_MODE_CFG(APM_CTRL_CPU_APM, APM_SEC_MODE_REE0, cpu_apm_regn_cfg_ree0);

/*---------------- TEE APM Setup -----------------------*/

static void enable_apm_intr(apm_ctrl_module_t ctrl_mod, uint32_t path_count)
{
    for (uint32_t i = 0; i < path_count; i++) {
        apm_hal_ctrl_info_t *ctrl_info = calloc(1, sizeof(apm_hal_ctrl_info_t));
        assert(ctrl_info != NULL);

        ctrl_info->ctrl_mod = ctrl_mod;
        ctrl_info->path = i;

        int intr_src_num = apm_hal_get_intr_src_num(ctrl_info);

        struct vector_desc_t apm_vd = {0};
        apm_vd.source = intr_src_num;
        apm_vd.isr = tee_apm_violation_isr;
        apm_vd.arg = (void *)ctrl_info;

        /* Register interrupt handler with TEE. */
        esp_tee_intr_register((void *)&apm_vd);

        /* Enable APM Ctrl interrupt for access path(M[0:n]) */
        apm_hal_clear_exception_status(ctrl_info);
        apm_hal_enable_intr(ctrl_info, true);
    }
}

void esp_tee_configure_apm_protection(void)
{
    /* Disable all control filter first to have full access of address rage. */
    apm_hal_enable_ctrl_filter_all(false);

    /* HP_APM REE0 configuration. */
    apm_hal_set_ctrl_sec_mode_cfg(&hp_apm_ctrl_sec_mode_cfg_ree0);
    configure_ree_sram_regions();
    /* HP_APM interrupt configuration. */
    enable_apm_intr(APM_CTRL_HP_APM, APM_CTRL_HP_APM_PATH_NUM);
    ESP_LOGD(TAG, "[HP_APM] Configured for REE0");

    /* LP_APM REE0 configuration. */
    apm_hal_set_ctrl_sec_mode_cfg(&lp_apm_ctrl_sec_mode_cfg_ree0);
    /* LP_APM interrupt configuration. */
    enable_apm_intr(APM_CTRL_LP_APM, APM_CTRL_LP_APM_PATH_NUM);
    ESP_LOGD(TAG, "[LP_APM] Configured for REE0");

    /* LP_APM0 REE0 configuration. */
    apm_hal_set_ctrl_sec_mode_cfg(&lp_apm0_ctrl_sec_mode_cfg_ree0);
    /* LP_APM0 interrupt configuration. */
    enable_apm_intr(APM_CTRL_LP_APM0, APM_CTRL_LP_APM0_PATH_NUM);
    ESP_LOGD(TAG, "[LP_APM0] Configured for REE0");

    /* CPU_APM REE0 configuration. */
    apm_hal_set_ctrl_sec_mode_cfg(&cpu_apm_ctrl_sec_mode_cfg_ree0);
    /* CPU_APM interrupt configuration. */
    enable_apm_intr(APM_CTRL_CPU_APM, APM_CTRL_CPU_APM_PATH_NUM);
    ESP_LOGD(TAG, "[CPU_APM] Configured for REE0");

    /* Switch HP_CPU to TEE mode and rest of the masters to REE0 mode */
    apm_hal_set_master_sec_mode(APM_MASTERS_TEE, APM_SEC_MODE_TEE);
    apm_hal_set_master_sec_mode(APM_MASTERS_REE, APM_SEC_MODE_REE0);
    apm_hal_lock_master_sec_mode(APM_MASTERS_ALL);

    /* Open up all peripherals to REE0 mode*/
    apm_hal_tee_set_peri_access(APM_TEE_CTRL_HP, APM_PERIPH_HP_REE, APM_SEC_MODE_REE0, APM_PERM_R | APM_PERM_W);
    apm_hal_tee_set_peri_access(APM_TEE_CTRL_LP, APM_PERIPH_LP_REE, APM_SEC_MODE_REE0, APM_PERM_R | APM_PERM_W);
}
