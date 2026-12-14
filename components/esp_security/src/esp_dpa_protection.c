/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include "sdkconfig.h"
#include "soc/soc.h"
#include "esp_log.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_dpa_protection.h"

#if CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
/* DPA control is in the HP_SYS_CLKRST block on these targets */
#include "soc/hp_sys_clkrst_reg.h"
#define DPA_CONF_REG        HP_SYS_CLKRST_DPA_CTRL0_REG
#define DPA_CFG_SEL         HP_SYS_CLKRST_REG_SEC_DPA_CFG_SEL
#define DPA_LEVEL_V         HP_SYS_CLKRST_REG_SEC_DPA_LEVEL_V
#define DPA_LEVEL_S         HP_SYS_CLKRST_REG_SEC_DPA_LEVEL_S
#else
#include "soc/hp_system_reg.h"
#define DPA_CONF_REG        HP_SYSTEM_SEC_DPA_CONF_REG
#define DPA_CFG_SEL         HP_SYSTEM_SEC_DPA_CFG_SEL
#define DPA_LEVEL_V         HP_SYSTEM_SEC_DPA_LEVEL_V
#define DPA_LEVEL_S         HP_SYSTEM_SEC_DPA_LEVEL_S
#endif

__attribute__((unused)) static const char *TAG = "esp_dpa";

static inline void esp_crypto_dpa_set_level(esp_crypto_dpa_sec_level_t level)
{
    if (level < ESP_CRYPTO_DPA_SEC_LEVEL_OFF || level > ESP_CRYPTO_DPA_SEC_LEVEL_HIGH) {
        // Out of range, clamp to highest level
        level = ESP_CRYPTO_DPA_SEC_LEVEL_HIGH;
    }
    // Set the level before selecting the register as its source
    REG_SET_FIELD(DPA_CONF_REG, DPA_LEVEL, level);
    REG_SET_BIT(DPA_CONF_REG, DPA_CFG_SEL);
}

#if CONFIG_ESP_CRYPTO_DPA_PROTECTION_AT_STARTUP
void esp_crypto_dpa_protection_startup(void)
{
    uint8_t efuse_level = 0;
    esp_efuse_read_field_blob(ESP_EFUSE_SEC_DPA_LEVEL, &efuse_level, esp_efuse_get_field_size(ESP_EFUSE_SEC_DPA_LEVEL));
    if (efuse_level > CONFIG_ESP_CRYPTO_DPA_PROTECTION_LEVEL) {
        ESP_EARLY_LOGW(TAG, "DPA level %d in eFuse is lowered to the configured level %d",
                       efuse_level, CONFIG_ESP_CRYPTO_DPA_PROTECTION_LEVEL);
    }
    esp_crypto_dpa_set_level(CONFIG_ESP_CRYPTO_DPA_PROTECTION_LEVEL);
}
#endif

void esp_crypto_dpa_protection_enable(esp_crypto_dpa_sec_level_t level)
{
    esp_crypto_dpa_set_level(level);
}

void esp_crypto_dpa_protection_disable(void)
{
    REG_CLR_BIT(DPA_CONF_REG, DPA_CFG_SEL);
}
