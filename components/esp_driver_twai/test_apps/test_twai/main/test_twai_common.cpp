/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdatomic.h>
#include <sys/param.h>
#include "unity.h"
#include "unity_test_utils_cache.h"
#include "test_utils.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_clk_tree.h"
#include "freertos/FreeRTOS.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "hal/twai_periph.h"
#include "soc/gpio_sig_map.h"
#include "esp_rom_gpio.h"
#include "esp_private/gpio.h"
#include "driver/uart.h" // for baudrate detection

#define TEST_TX_GPIO                GPIO_NUM_4
#define TEST_RX_GPIO                GPIO_NUM_5
#define TEST_TWAI_QUEUE_DEPTH       5
#define TEST_TRANS_LEN              100
#define TEST_FRAME_LEN              7
#define TEST_FRAME_NUM              howmany(TEST_TRANS_LEN, TEST_FRAME_LEN)

static IRAM_ATTR bool test_driver_install_rx_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    twai_frame_t rx_frame = {};

    if (ESP_OK == twai_node_receive_from_isr(handle, &rx_frame)) {
        esp_rom_printf("Recv id 0x%lx rtr %d", rx_frame.header.id, rx_frame.header.rtr);
    }
    if (rx_frame.header.id != 0x100) {
        TEST_FAIL();    //callback is unregistered, should not run here
    }
    return false;
}

TEST_CASE("twai install uninstall (loopback)", "[twai]")
{
    esp_err_t ret;
    twai_node_handle_t node_hdl[SOC_TWAI_CONTROLLER_NUM + 1];
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 100000;
    node_config.tx_queue_depth = TEST_TWAI_QUEUE_DEPTH;
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_loopback = true;

    // loop 10 times to check memory leak
    for (uint8_t loop = 0; loop < 10; loop ++) {
        for (uint8_t i = 0; i < SOC_TWAI_CONTROLLER_NUM + 1; i++) {
            ret = twai_new_node_onchip(&node_config, &node_hdl[i]);
            printf("Install TWAI%d return %s\n", i, esp_err_to_name(ret));
            TEST_ASSERT(ret == ((i < SOC_TWAI_CONTROLLER_NUM) ? ESP_OK : ESP_ERR_NOT_FOUND));
        }
        // can't disable before enable
        TEST_ESP_ERR(ESP_ERR_INVALID_STATE, twai_node_disable(node_hdl[0]));

        twai_event_callbacks_t user_cbs = {};
        user_cbs.on_rx_done = test_driver_install_rx_cb;
        TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl[0], &user_cbs, NULL));

        printf("Test unregister callback\n");
        user_cbs.on_rx_done = NULL;
        TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl[0], &user_cbs, NULL));

        twai_frame_t tx_frame = {};
        tx_frame.header.id = 0x82;
        tx_frame.header.rtr = true;
        printf("Test transmit before enable\n");
        TEST_ESP_ERR(ESP_ERR_INVALID_STATE, twai_node_transmit(node_hdl[0], &tx_frame, 0));
        TEST_ESP_OK(twai_node_enable(node_hdl[0]));
        TEST_ESP_OK(twai_node_disable(node_hdl[0]));
        TEST_ESP_OK(twai_node_enable(node_hdl[0]));
        TEST_ESP_OK(twai_node_transmit(node_hdl[0], &tx_frame, 0));

        TEST_ESP_OK(twai_node_disable(node_hdl[0]));
        TEST_ESP_OK(twai_node_delete(node_hdl[0]));

        printf("Test install after delete\n");
        TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl[SOC_TWAI_CONTROLLER_NUM]));
        user_cbs.on_rx_done = test_driver_install_rx_cb,
        TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl[SOC_TWAI_CONTROLLER_NUM], &user_cbs, NULL));
        TEST_ESP_OK(twai_node_enable(node_hdl[SOC_TWAI_CONTROLLER_NUM]));
        tx_frame.header.id = 0x100;
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl[SOC_TWAI_CONTROLLER_NUM], 0));    // test wait before transmit
        TEST_ESP_OK(twai_node_transmit(node_hdl[SOC_TWAI_CONTROLLER_NUM], &tx_frame, 0));
        TEST_ESP_ERR(ESP_ERR_TIMEOUT, twai_node_transmit_wait_all_done(node_hdl[SOC_TWAI_CONTROLLER_NUM], 0));  // test return before finish
        twai_frame_t rx_frame = {};
        printf("Test receive from task\n");
        TEST_ESP_ERR(ESP_ERR_INVALID_STATE, twai_node_receive_from_isr(node_hdl[SOC_TWAI_CONTROLLER_NUM], &rx_frame));

        TEST_ESP_OK(twai_node_disable(node_hdl[SOC_TWAI_CONTROLLER_NUM]));
        for (uint8_t i = 1; i <= SOC_TWAI_CONTROLLER_NUM; i++) {
            printf("Uninstall TWAI%d\n", i - 1);
            TEST_ESP_OK(twai_node_delete(node_hdl[i]));
        }
    }
}

static void test_twai_baudrate_correctness(twai_clock_source_t clk_src, uint32_t test_bitrate)
{
    twai_node_handle_t twai_node = NULL;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.clk_src = clk_src;
    node_config.bit_timing.bitrate = test_bitrate;
    node_config.tx_queue_depth = 1;
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_loopback = true;
    TEST_ESP_OK(twai_new_node_onchip(&node_config, &twai_node));
    TEST_ESP_OK(twai_node_enable(twai_node));
    printf("TWAI driver installed @ %ld Hz\n", test_bitrate);

    // We use the UART baudrate detection submodule to measure the TWAI baudrate
    uart_bitrate_detect_config_t detect_config = {};
    detect_config.rx_io_num = TEST_TX_GPIO;
    TEST_ESP_OK(uart_detect_bitrate_start(UART_NUM_1, &detect_config));

    twai_frame_t tx_frame = {};
    tx_frame.header.id = 0x15555555;
    tx_frame.header.dlc = 8;
    tx_frame.header.ide = true;
    tx_frame.buffer = (uint8_t []) {
        0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55
    };
    tx_frame.buffer_len = 8;

    TEST_ESP_OK(twai_node_transmit(twai_node, &tx_frame, 500));
    vTaskDelay(100);

    // analyze the measurement result
    uart_bitrate_res_t measure_result;
    TEST_ESP_OK(uart_detect_bitrate_stop(UART_NUM_1, true, &measure_result));
    uint32_t bitrate_measured = measure_result.clk_freq_hz * 4 / (measure_result.pos_period + measure_result.neg_period);
    printf("TWAI bitrate measured: %" PRIu32 "\r\n", bitrate_measured);
    TEST_ASSERT_INT_WITHIN((test_bitrate / 100), test_bitrate, bitrate_measured); // 1% tolerance

    TEST_ESP_OK(twai_node_disable(twai_node));
    TEST_ESP_OK(twai_node_delete(twai_node));
}

