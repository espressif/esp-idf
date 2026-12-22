/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "esp_err.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_macros.h"
#include "sdkconfig.h"

#include "soc/soc.h"
#include "soc/soc_caps.h"

#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
#include "esp_private/sleep_retention.h"
#endif

#include "btdm_cpu_offloaded.h"

#if UC_BT_CTRL_CPU_OFFLOADED_ENABLED

/*
 ***************************************************************************************************
 * Local Defined Macros
 ***************************************************************************************************
 */
#define BTDM_LOG_TAG "BTDM_SLEEP"

#define COEX_POWER_CTRL_CONF0_REG (0x600CF4E4)
#define COEX_MODEM_REGDMA_AUTO_ICG_ENA (BIT(0))
#define COEX_POWER_CTRL_CLR_REG (0x600CF4F8)
#define COEX_RF_FLAG_CLR (BIT(1))
#define COEX_POWER_CTRL_CONF2_REG (0x600CF4FC)
#define COEX_MDOEM_POWER_WAIT_RF_REQ_TIME_V 0x000000FF
#define COEX_MDOEM_POWER_WAIT_RF_REQ_TIME_S 16
#define COEX_SLP2MOD_WAKEUP_RESULT_TIME_V 0x0000FFFF
#define COEX_SLP2MOD_WAKEUP_RESULT_TIME_S 0
#define COEX_POWER_CTRL_CONF3_REG (0x600CF500)
#define COEX_REGDMA_LINK_SEL_V 0x0000000F
#define COEX_REGDMA_LINK_SEL_S 8
#define COEX_POWER_CTRL_RETENTION_REG_COUNT     (8)

#define COEX_POWER_CTRL_STATUS0_REG (0x600CF504)
#define COEX_MODEM_POWER_CTRL_RF_FLAG_V (1)
#define COEX_MODEM_POWER_CTRL_RF_FLAG_S (0)
/* Default time limit in unit of 1024 us of HP MODEM state, will wake up if stay in HP MODEM state for too long
 */
#define DEFAULT_WAKEUP_RESULT_TIME_MS     0xFFFF
#define DEFAULT_WAIT_RF_REQ_TIME_MS       0x5

/*
 ***************************************************************************************************
 * External Functions
 ***************************************************************************************************
 */
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
extern sleep_retention_entries_config_t *r_esp_ble_cpu_offloaded_retention_link_get(uint8_t *size);
#endif

/*
 ***************************************************************************************************
 * Public Function Definitions
 ***************************************************************************************************
 */

/**
 * @brief Config for sleep controller when RF REQ is triggered
 *
 */
void btdm_cpu_offloaded_config(void)
{
    /* Set the regdma link sel for mac */
    /* TODO: Result time range should be larger (EXT SCAN scan window 40 s) */
    /* TODO: Change this value according to duration of current modem link running */
    REG_SET_BIT(COEX_POWER_CTRL_CONF0_REG, COEX_MODEM_REGDMA_AUTO_ICG_ENA);
    REG_SET_FIELD(COEX_POWER_CTRL_CONF3_REG, COEX_REGDMA_LINK_SEL, SOC_PM_PAU_REGDMA_LINK_IDX_PHY);
    REG_SET_FIELD(COEX_POWER_CTRL_CONF2_REG, COEX_SLP2MOD_WAKEUP_RESULT_TIME, DEFAULT_WAKEUP_RESULT_TIME_MS);
    REG_SET_FIELD(COEX_POWER_CTRL_CONF2_REG, COEX_MDOEM_POWER_WAIT_RF_REQ_TIME, DEFAULT_WAIT_RF_REQ_TIME_MS);
}

bool IRAM_ATTR btdm_cpu_offloaded_rf_enabled_check(void)
{
    return REG_GET_FIELD(COEX_POWER_CTRL_STATUS0_REG, COEX_MODEM_POWER_CTRL_RF_FLAG);
}

void IRAM_ATTR btdm_cpu_offloaded_rf_flag_clear(void)
{
    REG_SET_BIT(COEX_POWER_CTRL_CLR_REG, COEX_RF_FLAG_CLR);
}

esp_err_t btdm_cpu_offloaded_mac_retention_create(void)
{
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
    uint8_t size = 0;
    const sleep_retention_entries_config_t *btdm_cpu_offloaded_config =
        r_esp_ble_cpu_offloaded_retention_link_get(&size);
    esp_err_t err = sleep_retention_entries_create(btdm_cpu_offloaded_config, size, REGDMA_LINK_PRI_5,
                                                   SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err) {
        ESP_LOGE(BTDM_LOG_TAG, "Modem BLE MODEM LINK retention initialization error: %d", err);
        return err;
    }
    return err;
#else
    return ESP_OK;
#endif
}

esp_err_t btdm_cpu_offloaded_power_ctrl_retention_create(void)
{
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
    #define PHY_ENTRY() (BIT(SOC_PM_PAU_REGDMA_LINK_IDX_PHY))
    sleep_retention_entries_config_t cpu_offloaded_configs[] = {
        [0]  = { .config = REGDMA_LINK_CONTINUOUS_INIT(REGDMA_BLE_MAC_LINK(0xF0), COEX_POWER_CTRL_CONF0_REG,COEX_POWER_CTRL_CONF0_REG,  COEX_POWER_CTRL_RETENTION_REG_COUNT, 0, 0), .owner = BIT(0) | BIT(1) },
        // Clear the RF flag once the RF is disabled
        [1]  = { .config = REGDMA_LINK_WRITE_INIT(REGDMA_BLE_MAC_LINK(0xF1), COEX_POWER_CTRL_CLR_REG, COEX_RF_FLAG_CLR, COEX_RF_FLAG_CLR, 0, 1), .owner = PHY_ENTRY() },
    };
    esp_err_t err = sleep_retention_entries_create(cpu_offloaded_configs, ARRAY_SIZE(cpu_offloaded_configs), 7, SLEEP_RETENTION_MODULE_BLE_MAC);
    if (err) {
        ESP_LOGE(BTDM_LOG_TAG, "Modem BLE MODEM STATE retention initialization error: %d", err);
        return err;
    }
    return err;
#else
    return ESP_OK;
#endif
}
#endif // UC_BT_CTRL_CPU_OFFLOADED_ENABLED
