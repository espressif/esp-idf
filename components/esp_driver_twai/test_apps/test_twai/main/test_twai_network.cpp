/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include "unity.h"
#include "unity_test_utils_cache.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "test_utils.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"

#define TEST_TX_GPIO                GPIO_NUM_4
#define TEST_RX_GPIO                GPIO_NUM_5

static bool IRAM_ATTR test_listen_only_rx_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    twai_frame_t *rx_frame = ((twai_frame_t **)user_ctx)[1];
    uint8_t *rx_cnt = ((uint8_t **)user_ctx)[0];
    if (ESP_OK == twai_node_receive_from_isr(handle, rx_frame)) {
        *rx_cnt += 1;
    }
    return false;
}

TEST_CASE("twai_listen_only", "[twai_net]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_RX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 250000;
    node_config.tx_queue_depth = 3;
    node_config.flags.enable_listen_only = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));
    ESP_LOGI("Test", "driver installed");

    uint8_t rx_buffer[8] = {0};
    twai_frame_t rx_frame = {};
    rx_frame.buffer = rx_buffer;
    rx_frame.buffer_len = sizeof(rx_buffer);
    uint8_t rx_msg_cnt = 0;
    void *user_data[2] = {&rx_msg_cnt, &rx_frame};

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_listen_only_rx_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, user_data));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    ESP_LOGI("Test", "Listening ...");
    while (!rx_msg_cnt) {
        vTaskDelay(1);
    }
    TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 0));   // test wait after only receive
    ESP_LOGI("Test", "receive with id 0x%lx", rx_frame.header.id);
    ESP_LOG_BUFFER_HEX("Data", rx_frame.buffer, twaifd_dlc2len(rx_frame.header.dlc));
    TEST_ASSERT_EQUAL_HEX(0x6688, rx_frame.header.id);
    uint8_t expected_data[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected_data, rx_frame.buffer, twaifd_dlc2len(rx_frame.header.dlc));

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

TEST_CASE("twai_remote_request", "[twai_net]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_RX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 250000;
    node_config.tx_queue_depth = 3;
    node_config.fail_retry_cnt = -1; // retry forever if send remote frame failed

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));
    ESP_LOGI("Test", "driver installed");

    uint8_t rx_buffer[8] = {0};
    twai_frame_t rx_frame = {};
    rx_frame.buffer = rx_buffer;
    rx_frame.buffer_len = sizeof(rx_buffer);
    uint8_t rx_msg_cnt = 0;
    void *user_data[2] = {&rx_msg_cnt, &rx_frame};

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_listen_only_rx_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, user_data));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    twai_frame_t tx_frame = {};
    tx_frame.header.id = 0x123;
    tx_frame.header.dlc = 8;
    tx_frame.header.ide = true;
    tx_frame.header.rtr = true;

    TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 1000));
    ESP_LOGI("Test", "send remote frame");

    uint8_t expected_data[8] = {0x80, 0x70, 0x60, 0x50, 0x40, 0x30, 0x20, 0x10};
    //waiting pkg receive finish
    while (!rx_msg_cnt) {
        vTaskDelay(1);
    }
    ESP_LOGI("Test", "receive with id 0x%lx", rx_frame.header.id);
    ESP_LOG_BUFFER_HEX("Data", rx_frame.buffer, twaifd_dlc2len(rx_frame.header.dlc));
    TEST_ASSERT_EQUAL_HEX(0x123, rx_frame.header.id);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected_data, rx_frame.buffer, twaifd_dlc2len(rx_frame.header.dlc));

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

#if !CONFIG_SOC_TWAI_FD_SUPPORTED
#define TEST_OVERRUN_FRAME_NUM      20
#define TEST_OVERRUN_STALL_MS       100

static bool IRAM_ATTR test_rx_overrun_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    volatile uint32_t *rx_cnt = (volatile uint32_t *)user_ctx;
    uint8_t rx_buffer[8];
    twai_frame_t rx_frame = {};
    rx_frame.buffer = rx_buffer;
    rx_frame.buffer_len = sizeof(rx_buffer);
    if (ESP_OK == twai_node_receive_from_isr(handle, &rx_frame)) {
        *rx_cnt += 1;
        if (*rx_cnt == 1) {
            // hold the ISR, so the next frames fill up and overrun the hardware RX FIFO
            esp_rom_delay_us(TEST_OVERRUN_STALL_MS * 1000);
        }
    }
    return false;
}

