/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "unity.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "soc/clk_tree_defs.h"
#include "soc/soc_caps.h"
#include "hal/uart_ll.h"
#include "esp_private/periph_ctrl.h"
#include "driver/i2c_master.h"
#include "driver/i2c_slave.h"
#include "esp_log.h"
#include "test_utils.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_private/esp_gpio_reserve.h"
#include "test_board.h"

static const char TAG[] = "test-i2c";

// Make it as a local test, because don't know where there happened to be any pull-up on CI.
TEST_CASE("I2C master initialize without pins pull-up ", "[i2c][ignore]")
{
    i2c_master_bus_config_t i2c_mst_config_1 = {};
    i2c_mst_config_1.i2c_port = TEST_I2C_PORT;
    i2c_mst_config_1.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config_1.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config_1.flags.enable_internal_pullup = false;  // no pull-up
    i2c_master_bus_handle_t bus_handle;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_1, &bus_handle));
    TEST_ESP_ERR(ESP_ERR_TIMEOUT, i2c_master_probe(bus_handle, 0x22, 20));
    vTaskDelay(1000);
    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

TEST_CASE("I2C bus install-uninstall test", "[i2c]")
{
    i2c_master_bus_config_t i2c_mst_config_1 = {};
    i2c_mst_config_1.i2c_port = TEST_I2C_PORT;
    i2c_mst_config_1.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config_1.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config_1.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t i2c_mst_handle1;

#if SOC_HP_I2C_NUM > 1
    i2c_master_bus_config_t i2c_mst_config_2 = {};
    i2c_mst_config_2.i2c_port = 1;
    i2c_mst_config_2.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config_2.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config_2.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config_2.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t i2c_mst_handle2;
#endif
    // Install master bus 0
    ESP_LOGI(TAG, "Initialize bus0");
    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_1, &i2c_mst_handle1));
#if SOC_HP_I2C_NUM > 1
    // Install master bus 1
    ESP_LOGI(TAG, "Initialize bus1");
    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_2, &i2c_mst_handle2));
#endif
    // Install master bus 0 again
    ESP_LOGI(TAG, "Initialize bus0 again");
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2c_new_master_bus(&i2c_mst_config_1, &i2c_mst_handle1));
    ESP_LOGI(TAG, "Delete bus0");
    TEST_ESP_OK(i2c_del_master_bus(i2c_mst_handle1));
#if SOC_HP_I2C_NUM > 1
    ESP_LOGI(TAG, "Delete bus1");
    TEST_ESP_OK(i2c_del_master_bus(i2c_mst_handle2));
#endif
}

static void _test_i2c_check_bus_intact(i2c_master_bus_handle_t bus_handle, const gpio_io_config_t *sda_ref, const gpio_io_config_t *scl_ref, const char *stage)
{
    const gpio_num_t pins[] = { I2C_MASTER_SDA_IO, I2C_MASTER_SCL_IO };
    const gpio_io_config_t *refs[] = { sda_ref, scl_ref };

    for (int i = 0; i < 2; i++) {
        gpio_io_config_t now = {};
        TEST_ASSERT_TRUE_MESSAGE(esp_gpio_is_reserved(BIT64(pins[i])), stage);
        TEST_ESP_OK(gpio_get_io_config(pins[i], &now));
        TEST_ASSERT_EQUAL_MESSAGE(refs[i]->od, now.od, stage);
        TEST_ASSERT_EQUAL_MESSAGE(refs[i]->oe, now.oe, stage);
        TEST_ASSERT_EQUAL_MESSAGE(refs[i]->oe_ctrl_by_periph, now.oe_ctrl_by_periph, stage);
        TEST_ASSERT_EQUAL_MESSAGE(refs[i]->sig_out, now.sig_out, stage);
    }
    // no device at this address: a working bus gets a NACK
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(ESP_ERR_NOT_FOUND, i2c_master_probe(bus_handle, 0x22, 200), stage);
}