TEST_CASE("twai baudrate measurement", "[twai]")
{
    twai_clock_source_t twai_available_clk_srcs[] = SOC_TWAI_CLKS;
    uint32_t source_freq = 0;
    for (size_t i = 0; i < sizeof(twai_available_clk_srcs) / sizeof(twai_available_clk_srcs[0]); i++) {
        TEST_ESP_OK(esp_clk_tree_src_get_freq_hz((soc_module_clk_t)twai_available_clk_srcs[i], ESP_CLK_TREE_SRC_FREQ_PRECISION_APPROX, &source_freq));
        printf("\nTest clock source %d frequency: %ld Hz\n", twai_available_clk_srcs[i], source_freq);

        test_twai_baudrate_correctness(twai_available_clk_srcs[i], 200000);
        test_twai_baudrate_correctness(twai_available_clk_srcs[i], 1000000);
    }
}

static IRAM_ATTR bool test_enable_disable_rx_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    twai_frame_t *rx_frame = (twai_frame_t *)user_ctx;
    if (ESP_OK == twai_node_receive_from_isr(handle, rx_frame)) {
        ESP_EARLY_LOGI("Recv", "RX id 0x%x len %d ext %d brs %d esi %d", rx_frame->header.id, twaifd_dlc2len(rx_frame->header.dlc), rx_frame->header.ide, rx_frame->header.brs, rx_frame->header.esi);
        rx_frame->buffer += rx_frame->buffer_len;
    }
    return false;
}

TEST_CASE("twai transmit stop resume (loopback)", "[twai]")
{
    // prepare test memory
    uint8_t *send_pkg_ptr = (uint8_t*)heap_caps_malloc(TEST_TRANS_LEN, MALLOC_CAP_8BIT);
    uint8_t *recv_pkg_ptr = (uint8_t*)heap_caps_malloc(TEST_TRANS_LEN, MALLOC_CAP_8BIT);
    TEST_ASSERT(send_pkg_ptr && recv_pkg_ptr);
    printf("Transmit %d bytes package in %d frames\n", TEST_TRANS_LEN, TEST_FRAME_NUM);

    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 200000;
    node_config.tx_queue_depth = TEST_TWAI_QUEUE_DEPTH;
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_loopback = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_frame_t rx_frame = {};
    rx_frame.buffer = recv_pkg_ptr;
    rx_frame.buffer_len = TEST_FRAME_LEN;

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_enable_disable_rx_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, &rx_frame));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    //create and enqueue all transfers
    twai_frame_t *tx_msgs = (twai_frame_t*)heap_caps_calloc(TEST_FRAME_NUM, sizeof(twai_frame_t), MALLOC_CAP_8BIT);
    TEST_ASSERT(tx_msgs);
    for (uint32_t tx_cnt = 0; tx_cnt < TEST_FRAME_NUM; tx_cnt++) {
        tx_msgs[tx_cnt].header.id = tx_cnt | 0x400;
        tx_msgs[tx_cnt].header.ide = !!(tx_cnt % 3);
        tx_msgs[tx_cnt].buffer = send_pkg_ptr + tx_cnt * TEST_FRAME_LEN;
        tx_msgs[tx_cnt].buffer_len = ((tx_cnt + 1) == TEST_FRAME_NUM) ? (TEST_TRANS_LEN - tx_cnt * TEST_FRAME_LEN) : TEST_FRAME_LEN;
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_msgs[tx_cnt], 500));
    }

    TEST_ESP_OK(twai_node_disable(node_hdl));
    for (uint8_t i = 3; i > 0; i--) {
        printf("interrupted, %d sec\n", i);
        vTaskDelay(1000);
    }
    printf("continuing ...\n");
    TEST_ESP_OK(twai_node_enable(node_hdl));

    //waiting pkg receive finish
    twai_node_status_t status = {};
    while (status.tx_queue_remaining < TEST_TWAI_QUEUE_DEPTH) {
        TEST_ESP_OK(twai_node_get_info(node_hdl, &status, NULL));
        printf("%ld\n", status.tx_queue_remaining);
    }
    free(tx_msgs);

    // check if pkg receive correct
    printf("pkg check %s!!\n", memcmp(recv_pkg_ptr, send_pkg_ptr, TEST_TRANS_LEN) ? "failed" : "ok");
    TEST_ASSERT_EQUAL_HEX8_ARRAY(send_pkg_ptr, recv_pkg_ptr, TEST_TRANS_LEN);

    free(send_pkg_ptr);
    free(recv_pkg_ptr);
    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

static void test_random_trans_generator(twai_node_handle_t node_hdl, uint32_t trans_num)
{
    uint8_t send_pkg_ptr[TWAI_FRAME_MAX_LEN];
    twai_frame_t tx_msg = {};
    tx_msg.buffer = send_pkg_ptr;

    printf("Sending %ld random trans ...\n", trans_num);
    for (uint32_t tx_cnt = 0; tx_cnt < trans_num; tx_cnt++) {
        tx_msg.header.id = tx_cnt | 0xf000 | (tx_cnt << 16);
        tx_msg.header.ide = !!(tx_cnt % 2);
        tx_msg.header.rtr = !!(tx_cnt % 3);
        tx_msg.buffer_len = tx_cnt % TWAI_FRAME_MAX_LEN;
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_msg, 0));
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 8));
    }
}

static IRAM_ATTR bool test_filter_rx_done_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    uint8_t *test_ctrl = (uint8_t *)user_ctx;
    uint8_t recv_pkg_ptr[TWAI_FRAME_MAX_LEN];
    twai_frame_t rx_frame = {};
    rx_frame.buffer = recv_pkg_ptr;
    rx_frame.buffer_len = TWAI_FRAME_MAX_LEN;

    if (ESP_OK == twai_node_receive_from_isr(handle, &rx_frame)) {
        ESP_EARLY_LOGI("Recv", "RX id 0x%4x len %2d ext %d rmt %d", rx_frame.header.id, twaifd_dlc2len(rx_frame.header.dlc), rx_frame.header.ide, rx_frame.header.rtr);
        switch (test_ctrl[0]) {
        case 0:         // receive something
            TEST_ASSERT(rx_frame.header.id >= 0x10);
            TEST_ASSERT(!rx_frame.header.ide);
            break;
        case 1:         // receive all
        case 2: break;  // receive none
        default: TEST_ASSERT(false);
        }
        test_ctrl[1] ++;
    }
    return false;
}