TEST_CASE("twai_rx_overrun", "[twai_net]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_RX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 250000;
    node_config.tx_queue_depth = 3;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));
    ESP_LOGI("Test", "driver installed");

    // only accept the test frames, so other bus traffic can't change the counts
    twai_mask_filter_config_t mfilter_cfg = {};
    mfilter_cfg.id = 0x6688;
    mfilter_cfg.mask = TWAI_EXT_ID_MASK;
    mfilter_cfg.is_ext = true;
    TEST_ESP_OK(twai_node_config_mask_filter(node_hdl, 0, &mfilter_cfg));

    volatile uint32_t rx_cnt = 0;
    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_rx_overrun_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, (void *)&rx_cnt));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    twai_node_record_t record = {};
    TEST_ESP_OK(twai_node_get_info(node_hdl, NULL, &record));
    TEST_ASSERT_EQUAL(0, record.rx_overrun_num);

    ESP_LOGI("Test", "Waiting %d frames ...", TEST_OVERRUN_FRAME_NUM);
    // every frame sent is either received or counted as overrun
    for (int i = 0; (i < 5000) && (rx_cnt + record.rx_overrun_num < TEST_OVERRUN_FRAME_NUM); i++) {
        vTaskDelay(1);
        TEST_ESP_OK(twai_node_get_info(node_hdl, NULL, &record));
    }
    ESP_LOGI("Test", "received %" PRIu32 ", overrun %" PRIu32, rx_cnt, record.rx_overrun_num);
    TEST_ASSERT_GREATER_THAN(0, record.rx_overrun_num);
    TEST_ASSERT_EQUAL(TEST_OVERRUN_FRAME_NUM, rx_cnt + record.rx_overrun_num);

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}
#endif

#define TEST_RANDOM_FRAME_NUM       100
TEST_CASE("twai_fd_echo_random_trans", "[twai_net]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_RX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 250000;
    node_config.data_timing.bitrate = 4000000;
    node_config.tx_queue_depth = 3;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));
    ESP_LOGI("Test", "driver installed");

    uint8_t rx_buffer[TWAIFD_FRAME_MAX_LEN] = {0};
    twai_frame_t rx_frame = {};
    rx_frame.buffer = rx_buffer;
    rx_frame.buffer_len = sizeof(rx_buffer);
    uint8_t rx_msg_cnt = 0;
    void *user_data[2] = {&rx_msg_cnt, &rx_frame};

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_listen_only_rx_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, user_data));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    uint8_t tx_buffer[TWAIFD_FRAME_MAX_LEN] = {0};
    twai_frame_t tx_frame = {};
    tx_frame.buffer = tx_buffer;

    for (size_t i = 0; i < TEST_RANDOM_FRAME_NUM; i++) {
        ESP_LOGI("Test", "waiting random frame %d ...", (int)i);
        while (rx_msg_cnt <= i) {
            vTaskDelay(1);
        }

        const size_t rx_len = twaifd_dlc2len(rx_frame.header.dlc);
        ESP_LOGI("Test", "RX: %lx [%d] fd %d, brs %d, ext %d",
                 rx_frame.header.id, (int)rx_len, rx_frame.header.fdf, rx_frame.header.brs, rx_frame.header.ide);
        ESP_LOG_BUFFER_HEX("Data", rx_frame.buffer, rx_len);
        TEST_ASSERT_LESS_OR_EQUAL(sizeof(rx_buffer), rx_len);
        TEST_ASSERT_TRUE(rx_frame.header.fdf || rx_len <= 8);

        // ESP only change data and send it back, PC will check the frame is correct
        for (size_t j = 0; j < rx_len; j++) {
            tx_buffer[j] = rx_frame.buffer[j] + 2;
        }
        tx_frame.header = rx_frame.header;
        tx_frame.buffer_len = rx_len;
        ESP_LOGI("Test", "send echo frame");
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 1000));
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 1000));
    }

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}