TEST_CASE("I2C bus stays usable after a rejected second install", "[i2c]")
{
    i2c_master_bus_config_t i2c_mst_config = {};
    i2c_mst_config.i2c_port = TEST_I2C_PORT;
    i2c_mst_config.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t bus_handle;
    i2c_master_bus_handle_t rejected_handle = NULL;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config, &bus_handle));

    gpio_io_config_t sda_ref = {};
    gpio_io_config_t scl_ref = {};
    TEST_ESP_OK(gpio_get_io_config(I2C_MASTER_SDA_IO, &sda_ref));
    TEST_ESP_OK(gpio_get_io_config(I2C_MASTER_SCL_IO, &scl_ref));
    _test_i2c_check_bus_intact(bus_handle, &sda_ref, &scl_ref, "before second install");

    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2c_new_master_bus(&i2c_mst_config, &rejected_handle));
    TEST_ASSERT_NULL(rejected_handle);
    _test_i2c_check_bus_intact(bus_handle, &sda_ref, &scl_ref, "after rejected master install");

#if SOC_I2C_SUPPORT_SLAVE
    i2c_slave_config_t i2c_slv_config = {};
    i2c_slv_config.i2c_port = TEST_I2C_PORT;
    i2c_slv_config.sda_io_num = I2C_SLAVE_SDA_IO;
    i2c_slv_config.scl_io_num = I2C_SLAVE_SCL_IO;
    i2c_slv_config.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_slv_config.send_buf_depth = DATA_LENGTH;
    i2c_slv_config.receive_buf_depth = DATA_LENGTH;
    i2c_slv_config.slave_addr = ESP_SLAVE_ADDR;
    i2c_slv_config.flags.enable_internal_pullup = true;
    i2c_slave_dev_handle_t slave_handle = NULL;

    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2c_new_slave_device(&i2c_slv_config, &slave_handle));
    _test_i2c_check_bus_intact(bus_handle, &sda_ref, &scl_ref, "after rejected slave install");
#endif // SOC_I2C_SUPPORT_SLAVE

    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

TEST_CASE("I2C driver memory leaking check", "[i2c]")
{
    i2c_master_bus_config_t i2c_mst_config_1 = {};
    i2c_mst_config_1.i2c_port = TEST_I2C_PORT;
    i2c_mst_config_1.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config_1.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config_1.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t bus_handle;

    int size = esp_get_free_heap_size();
    for (uint32_t i = 0; i <= 5; i++) {
        TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_1, &bus_handle));
        vTaskDelay(10 / portTICK_PERIOD_MS);
        TEST_ESP_OK(i2c_del_master_bus(bus_handle));
    }

    TEST_ASSERT_INT_WITHIN(300, size, esp_get_free_heap_size());
}

TEST_CASE("I2C device add & remove check", "[i2c]")
{
    i2c_master_bus_config_t i2c_mst_config_1 = {};
    i2c_mst_config_1.i2c_port = TEST_I2C_PORT;
    i2c_mst_config_1.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config_1.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config_1.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t bus_handle;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_1, &bus_handle));

    i2c_device_config_t dev_cfg_1 = {};
    dev_cfg_1.device_address = 0x10;
    dev_cfg_1.scl_speed_hz = 100 * 1000;
    i2c_master_dev_handle_t dev_1;
    i2c_master_bus_add_device(bus_handle, &dev_cfg_1, &dev_1);

    i2c_device_config_t dev_cfg_2 = {};
    dev_cfg_2.device_address = 0x20;
    dev_cfg_2.scl_speed_hz = 100 * 1000;
    i2c_master_dev_handle_t dev_2;
    i2c_master_bus_add_device(bus_handle, &dev_cfg_2, &dev_2);

    i2c_device_config_t dev_cfg_3 = {};
    dev_cfg_3.device_address = 0x30;
    dev_cfg_3.scl_speed_hz = 100 * 1000;
    i2c_master_dev_handle_t dev_3;
    i2c_master_bus_add_device(bus_handle, &dev_cfg_3, &dev_3);

    i2c_master_bus_rm_device(dev_1);
    i2c_master_bus_rm_device(dev_2);

    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2c_del_master_bus(bus_handle));
    i2c_master_bus_rm_device(dev_3);
    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