TEST_CASE("twai mask filter (loopback)", "[twai]")
{
    uint8_t test_ctrl[2];
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 1000000;
    node_config.tx_queue_depth = TEST_TWAI_QUEUE_DEPTH;
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_loopback = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_filter_rx_done_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, test_ctrl));

    twai_mask_filter_config_t mfilter_cfg = {};
    for (uint8_t i = 0; i < SOC_TWAI_MASK_FILTER_NUM; i++) {
        printf("\n--------------------------------------\n");
        test_ctrl[0] = 0;
        test_ctrl[1] = 0;
        mfilter_cfg.id = 0x10,
        mfilter_cfg.mask = 0xf0,
        mfilter_cfg.is_ext = false,
        printf("Testing mask filter %d: id 0x%lx mask 0x%lx is_ext %d\n", i, mfilter_cfg.id, mfilter_cfg.mask, mfilter_cfg.is_ext);
        TEST_ESP_OK(twai_node_config_mask_filter(node_hdl, i, &mfilter_cfg));
        TEST_ESP_OK(twai_node_enable(node_hdl));
        test_random_trans_generator(node_hdl, 30);
        TEST_ASSERT_EQUAL(7, test_ctrl[1]);     // must receive 7 of 30 frames under filter config

        test_ctrl[0] = 1;
        test_ctrl[1] = 0;
        mfilter_cfg.id = 0;
        mfilter_cfg.mask = 0;
        printf("Change filter %d to receive ALL: id 0x%lx mask 0x%lx\n", i, mfilter_cfg.id, mfilter_cfg.mask);
        TEST_ESP_OK(twai_node_disable(node_hdl));
        TEST_ESP_OK(twai_node_config_mask_filter(node_hdl, i, &mfilter_cfg));
        TEST_ESP_OK(twai_node_enable(node_hdl));
        test_random_trans_generator(node_hdl, 20);
        TEST_ASSERT_EQUAL(20, test_ctrl[1]);

        test_ctrl[0] = 2;
        test_ctrl[1] = 0;
        mfilter_cfg.id = 0xFFFFFFFF;
        mfilter_cfg.mask = 0xFFFFFFFF;
        printf("Disable filter %d: id 0x%lx mask 0x%lx\n", i, mfilter_cfg.id, mfilter_cfg.mask);
        TEST_ESP_OK(twai_node_disable(node_hdl));
        TEST_ESP_OK(twai_node_config_mask_filter(node_hdl, i, &mfilter_cfg));
        TEST_ESP_OK(twai_node_enable(node_hdl));
        test_random_trans_generator(node_hdl, 40);
        TEST_ASSERT_EQUAL(0, test_ctrl[1]);
        TEST_ESP_OK(twai_node_disable(node_hdl));
    }
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

//------------------ Dual Filter Test -------------------//
#if !SOC_HAS(TWAI_FD)
static IRAM_ATTR bool test_dual_filter_rx_done_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    uint8_t *test_ctrl = (uint8_t *)user_ctx;
    uint8_t recv_pkg_ptr[TWAI_FRAME_MAX_LEN];
    twai_frame_t rx_frame = {};
    rx_frame.buffer = recv_pkg_ptr;
    rx_frame.buffer_len = TWAI_FRAME_MAX_LEN;

    if (ESP_OK == twai_node_receive_from_isr(handle, &rx_frame)) {
        ESP_EARLY_LOGI("Recv", "id 0x%8x len %2d ext %d rmt %d", rx_frame.header.id, twaifd_dlc2len(rx_frame.header.dlc), rx_frame.header.ide, rx_frame.header.rtr);
        switch (test_ctrl[0]) {
        case 0:         // receive std id
            TEST_ASSERT(!rx_frame.header.ide);
            TEST_ASSERT((rx_frame.header.id >= 0x10) && (rx_frame.header.id <= 0x2f));
            break;
        case 1: break;  // receive none
        case 2:         // receive ext id
            TEST_ASSERT(rx_frame.header.ide);
            TEST_ASSERT((rx_frame.header.id >= 0x280000) || (rx_frame.header.id <= 0xfffff));
            break;
        default: TEST_ASSERT(false);
        }
        test_ctrl[1] ++;
    }
    return false;
}

TEST_CASE("twai dual 16bit mask filter (loopback)", "[twai]")
{
    uint8_t test_ctrl[2];
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 1000000;
    node_config.tx_queue_depth = TEST_TWAI_QUEUE_DEPTH;
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_loopback = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_dual_filter_rx_done_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, test_ctrl));

    printf("Testing dual filter: std id1 0x%x mask1 0x%x, id2 0x%x mask2 0x%x\n", 0x020, 0x7f0, 0x013, 0x7f8);
    test_ctrl[0] = 0;
    test_ctrl[1] = 0;
    // filter 1 receive only std id 0x02x
    // filter 2 receive only std id 0x010~0x017
    twai_mask_filter_config_t dual_config = twai_make_dual_filter(0x020, 0x7f0, 0x013, 0x7f8, false);
    TEST_ESP_OK(twai_node_config_mask_filter(node_hdl, 0, &dual_config));
    TEST_ESP_OK(twai_node_enable(node_hdl));
    test_random_trans_generator(node_hdl, 50);
    TEST_ASSERT_EQUAL(12, test_ctrl[1]);    // must receive 12 of 50 frames under filter config

    dual_config = twai_make_dual_filter(0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, false);
    printf("Testing disable filter by dual_maker, result: id %lx mask %lx\n", dual_config.id, dual_config.mask);
    TEST_ASSERT_EQUAL(0xffffffff, dual_config.id & dual_config.mask);

    printf("Testing disable filter\n");
    test_ctrl[0] = 1;
    test_ctrl[1] = 0;
    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_config_mask_filter(node_hdl, 0, &dual_config));
    TEST_ESP_OK(twai_node_enable(node_hdl));
    test_random_trans_generator(node_hdl, 40);
    TEST_ASSERT_EQUAL(0, test_ctrl[1]);

    printf("Testing dual filter: ext id1 0x%x mask1 0x%x, id2 0x%x mask2 0x%x\n", 0x0280000, 0x1ff80000, 0x0000000, 0x1ff00000);
    test_ctrl[0] = 2;
    test_ctrl[1] = 0;
    // filter 1 receive only ext id 0x028xxxxx~0x02fxxxxx
    // filter 2 receive only ext id 0x000xxxxx
    dual_config = twai_make_dual_filter(0x0280000, 0x1ff80000, 0x0000000, 0x1ff00000, true);
    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_config_mask_filter(node_hdl, 0, &dual_config));
    TEST_ESP_OK(twai_node_enable(node_hdl));
    test_random_trans_generator(node_hdl, 50);
    TEST_ASSERT_EQUAL(12, test_ctrl[1]);    // must receive 12 of 50 frames

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}
#endif

#if CONFIG_TWAI_ISR_CACHE_SAFE
static IRAM_ATTR bool test_iram_safe_rx_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    twai_frame_t *rx_frame = (twai_frame_t *)user_ctx;
    if (ESP_OK == twai_node_receive_from_isr(handle, rx_frame)) {
        esp_rom_printf(DRAM_STR("RX id 0x%x len %d ext %d brs %d esi %d\n"), rx_frame->header.id, twaifd_dlc2len(rx_frame->header.dlc), rx_frame->header.ide, rx_frame->header.brs, rx_frame->header.esi);
        rx_frame->buffer += rx_frame->buffer_len;
    }
    return false;
}

static void IRAM_ATTR test_wait_trans_done_cache_disable(void *args)
{
    twai_frame_t *rx_frame = ((twai_frame_t **)args)[0];
    uint8_t *orig_buff = ((uint8_t **)args)[1];

    esp_rom_printf(DRAM_STR("Cache disabled now !!!\n"));
    //waiting pkg receive finish
    while (rx_frame->buffer < orig_buff + TEST_TRANS_LEN) {
        esp_rom_delay_us(1000);
    }
}

