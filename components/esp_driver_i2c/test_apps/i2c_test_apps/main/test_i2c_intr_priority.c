/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "sdkconfig.h"
#include "unity.h"
#include "soc/soc_caps.h"
#include "esp_cpu.h"
#include "esp_intr_alloc.h"
#include "driver/i2c_master.h"
#include "driver/i2c_slave.h"
#include "test_board.h"
// For the interrupt handle, which the public API does not expose
#include "../../../i2c_private.h"

static int get_intr_level(intr_handle_t intr_handle)
{
    int intr_num = esp_intr_get_intno(intr_handle);
#if SOC_CPU_HAS_FLEXIBLE_INTC
    return esp_cpu_intr_get_priority(intr_num);
#else
    esp_cpu_intr_desc_t intr_desc;
    esp_cpu_intr_get_desc(esp_intr_get_cpu(intr_handle), intr_num, &intr_desc);
    return intr_desc.priority;
#endif
}

TEST_CASE("I2C master uses the configured interrupt priority", "[i2c]")
{
    i2c_master_bus_config_t bus_config = {
        .i2c_port = TEST_I2C_PORT,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus_handle;

    for (int priority = 1; priority <= 3; priority++) {
        bus_config.intr_priority = priority;
        TEST_ESP_OK(i2c_new_master_bus(&bus_config, &bus_handle));
        int level = get_intr_level(bus_handle->base->intr_handle);
        TEST_ESP_OK(i2c_del_master_bus(bus_handle));
        TEST_ASSERT_EQUAL(priority, level);
    }

    // The driver chooses the priority
    bus_config.intr_priority = 0;
    TEST_ESP_OK(i2c_new_master_bus(&bus_config, &bus_handle));
    int level = get_intr_level(bus_handle->base->intr_handle);
    TEST_ESP_OK(i2c_del_master_bus(bus_handle));
    TEST_ASSERT_INT_WITHIN(1, 2, level);

    bus_config.intr_priority = 4;
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2c_new_master_bus(&bus_config, &bus_handle));
}

#if SOC_I2C_SUPPORT_SLAVE
TEST_CASE("I2C slave uses the configured interrupt priority", "[i2c]")
{
    i2c_slave_config_t slave_config = {
        .i2c_port = TEST_I2C_PORT,
        .sda_io_num = I2C_SLAVE_SDA_IO,
        .scl_io_num = I2C_SLAVE_SCL_IO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .send_buf_depth = 256,
        .receive_buf_depth = 256,
        .slave_addr = ESP_SLAVE_ADDR,
        .addr_bit_len = I2C_ADDR_BIT_LEN_7,
        .flags.enable_internal_pullup = true,
    };
    i2c_slave_dev_handle_t slave_handle;

    for (int priority = 1; priority <= 3; priority++) {
        slave_config.intr_priority = priority;
        TEST_ESP_OK(i2c_new_slave_device(&slave_config, &slave_handle));
        int level = get_intr_level(slave_handle->base->intr_handle);
        TEST_ESP_OK(i2c_del_slave_device(slave_handle));
        TEST_ASSERT_EQUAL(priority, level);
    }

    // The driver chooses the priority
    slave_config.intr_priority = 0;
    TEST_ESP_OK(i2c_new_slave_device(&slave_config, &slave_handle));
    int level = get_intr_level(slave_handle->base->intr_handle);
    TEST_ESP_OK(i2c_del_slave_device(slave_handle));
    TEST_ASSERT_INT_WITHIN(1, 2, level);

    slave_config.intr_priority = 4;
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2c_new_slave_device(&slave_config, &slave_handle));
}
#endif // SOC_I2C_SUPPORT_SLAVE