TEST_CASE("I2C peripheral allocate all", "[i2c]")
{
    i2c_master_bus_handle_t bus_handle[SOC_HP_I2C_NUM];
    for (int i = 0; i < SOC_HP_I2C_NUM; i++) {
        i2c_master_bus_config_t i2c_mst_config_1 = {};
        i2c_mst_config_1.i2c_port = -1;
        i2c_mst_config_1.sda_io_num = I2C_MASTER_SDA_IO;
        i2c_mst_config_1.scl_io_num = I2C_MASTER_SCL_IO;
        i2c_mst_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
        i2c_mst_config_1.flags.enable_internal_pullup = true;

        TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_1, &bus_handle[i]));
    }
    i2c_master_bus_config_t i2c_mst_config_1 = {};
    i2c_mst_config_1.i2c_port = -1;
    i2c_mst_config_1.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config_1.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config_1.flags.enable_internal_pullup = true;

    i2c_master_bus_handle_t bus_handle_2;

    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2c_new_master_bus(&i2c_mst_config_1, &bus_handle_2));

    for (int i = 0; i < SOC_HP_I2C_NUM; i++) {
        TEST_ESP_OK(i2c_del_master_bus(bus_handle[i]));
    }

    // Get another one

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_1, &bus_handle_2));
    TEST_ESP_OK(i2c_del_master_bus(bus_handle_2));
}

TEST_CASE("I2C master clock frequency test", "[i2c]")
{
    uint8_t data_wr[500] = { 0 };

    i2c_master_bus_config_t i2c_mst_config = {};
    i2c_mst_config.i2c_port = TEST_I2C_PORT;
    i2c_mst_config.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config.trans_queue_depth = 30;
    i2c_mst_config.flags.enable_internal_pullup = true;

    i2c_master_bus_handle_t bus_handle;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config, &bus_handle));

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = 0x58;
    dev_cfg.scl_speed_hz = 100000;
    dev_cfg.flags.disable_ack_check = true;

    i2c_master_dev_handle_t dev_handle;
    TEST_ESP_OK(i2c_master_bus_add_device(bus_handle, &dev_cfg, &dev_handle));

    TEST_ESP_OK(i2c_master_transmit(dev_handle, data_wr, 500, 0));

    uart_bitrate_detect_config_t conf = {};
    conf.rx_io_num = I2C_MASTER_SCL_IO;
    conf.source_clk = UART_SCLK_DEFAULT;
    uart_bitrate_res_t res = {};
    uart_detect_bitrate_start(UART_NUM_1, &conf);
    vTaskDelay(pdMS_TO_TICKS(50));
    uart_detect_bitrate_stop(UART_NUM_1, true, &res);

    int freq_hz = res.clk_freq_hz / res.pos_period;
    printf("The tested I2C SCL frequency is %d\n", freq_hz);
    TEST_ASSERT_INT_WITHIN(500, 100000, freq_hz);

    TEST_ESP_OK(i2c_master_bus_rm_device(dev_handle));

    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

TEST_CASE("I2C master probe device test", "[i2c]")
{
    // 0x22,33,44,55 does not exist on the I2C bus, so it's expected to return `not found` error
    // TODO: Add exist slave for testing probe success after i2c slave is merged.
    i2c_master_bus_config_t i2c_mst_config_1 = {};
    i2c_mst_config_1.i2c_port = TEST_I2C_PORT;
    i2c_mst_config_1.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config_1.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config_1.flags.enable_internal_pullup = true;

    i2c_master_bus_handle_t bus_handle;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config_1, &bus_handle));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2c_master_probe(bus_handle, 0x22, -1));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2c_master_probe(bus_handle, 0x33, -1));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2c_master_probe(bus_handle, 0x44, -1));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2c_master_probe(bus_handle, 0x55, -1));
    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