TEST_CASE("twai driver cache safe (loopback)", "[twai]")
{
    // prepare test memory
    uint8_t *send_pkg_ptr = (uint8_t *)heap_caps_malloc(TEST_TRANS_LEN, MALLOC_CAP_8BIT);
    uint8_t *recv_pkg_ptr = (uint8_t *)heap_caps_malloc(TEST_TRANS_LEN, MALLOC_CAP_8BIT);
    TEST_ASSERT(send_pkg_ptr && recv_pkg_ptr);
    printf("Transmit %d bytes package in %d frames\n", TEST_TRANS_LEN, TEST_FRAME_NUM);

    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 50000; //slow bitrate to ensure cache disabled before tx_queue finish
    node_config.tx_queue_depth = TEST_FRAME_NUM;
    node_config.flags.enable_loopback = true;
    node_config.flags.enable_self_test = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_frame_t rx_frame = {};
    rx_frame.buffer = recv_pkg_ptr;
    rx_frame.buffer_len = TEST_FRAME_LEN;

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_iram_safe_rx_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, &rx_frame));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    //create and enqueue all transfers
    twai_frame_t *tx_msgs = (twai_frame_t *)heap_caps_calloc(TEST_FRAME_NUM, sizeof(twai_frame_t), MALLOC_CAP_8BIT);
    TEST_ASSERT(tx_msgs);
    for (uint32_t tx_cnt = 0; tx_cnt < TEST_FRAME_NUM; tx_cnt++) {
        tx_msgs[tx_cnt].header.id = tx_cnt | 0x400;
        tx_msgs[tx_cnt].header.ide = !!(tx_cnt % 3);
        tx_msgs[tx_cnt].buffer = send_pkg_ptr + tx_cnt * TEST_FRAME_LEN;
        tx_msgs[tx_cnt].buffer_len = ((tx_cnt + 1) == TEST_FRAME_NUM) ? (TEST_TRANS_LEN - tx_cnt * TEST_FRAME_LEN) : TEST_FRAME_LEN;
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_msgs[tx_cnt], 0));
    }

    //disable cache immediately before tx_queue finish
    void *user_data[2] = {&rx_frame, recv_pkg_ptr};
    unity_utils_run_cache_disable_stub(test_wait_trans_done_cache_disable, user_data);

    //if it is able to waiting finish, means pass the test
    free(tx_msgs);

    // check if pkg receive correct
    printf("Transaction finish, pkg check %s!!\n", memcmp(recv_pkg_ptr, send_pkg_ptr, TEST_TRANS_LEN) ? "failed" : "ok");
    TEST_ASSERT_EQUAL_HEX8_ARRAY(send_pkg_ptr, recv_pkg_ptr, TEST_TRANS_LEN);

    free(send_pkg_ptr);
    free(recv_pkg_ptr);
    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}
#endif //CONFIG_TWAI_ISR_CACHE_SAFE

static void test_twai_generate_tx_glitch(uint32_t bitrate, uint32_t offset_bits, uint32_t glitch_bits)
{
    uint32_t width_us = 1000000 / bitrate;
    esp_rom_delay_us(offset_bits * width_us);
    gpio_matrix_output(TEST_TX_GPIO, twai_periph_signals[0].tx_sig, true, false);
    esp_rom_delay_us(glitch_bits * width_us);
    gpio_matrix_output(TEST_TX_GPIO, twai_periph_signals[0].tx_sig, false, false);
}

TEST_CASE("twai bus off recovery (loopback)", "[twai]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;   // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 50000; //slow bitrate to ensure soft error trigger
    node_config.tx_queue_depth = 1;
    node_config.flags.enable_self_test = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    twai_node_status_t node_status = {};
    twai_frame_t tx_frame = {};
    tx_frame.buffer = (uint8_t *)"hello\n";
    tx_frame.buffer_len = 6;

    // send frames and trigger error, must become bus off before 50 frames
    while ((node_status.state != TWAI_ERROR_BUS_OFF) && (tx_frame.header.id < 50)) {
        printf("sending frame %ld last tec %d rec %d\n", tx_frame.header.id ++, node_status.tx_error_count, node_status.rx_error_count);
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 500));
        if (tx_frame.header.id > 3) {    // trigger error after 3 frames
            printf("trigger bit_error now!\n");
            test_twai_generate_tx_glitch(node_config.bit_timing.bitrate, 30, 2);
        }
        vTaskDelay(pdMS_TO_TICKS(100)); // some time for hardware report errors
        twai_node_get_info(node_hdl, &node_status, NULL);
    }

    // recover node
#if SOC_HAS(TWAI_FD)
    TEST_ASSERT_GREATER_THAN(200, node_status.tx_error_count);
#else
    TEST_ASSERT_EQUAL(128, node_status.tx_error_count); // TEC become 128 when bus off on legacy chips
#endif
    TEST_ASSERT_EQUAL(TWAI_ERROR_BUS_OFF, node_status.state);
    printf("node offline, start recover ...\n");
    TEST_ESP_OK(twai_node_recover(node_hdl));

    // wait node recovered
    while (node_status.state != TWAI_ERROR_ACTIVE) {
        printf("waiting ...\n");
        vTaskDelay(pdMS_TO_TICKS(1000));
        twai_node_get_info(node_hdl, &node_status, NULL);
    }
    printf("node recovered! current tec %d rec %d, continue\n", node_status.tx_error_count, node_status.rx_error_count);
    TEST_ASSERT_LESS_THAN(96, node_status.tx_error_count);
    TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 500));
    vTaskDelay(pdMS_TO_TICKS(100));

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

static IRAM_ATTR bool test_arb_error_cb(twai_node_handle_t handle, const twai_error_event_data_t *edata, void *user_ctx)
{
    esp_rom_printf("bus error: 0x%lx\n", edata->err_flags.val);
    // only arb lost or stuff err is expected, stuff_err comes from RX section after arb lost
    // test using loopback mode, arb_lost -> switch to RX -> no one is sending -> can't receive new waves -> stuff err
    TEST_ASSERT(edata->err_flags.arb_lost || edata->err_flags.stuff_err);
    return true;
}

TEST_CASE("test arb lost and stuff err", "[twai]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;   // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 50000;  //slow bitrate to ensure soft error trigger
    node_config.tx_queue_depth = 1;
    node_config.flags.enable_self_test = true;
    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_error = test_arb_error_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, NULL));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    twai_node_status_t node_status = {};
    twai_frame_t tx_frame = {};
    tx_frame.header.id = 0x7F0; // send high id range to easier trigger arb lost
    gpio_set_level(TEST_TX_GPIO, 0);
    while (node_status.state != TWAI_ERROR_BUS_OFF && (tx_frame.header.id > 0x7F0 - 10)) {
        printf("sending frame %lx last tec %d rec %d\n", tx_frame.header.id --, node_status.tx_error_count, node_status.rx_error_count);
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 500));
        if (tx_frame.header.id < 0x7F0 - 2) {    // trigger error after 2 frames
            printf("trigger arb lost now!\n");
            esp_rom_delay_us(5 * (1000000 / node_config.bit_timing.bitrate)); // trigger error at 30 bits after frame start
            gpio_matrix_output(TEST_TX_GPIO, SIG_GPIO_OUT_IDX, false, false);
            esp_rom_delay_us(2 * (1000000 / node_config.bit_timing.bitrate)); // trigger error for 2 bits
            gpio_matrix_output(TEST_TX_GPIO, twai_periph_signals[0].tx_sig, false, false);
        }
        vTaskDelay(pdMS_TO_TICKS(1000)); // some time for hardware report errors
        twai_node_get_info(node_hdl, &node_status, NULL);
    }

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

