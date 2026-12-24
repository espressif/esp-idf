/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include "sdkconfig.h"
#include "unity.h"
#include "driver/gpio.h"
#include "driver/sd_host_sdmmc.h"
#include "driver/sd_host.h"
#include "hal/sdmmc_ll.h"
#include "soc/sdmmc_pins.h"
#include "esp_private/esp_gpio_reserve.h"

/*---------------------------------------------------------------
                      SDMMC
---------------------------------------------------------------*/
#if CONFIG_IDF_TARGET_ESP32
#define SDMMC_SLOT0_CLK    SDMMC_SLOT0_IOMUX_PIN_NUM_CLK
#define SDMMC_SLOT0_CMD    SDMMC_SLOT0_IOMUX_PIN_NUM_CMD
#define SDMMC_SLOT0_D0     SDMMC_SLOT0_IOMUX_PIN_NUM_D0
#define SDMMC_SLOT0_D1     SDMMC_SLOT0_IOMUX_PIN_NUM_D1
#define SDMMC_SLOT0_D2     SDMMC_SLOT0_IOMUX_PIN_NUM_D2
#define SDMMC_SLOT0_D3     SDMMC_SLOT0_IOMUX_PIN_NUM_D3
#define SDMMC_SLOT1_CLK    SDMMC_SLOT1_IOMUX_PIN_NUM_CLK
#define SDMMC_SLOT1_CMD    SDMMC_SLOT1_IOMUX_PIN_NUM_CMD
#define SDMMC_SLOT1_D0     SDMMC_SLOT1_IOMUX_PIN_NUM_D0
#define SDMMC_SLOT1_D1     SDMMC_SLOT1_IOMUX_PIN_NUM_D1
#define SDMMC_SLOT1_D2     SDMMC_SLOT1_IOMUX_PIN_NUM_D2
#define SDMMC_SLOT1_D3     SDMMC_SLOT1_IOMUX_PIN_NUM_D3
#elif CONFIG_IDF_TARGET_ESP32S3
#define SDMMC_SLOT0_CLK    10
#define SDMMC_SLOT0_CMD    11
#define SDMMC_SLOT0_D0     12
#define SDMMC_SLOT0_D1     13
#define SDMMC_SLOT0_D2     14
#define SDMMC_SLOT0_D3     15
#define SDMMC_SLOT1_CLK    10
#define SDMMC_SLOT1_CMD    11
#define SDMMC_SLOT1_D0     12
#define SDMMC_SLOT1_D1     13
#define SDMMC_SLOT1_D2     14
#define SDMMC_SLOT1_D3     15
#elif CONFIG_IDF_TARGET_ESP32P4
#define SDMMC_SLOT0_CLK    SDMMC_SLOT0_IOMUX_PIN_NUM_CLK
#define SDMMC_SLOT0_CMD    SDMMC_SLOT0_IOMUX_PIN_NUM_CMD
#define SDMMC_SLOT0_D0     SDMMC_SLOT0_IOMUX_PIN_NUM_D0
#define SDMMC_SLOT0_D1     SDMMC_SLOT0_IOMUX_PIN_NUM_D1
#define SDMMC_SLOT0_D2     SDMMC_SLOT0_IOMUX_PIN_NUM_D2
#define SDMMC_SLOT0_D3     SDMMC_SLOT0_IOMUX_PIN_NUM_D3
#define SDMMC_SLOT1_CLK    10
#define SDMMC_SLOT1_CMD    11
#define SDMMC_SLOT1_D0     12
#define SDMMC_SLOT1_D1     13
#define SDMMC_SLOT1_D2     14
#define SDMMC_SLOT1_D3     15
#elif CONFIG_IDF_TARGET_ESP32S31
#define SDMMC_SLOT0_CLK    24
#define SDMMC_SLOT0_CMD    25
#define SDMMC_SLOT0_D0     20
#define SDMMC_SLOT0_D1     21
#define SDMMC_SLOT0_D2     22
#define SDMMC_SLOT0_D3     23
#define SDMMC_SLOT1_CLK    39
#define SDMMC_SLOT1_CMD    40
#define SDMMC_SLOT1_D0     35
#define SDMMC_SLOT1_D1     36
#define SDMMC_SLOT1_D2     37
#define SDMMC_SLOT1_D3     38
#endif