TEST_CASE("probe test after general call (0x00 0x06)", "[i2c]")
{
    uint8_t data_wr[1] = { 0x06 };

    i2c_master_bus_config_t i2c_mst_config = {};
    i2c_mst_config.i2c_port = TEST_I2C_PORT;
    i2c_mst_config.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config.flags.enable_internal_pullup = true;

    i2c_master_bus_handle_t bus_handle;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config, &bus_handle));

    i2c_device_config_t dev_cfg1 = {};
    dev_cfg1.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg1.device_address = 0x00;
    dev_cfg1.scl_speed_hz = 100000;

    i2c_master_dev_handle_t dev_handle1;
    TEST_ESP_OK(i2c_master_bus_add_device(bus_handle, &dev_cfg1, &dev_handle1));

    TEST_ESP_ERR(ESP_ERR_INVALID_RESPONSE, i2c_master_transmit(dev_handle1, data_wr, 1, 200));

    for (int i = 1; i < 0x7f; i++) {
        TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2c_master_probe(bus_handle, i, 800));
    }

    TEST_ESP_OK(i2c_master_bus_rm_device(dev_handle1));

    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

#define LENGTH 48

static IRAM_ATTR bool test_master_tx_done_callback(i2c_master_dev_handle_t i2c_dev, const i2c_master_event_data_t *evt_data, void *arg)
{
    return true;
}

/*******************************************************************************
 *
 * This test aim to test I2C non-blocking transaction function. Several things have been
 * done in this test for testing its memory/concurrency issues.
 *
 * 1. See the depth of queue is 37, but the number of transaction is 42, that means some
 *    queue must be reused.
 * 2. There are some delay randomly set there, for testing the concurrency or any I2C state
 *    might be met.
 *******************************************************************************
*/
TEST_CASE("I2C master transaction non-blocking mode with large amount of transaction", "[i2c]")
{
    i2c_master_bus_config_t i2c_bus_config = {};
    i2c_bus_config.i2c_port = TEST_I2C_PORT;
    i2c_bus_config.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_bus_config.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_bus_config.glitch_ignore_cnt = 7;
    i2c_bus_config.trans_queue_depth = 37;
    i2c_bus_config.flags.enable_internal_pullup = true;

    i2c_master_bus_handle_t bus_handle;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_bus_config, &bus_handle));

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = 0x58;
    dev_cfg.scl_speed_hz = 200000;
    dev_cfg.flags.disable_ack_check = true;

    i2c_master_dev_handle_t dev_handle;
    TEST_ESP_OK(i2c_master_bus_add_device(bus_handle, &dev_cfg, &dev_handle));

    i2c_master_event_callbacks_t cbs = {};
    cbs.on_trans_done = test_master_tx_done_callback;

    i2c_master_register_event_callbacks(dev_handle, &cbs, NULL);

    uint32_t cnt = 7;
    uint8_t *buf[6];
    for (int i = 0; i < 6; i++) {
        buf[i] = (uint8_t*)heap_caps_calloc(1, LENGTH, MALLOC_CAP_8BIT);
        for (int j = 0; j < LENGTH; j++) {
            buf[i][j] = i + j;
        }
    }
    while (cnt--) {
        i2c_master_transmit(dev_handle, buf[0], LENGTH, -1);
        esp_rom_delay_us(1000);
        i2c_master_transmit(dev_handle, buf[1], LENGTH, -1);
        esp_rom_delay_us(500);
        i2c_master_transmit(dev_handle, buf[2], LENGTH, -1);
        esp_rom_delay_us(200);
        i2c_master_transmit(dev_handle, buf[3], LENGTH, -1);
        esp_rom_delay_us(400);
        i2c_master_transmit(dev_handle, buf[4], LENGTH, -1);
        esp_rom_delay_us(700);
        i2c_master_transmit(dev_handle, buf[5], LENGTH, -1);
        esp_rom_delay_us(200);
    }

    i2c_master_bus_wait_all_done(bus_handle, -1);
    for (int i = 0; i < 6; i++) {
        if (buf[i]) {
            free(buf[i]);
        }
    }
    TEST_ESP_OK(i2c_master_bus_rm_device(dev_handle));
    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