static void test_send_wait_task(void *args)
{
    const char *task_name = pcTaskGetName(NULL);
    twai_node_handle_t node_hdl = ((twai_node_handle_t *)args)[0];
    atomic_int *tasks_finished = ((atomic_int **)args)[1];
    twai_frame_t tx_frame = {};
    tx_frame.header.rtr = true;

    for (uint8_t i = 0; i < 10; i++) {
        tx_frame.header.id = 0x100 + i;
        printf("%s send %d\n", task_name, i);
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, -1));
        printf("%s wait %d\n", task_name, i);
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, -1));
    }
    printf("%s finished\n", task_name);
    atomic_fetch_add(tasks_finished, 1);
    vTaskDelete(NULL);
}

TEST_CASE("twai tx_wait_all_done thread safe", "[twai]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;    //Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 100000; //slow bitrate to ensure transmite finish during wait_all_done
    node_config.tx_queue_depth = TEST_FRAME_NUM;
    node_config.flags.enable_self_test = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    atomic_int tasks_finished = 0;
    void *args[2] = {node_hdl, &tasks_finished};
    xTaskCreate(test_send_wait_task, "task_high", 4096, args, 1, NULL);
    xTaskCreate(test_send_wait_task, "task_low ", 4096, args, 0, NULL);

    vTaskDelay(500);   //wait for tasks finished
    printf("tasks_finished: %d\n", atomic_load(&tasks_finished));
    TEST_ASSERT_EQUAL(2, atomic_load(&tasks_finished));

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

// Test data for ISR send functionality
typedef struct {
    twai_node_handle_t node;
    uint8_t rx_count;
    uint8_t tx_isr_send_count;
    uint8_t rx_isr_send_count;
    twai_frame_t tx_isr_frame;
    twai_frame_t rx_isr_frame;
    bool test_completed;
} isr_send_test_ctx_t;

static IRAM_ATTR bool test_tx_isr_send_cb(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata, void *user_ctx)
{
    isr_send_test_ctx_t *ctx = (isr_send_test_ctx_t *)user_ctx;
    twai_frame_t *isr_frame = &ctx->tx_isr_frame;

    // Test sending from TX ISR context
    if (ctx->tx_isr_send_count < 3) {
        isr_frame->header.id = 0x200 + ctx->tx_isr_send_count;
        isr_frame->header.dlc = 1;

        esp_err_t err = twai_node_transmit(handle, isr_frame, 0);  // timeout must be 0 in ISR
        if (err == ESP_OK) {
            ctx->tx_isr_send_count++;
        }
    }

    return false;
}

static IRAM_ATTR bool test_rx_isr_send_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    isr_send_test_ctx_t *ctx = (isr_send_test_ctx_t *)user_ctx;
    twai_frame_t *rx_frame = &ctx->rx_isr_frame;

    if (ESP_OK == twai_node_receive_from_isr(handle, rx_frame)) {
        ctx->rx_count++;

        // Test sending from RX ISR context (response pattern)
        if ((rx_frame->header.id >= 0x100) && (rx_frame->header.id < 0x103) && (ctx->rx_isr_send_count < 3)) {
            rx_frame->header.id = 0x300 + ctx->rx_isr_send_count;
            rx_frame->header.dlc = 1;

            esp_err_t err = twai_node_transmit(handle, rx_frame, 0);  // timeout must be 0 in ISR
            if (err == ESP_OK) {
                ctx->rx_isr_send_count++;
            }
        }

        // Mark test completed when we receive expected frames
        if (ctx->rx_count >= 9) {  // 3 initial + 3 tx_isr + 3 rx_isr responses
            ctx->test_completed = true;
        }
    }
    return false;
}

TEST_CASE("twai send from ISR context (loopback)", "[twai]")
{
    isr_send_test_ctx_t test_ctx = {};
    test_ctx.tx_isr_frame.buffer = &test_ctx.tx_isr_send_count;
    test_ctx.rx_isr_frame.buffer = &test_ctx.rx_isr_send_count;

    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 500000;
    node_config.tx_queue_depth = 10;  // Larger queue for ISR sends
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_loopback = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &test_ctx.node));

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_rx_isr_send_cb;
    user_cbs.on_tx_done = test_tx_isr_send_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(test_ctx.node, &user_cbs, &test_ctx));
    TEST_ESP_OK(twai_node_enable(test_ctx.node));

    printf("Testing ISR context sending...\n");

    // Send initial frames to trigger RX ISR responses
    for (uint8_t i = 0; i < 3; i++) {
        twai_frame_t trigger_frame = {};
        trigger_frame.header.id = 0x100 + i;
        trigger_frame.header.dlc = 1;
        trigger_frame.buffer = &i;
        trigger_frame.buffer_len = 1;

        TEST_ESP_OK(twai_node_transmit(test_ctx.node, &trigger_frame, 500));
        printf("Sent trigger frame 0x%" PRIx32 "\n", trigger_frame.header.id);
        vTaskDelay(pdMS_TO_TICKS(50));  // Allow ISR processing
    }

    // Wait for test completion
    int timeout_count = 0;
    while (!test_ctx.test_completed && timeout_count < 100) {
        vTaskDelay(pdMS_TO_TICKS(10));
        timeout_count++;
    }

    printf("Test results:\n");
    printf("  RX count: %d\n", test_ctx.rx_count);
    printf("  TX ISR sends: %d\n", test_ctx.tx_isr_send_count);
    printf("  RX ISR sends: %d\n", test_ctx.rx_isr_send_count);
    printf("  Test completed: %s\n", test_ctx.test_completed ? "YES" : "NO");

    // Verify test results
    TEST_ASSERT_TRUE(test_ctx.test_completed);
    TEST_ASSERT_EQUAL_UINT32(3, test_ctx.tx_isr_send_count);  // 3 sends from TX ISR
    TEST_ASSERT_EQUAL_UINT32(3, test_ctx.rx_isr_send_count);  // 3 sends from RX ISR
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(9, test_ctx.rx_count); // At least 9 received frames

    TEST_ESP_OK(twai_node_disable(test_ctx.node));
    TEST_ESP_OK(twai_node_delete(test_ctx.node));
}

static IRAM_ATTR bool test_dlc_range_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    twai_frame_t *rx_frame = (twai_frame_t *)user_ctx;
    if (ESP_OK == twai_node_receive_from_isr(handle, rx_frame)) {
        ESP_EARLY_LOGI("RX", "timestamp %llu frame %x [%d] %s", rx_frame->header.timestamp, rx_frame->header.id, rx_frame->header.dlc, rx_frame->buffer);
    }
    return false;
}