TEST_CASE("SDMMC controller exhausted allocation", "[sdmmc]")
{
    sd_host_sdmmc_cfg_t cfg = {
        .event_queue_items = 4,
    };
    sd_host_ctlr_handle_t ctlr[SDMMC_LL_HOST_CTLR_NUMS + 1] = {};
    for (int i = 0; i < SDMMC_LL_HOST_CTLR_NUMS; i++) {
        TEST_ESP_OK(sd_host_create_sdmmc_controller(&cfg, &ctlr[i]));
    }

    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, sd_host_create_sdmmc_controller(&cfg, &ctlr[SDMMC_LL_HOST_CTLR_NUMS]));

    for (int i = 0; i < SDMMC_LL_HOST_CTLR_NUMS; i++) {
        TEST_ESP_OK(sd_host_del_controller(ctlr[i]));
    }
}

TEST_CASE("SDMMC slot exhausted allocation", "[sdmmc]")
{
    sd_host_sdmmc_cfg_t cfg = {
        .event_queue_items = 4,
    };
    sd_host_ctlr_handle_t ctlr = NULL;
    TEST_ESP_OK(sd_host_create_sdmmc_controller(&cfg, &ctlr));

    sd_host_slot_sdmmc_init_cfg_t slot_cfg = {
        .slot_id = 0,
        .sd_mode = SD_MODE_NORMAL,
        .io_config = {
            .width = 1,
            .clk_io = SDMMC_SLOT0_CLK,
            .cmd_io = SDMMC_SLOT0_CMD,
            .d0_io = SDMMC_SLOT0_D0,
            .d1_io = SDMMC_SLOT0_D1,
            .d2_io = SDMMC_SLOT0_D2,
            .d3_io = SDMMC_SLOT0_D3,
        }
    };
    sd_host_slot_handle_t slot[SOC_SDMMC_NUM_SLOTS] = {};

#if !CONFIG_IDF_TARGET_ESP32
    //Slot 0 on the ESP32 overlaps with the default SPI Flash pins
    TEST_ESP_OK(sd_host_sdmmc_controller_add_slot(ctlr, &slot_cfg, &slot[0]));
#endif

    slot_cfg.slot_id = 1;
    slot_cfg.io_config.clk_io = SDMMC_SLOT1_CLK;
    slot_cfg.io_config.cmd_io = SDMMC_SLOT1_CMD;
    slot_cfg.io_config.d0_io = SDMMC_SLOT1_D0;
    slot_cfg.io_config.d1_io = SDMMC_SLOT1_D1;
    slot_cfg.io_config.d2_io = SDMMC_SLOT1_D2;
    slot_cfg.io_config.d3_io = SDMMC_SLOT1_D3;
    TEST_ESP_OK(sd_host_sdmmc_controller_add_slot(ctlr, &slot_cfg, &slot[1]));

    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, sd_host_sdmmc_controller_add_slot(ctlr, &slot_cfg, &slot[SOC_SDMMC_NUM_SLOTS]));

#if !CONFIG_IDF_TARGET_ESP32
    //Slot 0 on the ESP32 overlaps with the default SPI Flash pins
    TEST_ESP_OK(sd_host_remove_slot(slot[0]));
#endif
    TEST_ESP_OK(sd_host_remove_slot(slot[1]));
    TEST_ESP_OK(sd_host_del_controller(ctlr));
}

/*
 * Check the reservation state of every GPIO in the mask
 */
