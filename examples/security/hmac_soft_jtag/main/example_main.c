/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include <string.h>
#include "esp_console.h"
#include "nvs_flash.h"
#include "jtag_commands.h"

#define PROMPT_STR CONFIG_IDF_TARGET

void app_main(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = PROMPT_STR ">";
    repl_config.max_cmdline_length = 256;

    /* Register commands */
    esp_console_register_help_command();
    register_jtag_commands();

#if !CONFIG_ESP_CONSOLE_UART && !CONFIG_ESP_CONSOLE_USB_CDC && !CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#error Unsupported console type
#endif
    ESP_ERROR_CHECK(esp_console_new_repl_stdio(&repl_config, &repl));

    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