TEST_CASE("twai dlc range test", "[twai]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 800000;
    node_config.tx_queue_depth = TEST_FRAME_NUM;
    node_config.flags.enable_loopback = true;
    node_config.flags.enable_self_test = true;

    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    uint8_t rx_buffer[TWAI_FRAME_MAX_LEN] = {0};
    twai_frame_t rx_frame = {};
    rx_frame.buffer = rx_buffer;
    rx_frame.buffer_len = sizeof(rx_buffer);

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_dlc_range_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, &rx_frame));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    twai_frame_t tx_frame = {};
    tx_frame.header.id = TWAI_STD_ID_MASK;
    tx_frame.buffer = (uint8_t *)"hi esp32";
    for (int len = 0; len < 2 * 9; len++) { // [0:8] is 9 times
        if (len < 9) {
            tx_frame.buffer_len = len;
            tx_frame.header.dlc = 0;
        } else {
            tx_frame.buffer_len = 0;
            tx_frame.header.dlc = len % 9;
        }
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 100));
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, -1));
        TEST_ASSERT_EQUAL(len % 9, rx_frame.header.dlc);
        memset(rx_buffer, 0, sizeof(rx_buffer));
    }
    TEST_ASSERT_EQUAL(0, rx_frame.header.timestamp); // timestamp should be 0 if not enabled

    tx_frame.buffer_len = 9;
    tx_frame.header.dlc = 0;
    TEST_ESP_ERR(twai_node_transmit(node_hdl, &tx_frame, 0), ESP_ERR_INVALID_ARG);

    tx_frame.buffer_len = 0;
    tx_frame.header.dlc = TWAIFD_FRAME_MAX_DLC + 1;
    TEST_ESP_ERR(twai_node_transmit(node_hdl, &tx_frame, 0), ESP_ERR_INVALID_ARG);

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

#define MS_TO_TWAI_TICK(time_ms, resolution) ((time_ms) * (resolution / 1000))
TEST_CASE("twai rx timestamp", "[twai]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 800000;
    node_config.tx_queue_depth = TEST_FRAME_NUM;
    node_config.flags.enable_loopback = true;
    node_config.flags.enable_self_test = true;

    for (uint32_t resolution = 1000; resolution <= 10000000; resolution *= 100) {
#if CONFIG_IDF_TARGET_ESP32H4
        if (resolution > 1000000) {
            continue;   // h4 clk_src [32M, 96M] can't accurate support resolutions > 1MHz
        }
#endif
        node_config.timestamp_resolution_hz = resolution;
        printf("\nTesting resolution %ld\n", resolution);
        if (ESP_OK != twai_new_node_onchip(&node_config, &node_hdl)) {
            continue;
        }

        uint8_t rx_buffer[TWAI_FRAME_MAX_LEN] = {0};
        twai_frame_t rx_frame = {};
        rx_frame.buffer = rx_buffer;
        rx_frame.buffer_len = sizeof(rx_buffer);

        twai_event_callbacks_t user_cbs = {};
        user_cbs.on_rx_done = test_dlc_range_cb;
        TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, &rx_frame));
        TEST_ESP_OK(twai_node_enable(node_hdl));

        twai_frame_t tx_frame = {};
        tx_frame.buffer = (uint8_t *)"hi time";
        tx_frame.buffer_len = strlen((const char *)tx_frame.buffer);
        uint64_t time_now, time_last = MS_TO_TWAI_TICK(esp_timer_get_time() / 1000, resolution);
        for (int i = 1; i < 10; i++) {
            tx_frame.header.id = i;
            printf("\nwaiting %dms (%ld ticks) ...\n", i * 100, MS_TO_TWAI_TICK(i * 100, resolution));
            esp_rom_delay_us(i * 100 * 1000);
            TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 100));
            TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 100));

            time_now = MS_TO_TWAI_TICK(esp_timer_get_time() / 1000, resolution);
            printf("esp tick now %llu, diff %u\n", time_now, abs(time_now - rx_frame.header.timestamp));
            TEST_ASSERT_INT32_WITHIN(MAX(resolution / 100, 5), rx_frame.header.timestamp, time_now);
            TEST_ASSERT_INT32_WITHIN(MAX(resolution / 100, 5), MS_TO_TWAI_TICK(i * 100, resolution), rx_frame.header.timestamp - time_last);
            time_last = rx_frame.header.timestamp;
        }

        printf("\n==============================================\n");
        printf("Test timestamp still alive during node disable/enable (%ld ticks)\n", MS_TO_TWAI_TICK(1000, resolution));
        TEST_ESP_OK(twai_node_disable(node_hdl));
        esp_rom_delay_us(1000 * 1000);
        TEST_ESP_OK(twai_node_enable(node_hdl));
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 100));
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 100));
        TEST_ASSERT_INT32_WITHIN(MAX(resolution / 100, 5), MS_TO_TWAI_TICK(1000, resolution), rx_frame.header.timestamp - time_last);

        TEST_ESP_OK(twai_node_disable(node_hdl));
        TEST_ESP_OK(twai_node_delete(node_hdl));
    }
}

typedef struct {
    uint64_t timestamp;
    atomic_bool done;
} tx_done_ts_ctx_t;

static IRAM_ATTR bool test_tx_done_timestamp_cb(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata, void *user_ctx)
{
    (void)handle;
    tx_done_ts_ctx_t *ctx = (tx_done_ts_ctx_t *)user_ctx;
    ctx->timestamp = edata->timestamp;
    atomic_store_explicit(&ctx->done, true, memory_order_release);
    return false;
}

TEST_CASE("twai tx done timestamp", "[twai]")
{
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 500000;
    node_config.tx_queue_depth = 1;
    node_config.flags.enable_loopback = true;
    node_config.flags.enable_self_test = true;

    twai_frame_t tx_frame = {};
    tx_frame.buffer = (uint8_t *)"tx ts";
    tx_frame.buffer_len = 5;

    const uint32_t resolutions[] = {
        0, 1000000,
#if !SOC_HAS(TWAI_FD)
        600000, // A valid Classic timebase that does not divide 1 MHz.
#endif
    };
    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_tx_done = test_tx_done_timestamp_cb;

    for (uint32_t resolution : resolutions) {
        twai_node_handle_t node_hdl;
        tx_done_ts_ctx_t ctx = {};
        node_config.timestamp_resolution_hz = resolution;
        TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));
        TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, &ctx));
        TEST_ESP_OK(twai_node_enable(node_hdl));

        const uint64_t trigger_sentinel = 0x1111222233334444ULL;
        tx_frame.header.trigger_time = trigger_sentinel;
        uint64_t before_us = esp_timer_get_time();
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 100));
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 100));
        uint64_t after_us = esp_timer_get_time();
        TEST_ASSERT_TRUE(atomic_load_explicit(&ctx.done, memory_order_acquire));
        TEST_ASSERT_EQUAL_UINT64(trigger_sentinel, tx_frame.header.trigger_time);
        if (resolution == 0) {
            TEST_ASSERT_EQUAL_UINT64(0, ctx.timestamp);
        } else {
            uint64_t before_ticks = before_us * resolution / 1000000;
            uint64_t after_ticks = after_us * resolution / 1000000;
#if SOC_HAS(TWAI_FD)
            // The FD timer starts from the system clock but runs independently.
            const uint64_t tolerance = resolution / 100;
#else
            const uint64_t tolerance = 0;
#endif
            TEST_ASSERT_TRUE(ctx.timestamp + tolerance >= before_ticks);
            TEST_ASSERT_TRUE(ctx.timestamp <= after_ticks + tolerance);
        }
        TEST_ESP_OK(twai_node_disable(node_hdl));
        TEST_ESP_OK(twai_node_delete(node_hdl));
    }
}

