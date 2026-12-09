/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "esp_private/phy.h"
#include "esp_check.h"

#if SOC_PM_MODEM_RETENTION_BY_REGDMA && (CONFIG_MAC_BB_PD || CONFIG_ESP_PHY_HW_SWITCH_RF)
#include "esp_private/sleep_retention.h"

static const char* TAG = "phy_sleep";
static _lock_t s_phy_fe_retention_lock;
static uint8_t s_phy_fe_retention_ref = 0;
#endif // SOC_PM_MODEM_RETENTION_BY_REGDMA && (CONFIG_MAC_BB_PD || CONFIG_ESP_PHY_HW_SWITCH_RF)

#if SOC_PM_MODEM_RETENTION_BY_REGDMA && CONFIG_MAC_BB_PD
static esp_err_t sleep_retention_wifi_bb_init(void *arg)
{
    #define N_REGS_WIFI_AGC()           (130)
    #define N_REGS_WIFI_TX()            (32)
    #define N_REGS_WIFI_NRX()           (145)
    #define N_REGS_WIFI_BB()            (84)
    #define N_REGS_WIFI_BRX()           (39)
    #define AGC_BASE            0x20107000
    #define BB_TX_BASE          0x20107400
    #define NRX_BASE            0x20107800
    #define BB_BASE             0x20107C00
    #define BRX_BASE            0x20108000
/*
AGC agc_reg: 0x000 ~0x204         130
BB bb_reg: 0x000~0x14c            84
BB_TX bb_tx_reg: 0x000~0x07c      32
BRX brx_reg: 0x000~0x098          39
NRX: 0x000~0x240                  145
*/

    const static sleep_retention_entries_config_t bb_regs_retention[] = {
        [0] = { .config = REGDMA_LINK_CONTINUOUS_INIT(0x0b00, AGC_BASE,            AGC_BASE,               N_REGS_WIFI_AGC(),         0, 0), .owner = BIT(0) | BIT(1) }, /* AGC */
        [1] = { .config = REGDMA_LINK_CONTINUOUS_INIT(0x0b01, BB_TX_BASE,          BB_TX_BASE,             N_REGS_WIFI_TX(),          0, 0), .owner = BIT(0) | BIT(1) }, /* TX */
        [2] = { .config = REGDMA_LINK_CONTINUOUS_INIT(0x0b02, NRX_BASE,            NRX_BASE,               N_REGS_WIFI_NRX(),         0, 0), .owner = BIT(0) | BIT(1) }, /* NRX */
        [3] = { .config = REGDMA_LINK_CONTINUOUS_INIT(0x0b03, BB_BASE,             BB_BASE,                N_REGS_WIFI_BB(),          0, 0), .owner = BIT(0) | BIT(1) }, /* BB */
        [4] = { .config = REGDMA_LINK_CONTINUOUS_INIT(0x0b04, BRX_BASE,            BRX_BASE,               N_REGS_WIFI_BRX(),         0, 0), .owner = BIT(0) | BIT(1) }, /* BRX */
    };
    esp_err_t err = sleep_retention_entries_create(bb_regs_retention, ARRAY_SIZE(bb_regs_retention), 3, SLEEP_RETENTION_MODULE_WIFI_BB);
    ESP_RETURN_ON_ERROR(err, TAG, "failed to allocate memory for modem (%s) retention", "WiFi BB");
    ESP_LOGD(TAG, "WiFi BB sleep retention initialization");
    return ESP_OK;
}

esp_err_t esp_phy_wifi_bb_sleep_retention_attach(void)
{
    esp_err_t err = sleep_retention_module_attach(SLEEP_RETENTION_MODULE_WIFI_BB);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "failed to attach sleep retention linked list for wifi bb retention");
    }
    return err;
}

esp_err_t esp_phy_wifi_bb_sleep_retention_detach(void)
{
    esp_err_t err = sleep_retention_module_detach(SLEEP_RETENTION_MODULE_WIFI_BB);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "failed to detach sleep retention linked list for wifi bb retention");
    }
    return err;
}

void esp_phy_sleep_data_init(void)
{
    sleep_retention_module_init_param_t init_param = {
        .cbs     = { .create = { .handle = sleep_retention_wifi_bb_init, .arg = NULL } },
        .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH | SLEEP_RETENTION_MODULE_ATTR_KEEP_DOMAIN_WHILE_ATTACHED,
        .depends = RETENTION_MODULE_BITMAP_INIT(CLOCK_MODEM)
    };
    esp_err_t err = sleep_retention_module_init(SLEEP_RETENTION_MODULE_WIFI_BB, &init_param);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "WiFi BB sleep retention init failed");
        return;
    }
    if (!sleep_retention_is_module_attached(SLEEP_RETENTION_MODULE_PHY_FE)) {
        return;
    }
    err = sleep_retention_module_allocate(SLEEP_RETENTION_MODULE_WIFI_BB);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "failed to allocate sleep retention linked list for wifi bb retention");
    }
}

void esp_phy_sleep_data_deinit(void)
{
    if (sleep_retention_is_module_created(SLEEP_RETENTION_MODULE_WIFI_BB)) {
        esp_err_t err = sleep_retention_module_free(SLEEP_RETENTION_MODULE_WIFI_BB);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "failed to free sleep retention linked list for wifi bb retention");
            return;
        }
    }
    esp_err_t err = sleep_retention_module_deinit(SLEEP_RETENTION_MODULE_WIFI_BB);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "WiFi BB sleep retention deinit failed");
    }
}
#endif // SOC_PM_MODEM_RETENTION_BY_REGDMA && CONFIG_MAC_BB_PD

