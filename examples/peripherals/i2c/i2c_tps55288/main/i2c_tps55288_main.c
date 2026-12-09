/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
/* Bring up I2C and program the TPS55288 voltage and current limit. */
/* Leave the output disabled until the console enables it. */
/* SDA and SCL come from menuconfig. */
#include <stdio.h>
#include "sdkconfig.h"
#include "esp_console.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "tps55288.h"
#include "cmd_tps55288.h"

static const char *TAG = "example";

#define I2C_MASTER_SCL_IO           CONFIG_TPS55288_I2C_SCL
#define I2C_MASTER_SDA_IO           CONFIG_TPS55288_I2C_SDA
#define I2C_MASTER_NUM              I2C_NUM_0
#define I2C_MASTER_FREQ_HZ          CONFIG_TPS55288_I2C_FREQUENCY

#define TPS55288_I2C_ADDR               0x74

/* Applied before the console starts. */
/* OE stays clear until `output on`. */
#define TPS55288_BOOT_VOUT_MV           3300
#define TPS55288_BOOT_IOUT_LIMIT_MA     500

/* Select the current path that powers the module. */
#if CONFIG_TPS55288_HAS_LOAD_PATH_SWITCHES
static void load_path_init(void)
{
    const gpio_num_t path_10ma = CONFIG_TPS55288_PATH_10MA_1A_GPIO;
    const gpio_num_t path_1ua = CONFIG_TPS55288_PATH_1UA_10MA_GPIO;
    const gpio_num_t dpdt = CONFIG_TPS55288_DPDT_GPIO;
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << path_10ma) | (1ULL << path_1ua) | (1ULL << dpdt),
        .mode = GPIO_MODE_OUTPUT,
    };

    ESP_ERROR_CHECK(gpio_config(&cfg));
    /* The 2 ohm range cannot supply a running module. */
    ESP_ERROR_CHECK(gpio_set_level(path_1ua, 0));
    /* Low selects the 80 milliohm shunt. */
    ESP_ERROR_CHECK(gpio_set_level(dpdt, 0));
    /* High closes the switch on the module supply path. */
    ESP_ERROR_CHECK(gpio_set_level(path_10ma, 1));
    ESP_LOGI(TAG, "Module supply path on, GPIO%d", path_10ma);
}
#endif

static void i2c_bus_init(i2c_master_bus_handle_t *bus_handle)
{
    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_MASTER_NUM,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, bus_handle));
}

static void console_start(tps55288_handle_t handle)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "tps55288>";
    ESP_ERROR_CHECK(esp_console_new_repl_stdio(&repl_config, &repl));

    tps55288_register_console_cmd(handle);
    printf("\nCommands: help, status, vout <mV>, ilimit <mA>, output <on|off>, reg <addr> [value]\n\n");
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}

void app_main(void)
{
    uint8_t status = 0;
    i2c_master_bus_handle_t bus_handle = NULL;
    tps55288_handle_t tps = NULL;
    tps55288_config_t config = {
        .scl_speed_hz = I2C_MASTER_FREQ_HZ,
        .i2c_addr = TPS55288_I2C_ADDR,
        .sense_resistor_mohm = CONFIG_TPS55288_SENSE_RESISTOR_MOHM,
        .fb_ratio = TPS55288_FB_RATIO_0_0564,
    };

#if CONFIG_TPS55288_HAS_LOAD_PATH_SWITCHES
    load_path_init();
#endif
    i2c_bus_init(&bus_handle);
    config.bus = bus_handle;
    if (tps55288_create(&config, &tps) == ESP_OK) {
        ESP_LOGI(TAG, "I2C initialized successfully");
        if (tps55288_read_status(tps, &status) == ESP_OK) {
            tps55288_log_status(status);
            /* Turn the output off before writing a new target. */
            /* The converter can stay enabled across an ESP reset and would otherwise apply the new voltage immediately. */
            ESP_ERROR_CHECK(tps55288_enable_output(tps, false));
            ESP_ERROR_CHECK(tps55288_set_vout_mv(tps, TPS55288_BOOT_VOUT_MV));
            ESP_ERROR_CHECK(tps55288_set_iout_limit_ma(tps, TPS55288_BOOT_IOUT_LIMIT_MA));
        }
    } else {
        ESP_LOGW(TAG, "TPS55288 did not ACK; console is still available");
    }

    console_start(tps);
}