static void s_assert_gpio_reserved(uint64_t mask, bool expected)
{
    for (int gpio = 0; gpio < GPIO_NUM_MAX; gpio++) {
        if (mask & BIT64(gpio)) {
            TEST_ASSERT_EQUAL(expected, esp_gpio_is_reserved(BIT64(gpio)));
        }
    }
}

/*
 * Switch the slot to 4-bit bus width. The transaction sets the bus width before sending the command,
 * the command itself fails because no card is attached, the result is ignored.
 */
static void s_switch_slot_to_4bit(sd_host_slot_handle_t slot)
{
    sd_host_slot_cfg_t cfg = {
        .width = SD_BUS_WIDTH_4_BIT,
    };
    TEST_ESP_OK(sd_host_slot_configure(slot, &cfg));
    sdmmc_command_t cmd = {
        .opcode = 0,
        .flags = SCF_CMD_BC,
    };
    (void)sd_host_slot_do_transaction(slot, &cmd);
}

TEST_CASE("SDMMC slot GPIO reservations are released", "[sdmmc]")
{
    sd_host_sdmmc_cfg_t cfg = {
        .event_queue_items = 4,
    };
    sd_host_ctlr_handle_t ctlr = NULL;
    TEST_ESP_OK(sd_host_create_sdmmc_controller(&cfg, &ctlr));

    sd_host_slot_sdmmc_init_cfg_t slot_cfg = {
        .slot_id = 1,
        .sd_mode = SD_MODE_NORMAL,
        .io_config = {
            .width = 4,
            .clk_io = SDMMC_SLOT1_CLK,
            .cmd_io = SDMMC_SLOT1_CMD,
            .d0_io = SDMMC_SLOT1_D0,
            .d1_io = SDMMC_SLOT1_D1,
            .d2_io = SDMMC_SLOT1_D2,
            .d3_io = SDMMC_SLOT1_D3,
        }
    };
    gpio_reset_pin(SDMMC_SLOT1_D3);
    const uint64_t slot_gpio_mask = BIT64(SDMMC_SLOT1_CLK) |
                                    BIT64(SDMMC_SLOT1_CMD) |
                                    BIT64(SDMMC_SLOT1_D0) |
                                    BIT64(SDMMC_SLOT1_D1) |
                                    BIT64(SDMMC_SLOT1_D2) |
                                    BIT64(SDMMC_SLOT1_D3);
    const uint64_t d3_mask = BIT64(SDMMC_SLOT1_D3);
    const uint64_t non_d3_mask = slot_gpio_mask & ~d3_mask;

    for (int i = 0; i < 2; i++) {
        sd_host_slot_handle_t slot = NULL;
        TEST_ESP_OK(sd_host_sdmmc_controller_add_slot(ctlr, &slot_cfg, &slot));
        // In 1-bit mode D3 is only borrowed as a GPIO, it is not reserved
        s_assert_gpio_reserved(non_d3_mask, true);
        s_assert_gpio_reserved(d3_mask, false);
        // After switching to 4-bit mode, D3 is handed to the peripheral and reserved
        s_switch_slot_to_4bit(slot);
        s_assert_gpio_reserved(slot_gpio_mask, true);
        TEST_ESP_OK(sd_host_remove_slot(slot));
        s_assert_gpio_reserved(slot_gpio_mask, false);
    }

    // A reservation made by others before the slot is added must be kept after the slot is removed
    uint64_t previously_reserved = esp_gpio_reserve(d3_mask);
    TEST_ASSERT_FALSE((previously_reserved & d3_mask) != 0);
    sd_host_slot_handle_t slot = NULL;
    TEST_ESP_OK(sd_host_sdmmc_controller_add_slot(ctlr, &slot_cfg, &slot));
    s_switch_slot_to_4bit(slot);
    TEST_ESP_OK(sd_host_remove_slot(slot));
    TEST_ASSERT_TRUE(esp_gpio_is_reserved(d3_mask));
    esp_gpio_revoke(d3_mask);

    TEST_ESP_OK(sd_host_del_controller(ctlr));
}