#if SOC_PM_MODEM_RETENTION_BY_REGDMA && (CONFIG_MAC_BB_PD || CONFIG_ESP_PHY_HW_SWITCH_RF)
static esp_err_t sleep_retention_phy_fe_init(void *arg)
{
    #define N_REGS_FE_COEX()            (22)
    #define N_REGS_FE_DATA()            (35)
    #define N_REGS_FE_CTRL()            (57)
    #define N_REGS_FE_DATA_WIFI()       (22)
    #define REG_FECOEX_BASE             0x20100000
    #define REG_FEDATA_BASE             0x20100400
    #define REG_FECTRL_BASE             0x20100800
    #define REG_FEDATAWIFI_BASE         0x20100c00

    const static sleep_retention_entries_config_t phy_fe_regs_retention[] = {
        [0] = { .config = REGDMA_LINK_CONTINUOUS_INIT(REGDMA_MODEM_FE_LINK(0), REG_FECOEX_BASE, REG_FECOEX_BASE, N_REGS_FE_COEX(),     0, 0), .owner = BIT(0) | BIT(1) }, /* FE COEX */
        [1] = { .config = REGDMA_LINK_CONTINUOUS_INIT(REGDMA_MODEM_FE_LINK(1), REG_FEDATA_BASE, REG_FEDATA_BASE, N_REGS_FE_DATA(),     0, 0), .owner = BIT(0) | BIT(1) }, /* FE DATA */
        [2] = { .config = REGDMA_LINK_CONTINUOUS_INIT(REGDMA_MODEM_FE_LINK(2), REG_FECTRL_BASE, REG_FECTRL_BASE, N_REGS_FE_CTRL(),     0, 0), .owner = BIT(0) | BIT(1) }, /* FE CTRL */
        [3] = { .config = REGDMA_LINK_CONTINUOUS_INIT(REGDMA_MODEM_FE_LINK(3), REG_FEDATAWIFI_BASE, REG_FEDATAWIFI_BASE, N_REGS_FE_DATA_WIFI(),0, 0), .owner = BIT(0) | BIT(1) }  /* FE WIFI DATA */
    };
    esp_err_t err = sleep_retention_entries_create(phy_fe_regs_retention, ARRAY_SIZE(phy_fe_regs_retention), 3, SLEEP_RETENTION_MODULE_PHY_FE);
    ESP_RETURN_ON_ERROR(err, TAG, "failed to allocate memory for modem (%s) retention", "PHY FE");
    ESP_LOGD(TAG, "PHY FE sleep retention initialization");
    return ESP_OK;
}

esp_err_t esp_phy_fe_sleep_data_init(void)
{
    esp_err_t err = ESP_OK;
    _lock_acquire(&s_phy_fe_retention_lock);
    if (s_phy_fe_retention_ref++ == 0) {
        sleep_retention_module_init_param_t init_param = {
            .cbs     = { .create = { .handle = sleep_retention_phy_fe_init, .arg = NULL } },
            .attribute = SLEEP_RETENTION_MODULE_ATTR_ATTACH,
            .depends = RETENTION_MODULE_BITMAP_INIT(CLOCK_MODEM),
        };
        err = sleep_retention_module_init(SLEEP_RETENTION_MODULE_PHY_FE, &init_param);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PHY FE sleep retention init failed");
            goto err_init;
        }
        err = sleep_retention_module_allocate(SLEEP_RETENTION_MODULE_PHY_FE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "failed to allocate sleep retention linked list for phy fe retention");
            goto err_alloc;
        }
        err = sleep_retention_module_attach(SLEEP_RETENTION_MODULE_PHY_FE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "failed to attach sleep retention linked list for phy fe retention");
            goto err_attach;
        }
    }
    _lock_release(&s_phy_fe_retention_lock);
    return ESP_OK;

err_attach:
    sleep_retention_module_free(SLEEP_RETENTION_MODULE_PHY_FE);
err_alloc:
    sleep_retention_module_deinit(SLEEP_RETENTION_MODULE_PHY_FE);
err_init:
    s_phy_fe_retention_ref--;
    _lock_release(&s_phy_fe_retention_lock);
    return err;
}

void esp_phy_fe_sleep_data_deinit(void)
{
    _lock_acquire(&s_phy_fe_retention_lock);
    if (s_phy_fe_retention_ref == 0) {
        _lock_release(&s_phy_fe_retention_lock);
        return;
    }

    if (--s_phy_fe_retention_ref == 0) {
        esp_err_t err = sleep_retention_module_detach(SLEEP_RETENTION_MODULE_PHY_FE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "failed to detach sleep retention linked list for phy fe retention");
        }
        err = sleep_retention_module_free(SLEEP_RETENTION_MODULE_PHY_FE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "failed to free sleep retention linked list for phy fe retention");
        }
        err = sleep_retention_module_deinit(SLEEP_RETENTION_MODULE_PHY_FE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PHY FE sleep retention deinit failed");
        }
    }
    _lock_release(&s_phy_fe_retention_lock);
}
#endif // SOC_PM_MODEM_RETENTION_BY_REGDMA && (CONFIG_MAC_BB_PD || CONFIG_ESP_PHY_HW_SWITCH_RF)