static void _test_i2c_new_bus_device(i2c_master_bus_handle_t *bus_handle, i2c_master_dev_handle_t *dev_handle)
{
    i2c_master_bus_config_t i2c_mst_config = {};
    i2c_mst_config.i2c_port = TEST_I2C_PORT;
    i2c_mst_config.sda_io_num = I2C_MASTER_SDA_IO;
    i2c_mst_config.scl_io_num = I2C_MASTER_SCL_IO;
    i2c_mst_config.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_mst_config.flags.enable_internal_pullup = true;

    TEST_ESP_OK(i2c_new_master_bus(&i2c_mst_config, bus_handle));

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = 0x58;
    dev_cfg.scl_speed_hz = 100000;

    TEST_ESP_OK(i2c_master_bus_add_device(*bus_handle, &dev_cfg, dev_handle));
}

static void _test_i2c_del_bus_device(i2c_master_bus_handle_t bus_handle, i2c_master_dev_handle_t dev_handle)
{
    TEST_ESP_OK(i2c_master_bus_rm_device(dev_handle));
    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
}

TEST_CASE("I2C master rejects multi-byte NACK read operation", "[i2c]")
{
    uint8_t data_rd[2];
    i2c_operation_job_t i2c_ops[] = {
        { .command = I2C_MASTER_CMD_START, .write = {} },
        { .command = I2C_MASTER_CMD_READ, .read = { .ack_value = I2C_NACK_VAL, .data = data_rd, .total_bytes = sizeof(data_rd) } },
        { .command = I2C_MASTER_CMD_STOP, .write = {} },
    };

    i2c_master_bus_handle_t bus_handle;
    i2c_master_dev_handle_t dev_handle;
    _test_i2c_new_bus_device(&bus_handle, &dev_handle);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2c_master_execute_defined_operations(dev_handle, i2c_ops, sizeof(i2c_ops) / sizeof(i2c_operation_job_t), -1));
    _test_i2c_del_bus_device(bus_handle, dev_handle);
}

TEST_CASE("I2C master transaction transmit check nack return value", "[i2c]")
{
    uint8_t data_wr[DATA_LENGTH] = { 0 };

    i2c_master_bus_handle_t bus_handle;
    i2c_master_dev_handle_t dev_handle;
    _test_i2c_new_bus_device(&bus_handle, &dev_handle);
    TEST_ESP_ERR(ESP_ERR_INVALID_RESPONSE, i2c_master_transmit(dev_handle, data_wr, DATA_LENGTH, -1));
    _test_i2c_del_bus_device(bus_handle, dev_handle);
}

TEST_CASE("I2C master transaction transmit receive check nack return value", "[i2c]")
{
    uint8_t data_wr[DATA_LENGTH] = { 0 };
    uint8_t data_rd[DATA_LENGTH] = { 0 };

    i2c_master_bus_handle_t bus_handle;
    i2c_master_dev_handle_t dev_handle;
    _test_i2c_new_bus_device(&bus_handle, &dev_handle);
    TEST_ESP_ERR(ESP_ERR_INVALID_RESPONSE, i2c_master_transmit_receive(dev_handle, data_wr, DATA_LENGTH, data_rd, DATA_LENGTH, -1));
    _test_i2c_del_bus_device(bus_handle, dev_handle);
}

TEST_CASE("I2C master transaction receive check nack return value", "[i2c]")
{
    uint8_t data_rd[DATA_LENGTH] = { 0 };

    i2c_master_bus_handle_t bus_handle;
    i2c_master_dev_handle_t dev_handle;

    _test_i2c_new_bus_device(&bus_handle, &dev_handle);
    TEST_ESP_ERR(ESP_ERR_INVALID_RESPONSE, i2c_master_receive(dev_handle, data_rd, DATA_LENGTH, -1));
    _test_i2c_del_bus_device(bus_handle, dev_handle);
}

