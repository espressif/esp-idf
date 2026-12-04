/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "unity.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_pm.h"
#include "esp_private/esp_clk.h"
#include "soc/rtc.h"

void test_wifi_ps_prepare(void);

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());

    /* CONFIG_XTAL_FREQ is 0 when the chip autodetects the crystal (e.g. ESP32-C5). */
    esp_pm_config_t pm_config = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = esp_clk_xtal_freq() / MHZ,
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
        .light_sleep_enable = true,
#endif
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm_config));
    test_wifi_ps_prepare();

    unity_run_menu();
}