TEST_CASE("twai schedule transmit", "[twai]")
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 100000;
    node_config.tx_queue_depth = 10;
    node_config.flags.enable_loopback = true;
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_scheduled_tx = true;

    printf("Testing schedule feature check\n");
#if !TWAI_LL_SUPPORT(TIMESTAMP)
    TEST_ESP_ERR(twai_new_node_onchip(&node_config, &node_hdl), ESP_ERR_NOT_SUPPORTED);
    return;
#endif
    TEST_ESP_ERR(twai_new_node_onchip(&node_config, &node_hdl), ESP_ERR_INVALID_ARG);
    node_config.timestamp_resolution_hz = 1000000;
    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_frame_t rx_frame = {};
    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_rx_done = test_dlc_range_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, &rx_frame));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    twai_frame_t tx_frame[6] = {};
    uint64_t time_now = esp_timer_get_time();
    printf("time_now = %llu\n", time_now);

    printf("Testing schedule frame 1 blocks immediate frame 2\n");
    tx_frame[0].header.id = 1;
    tx_frame[0].header.trigger_time = time_now + 1000000;
    tx_frame[1].header.id = 2;
    tx_frame[1].header.trigger_time = 0;    // set 0 to send immediately but will be blocked by 1st frame
    TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame[0], 100));
    TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame[1], 100));
    TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, -1));
    // should receive 2nd frame in same time
    TEST_ASSERT_EQUAL(tx_frame[1].header.id, rx_frame.header.id);
    TEST_ASSERT_INT32_WITHIN(1000000 / 100, 1000000, rx_frame.header.timestamp - time_now);

    printf("\nTesting schedule time sequence\n");
    time_now = esp_timer_get_time();
    tx_frame[0].header.trigger_time = time_now + 1000000;
    for (int i = 1; i < 6; i++) {
        tx_frame[i].header.id = i;
        tx_frame[i].header.trigger_time = tx_frame[i - 1].header.trigger_time + i * 1000000;
        printf("Schedule frame %d after %lld s\n", i, (tx_frame[i].header.trigger_time - time_now) / 1000000);
        TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame[i], 0));
    }

    printf("\nWaiting for checking result\n");
    uint64_t last_time = rx_frame.header.timestamp;
    for (int i = 0; i < 5; i++) {
        time_now = esp_timer_get_time();
        int second_cnt = 0;
        while (rx_frame.header.timestamp == last_time) {
            vTaskDelay(1);
            second_cnt++;
            if (second_cnt % 1000 == 0) {   // print time every 1 second
                esp_rom_printf("%d ", second_cnt / 1000);
            }
        }
        last_time = rx_frame.header.timestamp;
        printf("\nFrame %d received after %d s\n", i, second_cnt / 1000);
        TEST_ASSERT_INT32_WITHIN(1000000 / 100, second_cnt * 1000, rx_frame.header.timestamp - time_now);
    }

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

static IRAM_ATTR bool test_event_tx_done_cb(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata, void *user_ctx)
{
    *((bool *)user_ctx) = true;
    return false;
}

static void test_driver_event_group(void *args)
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO; // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 500000;
    node_config.tx_queue_depth = 1;
    node_config.flags.enable_loopback = true;
    node_config.flags.enable_self_test = true;
    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    bool tx_done = false;
    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_tx_done = test_event_tx_done_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, &tx_done));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    twai_frame_t tx_frame = {};
    TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 100));

    // TX done ISR has pended xEventGroupSetBitsFromISR now, but this high-priority
    // task get run before lower-priority timer task, so xEventGroupSetBitsFromISR not actually finish now.
    while (!tx_done);
    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));

    // alloc some memory to let deleted node's memory got polluted
    void *blocks[20] = {};
    for (int i = 1; i < 20; i++) {
        blocks[i] = heap_caps_calloc(i, 8, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    for (int i = 0; i < 20; i++) {
        free(blocks[i]);
    }
    vTaskDelete(NULL);
}

//   twai_task           twai_isr               timer task
//      tx                  |                        |
//       |               tx done                     |
//       |          trigger timer task               |
//       |             to set event                  |
//  delete node                            (low priority not run)
//                                           (start set event
//                                           but node deleted)
//===============================================================
TEST_CASE("twai delete event group before setbits", "[twai]")
{
    // let twai task higher than timer task so it can run first
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(test_driver_event_group, "twai_del", 4096, NULL, configTIMER_TASK_PRIORITY + 1, NULL));
    vTaskDelay(pdMS_TO_TICKS(500));
}

static volatile bool s_twai_rx_bad_frame;
static const uint8_t s_twai_rx_expected_data[8] = {0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67, 0x89};

static IRAM_ATTR bool test_twai_repro_rx_done_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    uint8_t data[8] = {};
    twai_frame_t frame = {};
    frame.buffer = data;
    frame.buffer_len = sizeof(data);

    if (twai_node_receive_from_isr(handle, &frame) == ESP_OK) {
        ESP_EARLY_LOGI("Loopback RX", "data=%02X %02X %02X %02X %02X %02X %02X %02X",
                       data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7]);
        if (frame.header.id == 0x1 && !frame.header.ide &&
                twaifd_dlc2len(frame.header.dlc) == sizeof(s_twai_rx_expected_data) &&
                memcmp(data, s_twai_rx_expected_data, sizeof(s_twai_rx_expected_data)) != 0) {
            s_twai_rx_bad_frame = true;
            ESP_EARLY_LOGE("RX", "data error");
        }
    }
    return false;
}

// Test for errata TWAI_LL_HAS_TX_FRAME_ISSUE
#define TEST_FRAME_DATA_PHASE_OFFSET 68 // [56:88] is almost middle of the data phase for a ext frame
TEST_CASE("twai tx error not leads rx data shift (loopback)", "[twai]")
{
    s_twai_rx_bad_frame = false;

    twai_node_handle_t node_hdl = NULL;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 50000;
    node_config.tx_queue_depth = 1;
    node_config.flags.enable_self_test = true;
    node_config.flags.enable_loopback = true;
    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_event_callbacks_t cbs = {};
    cbs.on_rx_done = test_twai_repro_rx_done_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &cbs, NULL));
    TEST_ESP_OK(twai_node_enable(node_hdl));

    uint8_t tx_data[7] = {0x98, 0x76, 0x54, 0x32, 0x10, 0xfe, 0xdc};
    twai_frame_t tx_frame = {};
    tx_frame.header.id = 0x5000;
    tx_frame.header.ide = true;
    tx_frame.header.dlc = sizeof(tx_data);
    tx_frame.buffer = tx_data;
    tx_frame.buffer_len = sizeof(tx_data);

    TEST_ESP_OK(twai_node_transmit(node_hdl, &tx_frame, 100));
    // generate 2 bits glitch on tx data phase
    test_twai_generate_tx_glitch(node_config.bit_timing.bitrate, TEST_FRAME_DATA_PHASE_OFFSET, 2);
    vTaskDelay(pdMS_TO_TICKS(20));

    twai_frame_t verify_frame = {};
    verify_frame.header.id = 0x1;
    verify_frame.header.dlc = sizeof(s_twai_rx_expected_data);
    verify_frame.buffer = (uint8_t *)s_twai_rx_expected_data;
    verify_frame.buffer_len = sizeof(s_twai_rx_expected_data);
    // send 2 frames to verify the loopback RX data
    TEST_ESP_OK(twai_node_transmit(node_hdl, &verify_frame, 100));
    TEST_ESP_OK(twai_node_transmit(node_hdl, &verify_frame, 100));
    vTaskDelay(pdMS_TO_TICKS(100));

    TEST_ASSERT_FALSE(s_twai_rx_bad_frame);
    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

