/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "sdkconfig.h"
#include "esp_eth_security_session.h"

void app_main(void)
{
#if CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE
    esp_eth_security_session_config_t config = ESP_ETH_SECURITY_SESSION_CONFIG_DEFAULT();
    esp_eth_security_session_status_t status = {0};
    (void)config;
    (void)status;
#endif
}
