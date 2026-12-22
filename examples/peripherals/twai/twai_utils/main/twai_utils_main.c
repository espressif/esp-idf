/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_console.h"
#include "cmd_twai.h"

static const char *TAG = "twai_example";

/**
 * @brief Main application entry point
 *
 */
void app_main(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();

    repl_config.prompt = "twai>";

    ESP_LOGI(TAG, "Initializing TWAI console example");

    /* Initialize console REPL on the stdio backend selected in menuconfig */
    esp_err_t ret = esp_console_new_repl_stdio(&repl_config, &repl);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize console: %s", esp_err_to_name(ret));
        return;
    }

    /* Register TWAI commands with console */
    register_twai_commands();

    /* Start console REPL */
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