typedef struct {
    atomic_int done;
    atomic_int failed;
    const twai_frame_t *last_failed;
    bool failed_after_bus_off;
    atomic_bool bus_off;
} test_bus_off_ctx_t;

static IRAM_ATTR bool test_bus_off_tx_done_cb(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata, void *user_ctx)
{
    test_bus_off_ctx_t *ctx = (test_bus_off_ctx_t *)user_ctx;
    if (!edata->is_tx_success) {
        ctx->last_failed = edata->done_tx_frame;
        ctx->failed_after_bus_off = ctx->bus_off;
        ctx->failed++;
    }
    ctx->done++;
    return false;
}

static IRAM_ATTR bool test_bus_off_state_cb(twai_node_handle_t handle, const twai_state_change_event_data_t *edata, void *user_ctx)
{
    ((test_bus_off_ctx_t *)user_ctx)->bus_off = (edata->new_sta == TWAI_ERROR_BUS_OFF);
    return false;
}

// Without its RX line the node reads back none of the bits it sends, so any transmission takes it to bus-off
static void test_connect_rx(bool connect)
{
    esp_rom_gpio_connect_in_signal(connect ? TEST_TX_GPIO : GPIO_MATRIX_CONST_ONE_INPUT, twai_periph_signals[0].rx_sig, false);
}

static void test_wait_node_state(twai_node_handle_t node_hdl, twai_error_state_t state)
{
    twai_node_status_t node_status = {};
    for (int i = 0; i < 100; i++) {
        TEST_ESP_OK(twai_node_get_info(node_hdl, &node_status, NULL));
        if (node_status.state == state) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    TEST_ASSERT_EQUAL(state, node_status.state);
}

static twai_node_handle_t test_new_bus_off_node(test_bus_off_ctx_t *ctx)
{
    twai_node_handle_t node_hdl;
    twai_onchip_node_config_t node_config = {};
    node_config.io_cfg.tx = TEST_TX_GPIO;
    node_config.io_cfg.rx = TEST_TX_GPIO;   // Using same pin for test without transceiver
    node_config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    node_config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    node_config.bit_timing.bitrate = 100000;
    node_config.fail_retry_cnt = -1;
    node_config.tx_queue_depth = 4;
    node_config.flags.enable_self_test = true;
    TEST_ESP_OK(twai_new_node_onchip(&node_config, &node_hdl));

    twai_event_callbacks_t user_cbs = {};
    user_cbs.on_tx_done = test_bus_off_tx_done_cb;
    user_cbs.on_state_change = test_bus_off_state_cb;
    TEST_ESP_OK(twai_node_register_event_callbacks(node_hdl, &user_cbs, ctx));
    TEST_ESP_OK(twai_node_enable(node_hdl));
    return node_hdl;
}

// The first frame takes the node to bus-off, the others stay queued
static void test_send_until_bus_off(twai_node_handle_t node_hdl, test_bus_off_ctx_t *ctx, twai_frame_t *frames, int frame_num)
{
    int done_before = ctx->done;
    int failed_before = ctx->failed;
    test_connect_rx(false);
    for (int i = 0; i < frame_num; i++) {
        frames[i] = {};
        frames[i].header.id = 0x100 + i;
        TEST_ESP_OK(twai_node_transmit(node_hdl, &frames[i], 500));
    }
    test_wait_node_state(node_hdl, TWAI_ERROR_BUS_OFF);
    vTaskDelay(pdMS_TO_TICKS(10));

    TEST_ASSERT_EQUAL(done_before + 1, ctx->done);
    TEST_ASSERT_EQUAL(failed_before + 1, ctx->failed);
    TEST_ASSERT_EQUAL_PTR(&frames[0], ctx->last_failed);
    TEST_ASSERT_TRUE(ctx->failed_after_bus_off);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, twai_node_transmit(node_hdl, &frames[0], 0));
    test_connect_rx(true);
}

TEST_CASE("twai tx done once per frame across bus off (loopback)", "[twai]")
{
    test_bus_off_ctx_t ctx = {};
    twai_frame_t frames[4];
    twai_node_handle_t node_hdl = test_new_bus_off_node(&ctx);

    for (int round = 1; round <= 5; round++) {
        test_send_until_bus_off(node_hdl, &ctx, frames, 4);
        TEST_ESP_OK(twai_node_recover(node_hdl));
        test_wait_node_state(node_hdl, TWAI_ERROR_ACTIVE);
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 1000));
        vTaskDelay(pdMS_TO_TICKS(10));
        TEST_ASSERT_EQUAL(4 * round, ctx.done);
        TEST_ASSERT_EQUAL(round, ctx.failed);
    }

    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}

TEST_CASE("twai disable in bus off (loopback)", "[twai]")
{
    test_bus_off_ctx_t ctx = {};
    twai_frame_t frames[4];
    twai_node_handle_t node_hdl = test_new_bus_off_node(&ctx);

    for (int round = 1; round <= 5; round++) {
        // the last round leaves the queue empty
        int frame_num = (round == 5) ? 1 : 4;
        test_send_until_bus_off(node_hdl, &ctx, frames, frame_num);
        if (round % 2) {
            TEST_ESP_OK(twai_node_recover(node_hdl));
        }
        TEST_ESP_OK(twai_node_disable(node_hdl));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, twai_node_disable(node_hdl));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, twai_node_recover(node_hdl));
        vTaskDelay(pdMS_TO_TICKS(50));
        TEST_ASSERT_EQUAL(4 * (round - 1) + 1, ctx.done);

        TEST_ESP_OK(twai_node_enable(node_hdl));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, twai_node_enable(node_hdl));
        test_wait_node_state(node_hdl, TWAI_ERROR_ACTIVE);
        TEST_ESP_OK(twai_node_transmit_wait_all_done(node_hdl, 1000));
        vTaskDelay(pdMS_TO_TICKS(10));
        TEST_ASSERT_EQUAL(4 * (round - 1) + frame_num, ctx.done);
        TEST_ASSERT_EQUAL(round, ctx.failed);
    }

    test_send_until_bus_off(node_hdl, &ctx, frames, 1);
    TEST_ESP_OK(twai_node_disable(node_hdl));
    TEST_ESP_OK(twai_node_delete(node_hdl));
}