TEST_CASE("Test get handle with known port", "[i2c]")
{
    i2c_master_bus_handle_t handle = NULL;
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2c_master_get_bus_handle(10, &handle));
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2c_master_get_bus_handle(-1, &handle));
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2c_master_get_bus_handle(0, NULL));
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2c_master_get_bus_handle(0, &handle));

    i2c_master_bus_handle_t bus_handle;
    i2c_master_dev_handle_t dev_handle;
    _test_i2c_new_bus_device(&bus_handle, &dev_handle);
    TEST_ESP_OK(i2c_master_get_bus_handle(0, &handle));

    // Check the handle retrieved is as same as original handle
    TEST_ASSERT((uint32_t)bus_handle == (uint32_t)handle);
    _test_i2c_del_bus_device(bus_handle, dev_handle);
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2c_master_get_bus_handle(0, &handle));

#if SOC_I2C_SUPPORT_SLAVE
    i2c_slave_config_t i2c_slv_config = {};
    i2c_slv_config.i2c_port = TEST_I2C_PORT;
    i2c_slv_config.sda_io_num = I2C_SLAVE_SDA_IO;
    i2c_slv_config.scl_io_num = I2C_SLAVE_SCL_IO;
    i2c_slv_config.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_slv_config.send_buf_depth = DATA_LENGTH;
    i2c_slv_config.receive_buf_depth = DATA_LENGTH;
    i2c_slv_config.slave_addr = ESP_SLAVE_ADDR;
    i2c_slv_config.flags.enable_internal_pullup = true;
    i2c_slave_dev_handle_t slave_handle = NULL;
    TEST_ESP_OK(i2c_new_slave_device(&i2c_slv_config, &slave_handle));

    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2c_master_get_bus_handle(0, &handle));

    TEST_ESP_OK(i2c_del_slave_device(slave_handle));
#endif // SOC_I2C_SUPPORT_SLAVE
}

#if SOC_I2C_SUPPORT_SLAVE

TEST_CASE("I2C peripheral allocate slave all", "[i2c]")
{
    i2c_slave_dev_handle_t dev_handle[SOC_HP_I2C_NUM];
    for (int i = 0; i < SOC_HP_I2C_NUM; i++) {
        i2c_slave_config_t i2c_slv_config_1 = {};
        i2c_slv_config_1.i2c_port = -1;
        i2c_slv_config_1.sda_io_num = I2C_SLAVE_SDA_IO;
        i2c_slv_config_1.scl_io_num = I2C_SLAVE_SCL_IO;
        i2c_slv_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
        i2c_slv_config_1.send_buf_depth = DATA_LENGTH;
        i2c_slv_config_1.receive_buf_depth = DATA_LENGTH;
        i2c_slv_config_1.slave_addr = ESP_SLAVE_ADDR;
        i2c_slv_config_1.flags.enable_internal_pullup = true;

        TEST_ESP_OK(i2c_new_slave_device(&i2c_slv_config_1, &dev_handle[i]));
    }
    i2c_slave_config_t i2c_slv_config_1 = {};
    i2c_slv_config_1.i2c_port = -1;
    i2c_slv_config_1.sda_io_num = I2C_SLAVE_SDA_IO;
    i2c_slv_config_1.scl_io_num = I2C_SLAVE_SCL_IO;
    i2c_slv_config_1.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_slv_config_1.send_buf_depth = DATA_LENGTH;
    i2c_slv_config_1.receive_buf_depth = DATA_LENGTH;
    i2c_slv_config_1.slave_addr = ESP_SLAVE_ADDR;
    i2c_slv_config_1.flags.enable_internal_pullup = true;
    i2c_slave_dev_handle_t dev_handle_2;

    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2c_new_slave_device(&i2c_slv_config_1, &dev_handle_2));

    for (int i = 0; i < SOC_HP_I2C_NUM; i++) {
        TEST_ESP_OK(i2c_del_slave_device(dev_handle[i]));
    }

    // Get another one

    TEST_ESP_OK(i2c_new_slave_device(&i2c_slv_config_1, &dev_handle_2));
    TEST_ESP_OK(i2c_del_slave_device(dev_handle_2));
}

#endif // SOC_I2C_SUPPORT_SLAVE
