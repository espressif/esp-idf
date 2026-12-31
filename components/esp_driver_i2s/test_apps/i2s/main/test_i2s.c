/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif
#include "driver/gpio.h"
#include "hal/dma_types.h"
#include "esp_private/gpio.h"
#include "esp_err.h"
#include "esp_attr.h"
#include "esp_memory_utils.h"
#include "unity.h"
#include "unity_test_utils.h"
#include "math.h"
#include "esp_rom_gpio.h"
#include "hal/i2s_periph.h"
#include "hal/i2s_types.h"
#include "driver/i2s_std.h"
#include "driver/i2s_common.h"
#include "soc/soc_caps.h"
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
#include "driver/i2s_etm.h"
#include "driver/gptimer.h"
#include "esp_etm.h"
#endif
#if SOC_I2S_SUPPORTS_PDM
#include "driver/i2s_pdm.h"
#endif
#if SOC_I2S_SUPPORTS_TDM
#include "driver/i2s_tdm.h"
#endif
#include "hal/i2s_hal.h"
#include "esp_private/i2s_platform.h"
#include "driver/uart.h"

#include "../../test_inc/test_i2s.h"

#if I2S_LL_GET(INST_NUM) > 1 && !CONFIG_ESP32P4_SELECTS_REV_LESS_V3
#define I2S_TEST_MODE_SLAVE_TO_MASTER 0
#define I2S_TEST_MODE_MASTER_TO_SLAVE 1

// mode: 0, master rx, slave tx. mode: 1, master tx, slave rx.
static void i2s_test_io_config(int mode)
{
    // Connect internal signals using IO matrix.
    gpio_func_sel(MASTER_BCK_IO, PIN_FUNC_GPIO);
    gpio_func_sel(MASTER_WS_IO, PIN_FUNC_GPIO);
    gpio_func_sel(DATA_OUT_IO, PIN_FUNC_GPIO);

    gpio_set_direction(MASTER_BCK_IO, GPIO_MODE_INPUT_OUTPUT);
    gpio_set_direction(MASTER_WS_IO, GPIO_MODE_INPUT_OUTPUT);
    gpio_set_direction(DATA_OUT_IO, GPIO_MODE_INPUT_OUTPUT);

    switch (mode) {
#if I2S_LL_GET(INST_NUM) > 1
    case I2S_TEST_MODE_SLAVE_TO_MASTER: {
        esp_rom_gpio_connect_out_signal(MASTER_BCK_IO, i2s_periph_signal[0].m_rx_bck_sig, 0, 0);
        esp_rom_gpio_connect_in_signal(MASTER_BCK_IO, i2s_periph_signal[1].s_tx_bck_sig, 0);

        esp_rom_gpio_connect_out_signal(MASTER_WS_IO, i2s_periph_signal[0].m_rx_ws_sig, 0, 0);
        esp_rom_gpio_connect_in_signal(MASTER_WS_IO, i2s_periph_signal[1].s_tx_ws_sig, 0);

        esp_rom_gpio_connect_out_signal(DATA_OUT_IO, i2s_periph_signal[1].data_out_sig, 0, 0);
        esp_rom_gpio_connect_in_signal(DATA_OUT_IO, i2s_periph_signal[0].data_in_sig, 0);
    }
    break;

    case I2S_TEST_MODE_MASTER_TO_SLAVE: {
        esp_rom_gpio_connect_out_signal(MASTER_BCK_IO, i2s_periph_signal[0].m_tx_bck_sig, 0, 0);
        esp_rom_gpio_connect_in_signal(MASTER_BCK_IO, i2s_periph_signal[1].s_rx_bck_sig, 0);

        esp_rom_gpio_connect_out_signal(MASTER_WS_IO, i2s_periph_signal[0].m_tx_ws_sig, 0, 0);
        esp_rom_gpio_connect_in_signal(MASTER_WS_IO, i2s_periph_signal[1].s_rx_ws_sig, 0);

        esp_rom_gpio_connect_out_signal(DATA_OUT_IO, i2s_periph_signal[0].data_out_sig, 0, 0);
        esp_rom_gpio_connect_in_signal(DATA_OUT_IO, i2s_periph_signal[1].data_in_sig, 0);
    }
    break;
#endif
    default: {
        TEST_FAIL_MESSAGE("error: mode not supported");
    }
    break;
    }
}
#endif

void i2s_read_write_test(i2s_chan_handle_t tx_chan, i2s_chan_handle_t rx_chan)
{
#define I2S_SEND_BUF_LEN    100
#define I2S_RECV_BUF_LEN    10000

    size_t bytes_write = 0;
    size_t bytes_read = 0;

    bool is_success = false;

    uint8_t *send_buf = (uint8_t *)calloc(I2S_SEND_BUF_LEN, sizeof(uint8_t));
    TEST_ASSERT_NOT_NULL(send_buf);
    uint8_t *recv_buf = (uint8_t *)calloc(I2S_RECV_BUF_LEN, sizeof(uint8_t));
    TEST_ASSERT_NOT_NULL(recv_buf);

    for (int i = 0; i < I2S_SEND_BUF_LEN; i++) {
        send_buf[i] = i + 1;
    }

    // write data to slave
    TEST_ESP_OK(i2s_channel_write(tx_chan, send_buf, I2S_SEND_BUF_LEN, &bytes_write, 1000));
    TEST_ESP_OK(i2s_channel_read(rx_chan, recv_buf, I2S_RECV_BUF_LEN, &bytes_read, 1000));
    TEST_ASSERT_EQUAL_INT32(I2S_SEND_BUF_LEN, bytes_write);
    TEST_ASSERT_EQUAL_INT32(I2S_RECV_BUF_LEN, bytes_read);
    // test the read data right or not
    for (int i = 0, j = 0; i < (I2S_RECV_BUF_LEN - I2S_SEND_BUF_LEN); i++) {
        if (recv_buf[i] == 1) {
            for (j = 1; (j < I2S_SEND_BUF_LEN) && (recv_buf[i + j] == j + 1); j++) {}
            if (j == I2S_SEND_BUF_LEN) {
                is_success = true;
                goto finish;
            }
            i += j;
        }
    }
finish:
    free(send_buf);
    free(recv_buf);
    TEST_ASSERT(is_success);
}

// To check if the software logic of I2S driver is correct
TEST_CASE("I2S_basic_channel_allocation_reconfig_deleting_test", "[i2s]")
{

    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };

    i2s_chan_info_t chan_info;

    /* TX channel basic test */
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.mode == I2S_COMM_MODE_NONE);

    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.mode == I2S_COMM_MODE_STD);
    std_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx_handle, &std_cfg.slot_cfg));
    std_cfg.clk_cfg.sample_rate_hz = 44100;
    TEST_ESP_OK(i2s_channel_reconfig_std_clock(tx_handle, &std_cfg.clk_cfg));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2s_channel_get_info(tx_handle, &chan_info));

    /* Exhaust test */
    std_cfg.gpio_cfg.mclk = -1;
    i2s_chan_handle_t tx_ex[I2S_LL_GET(INST_NUM)] = {};
    for (int i = 0; i < I2S_LL_GET(INST_NUM); i++) {
        TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_ex[i], NULL));
        TEST_ESP_OK(i2s_channel_init_std_mode(tx_ex[i], &std_cfg));
        TEST_ESP_OK(i2s_channel_enable(tx_ex[i]));
    }
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    for (int i = 0; i < I2S_LL_GET(INST_NUM); i++) {
        TEST_ESP_OK(i2s_channel_disable(tx_ex[i]));
        TEST_ESP_OK(i2s_del_channel(tx_ex[i]));
    }

    /* Duplex channel basic test */
    chan_cfg.id = I2S_NUM_0;    // Specify port id to I2S port 0
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == rx_handle);
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    /* Lazy initialize std duplex test */
    chan_cfg.id = I2S_NUM_0;    // Specify port id to I2S port 0
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == NULL);
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == rx_handle);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

#if SOC_I2S_SUPPORTS_TDM
    /* Lazy initialize tdm duplex test */
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == NULL);
    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO, 0x0F),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    TEST_ESP_OK(i2s_channel_init_tdm_mode(tx_handle, &tdm_cfg));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(rx_handle, &tdm_cfg));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == rx_handle);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
#endif

    /* Repeat to check if a same port can be allocated again */
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    /* Hold the occupation */
    TEST_ESP_OK(i2s_platform_acquire_occupation(I2S_CTLR_HP, I2S_NUM_0, "test_i2s"));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_platform_release_occupation(I2S_CTLR_HP, I2S_NUM_0));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}

#if SOC_I2S_HW_VERSION_2 && SOC_I2S_SUPPORTS_TDM
/* Cover the relaxed lazy-duplex constitution conditions:
 * Two channels constitute full-duplex when they share the same valid WS/BCK pins,
 * the same BCLK/WS inversion settings and the same frame timing (sample rate + total frame bits),
 * even if their slot layout (mode / slot number / slot bit width) or MCLK configuration differs. */
TEST_CASE("I2S_lazy_duplex_constitution_boundary_test", "[i2s]")
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_chan_info_t chan_info;
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    /* STD stereo 32-bit => 2 slots * 32 bits = 64 bits per frame */
    i2s_std_config_t std_64bit = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    /* TDM 4-slot 16-bit => 4 slots * 16 bits = 64 bits per frame (same frame width, different slot layout) */
    i2s_tdm_config_t tdm_64bit = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO, 0x0F),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };

    /* Case 1: STD and TDM with the same frame width and identical BCLK/WS config can constitute duplex
     *         across modes. The pair channel handle should be retrievable from either side. */
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_64bit));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(tx_handle, &tdm_64bit));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == rx_handle);
    TEST_ASSERT_EQUAL(I2S_ROLE_SLAVE, chan_info.role);
    TEST_ESP_OK(i2s_channel_get_info(rx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == tx_handle);
    TEST_ASSERT_EQUAL(I2S_ROLE_MASTER, chan_info.role);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    /* Case 2: Different frame width (STD 16-bit => 32 bits vs TDM => 64 bits) must NOT constitute duplex. */
    i2s_std_config_t std_32bit = std_64bit;
    std_32bit.slot_cfg = (i2s_std_slot_config_t)I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_32bit));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(tx_handle, &tdm_64bit));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == NULL);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    /* Case 3: Same frame width and BCLK/WS pins but different MCLK/external clock configs can still
     *         constitute duplex. */
    i2s_std_config_t std_diff_mclk = std_64bit;
    std_diff_mclk.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_384;
    std_diff_mclk.clk_cfg.ext_clk_freq_hz = 24000000;
    std_diff_mclk.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_diff_mclk.gpio_cfg.invert_flags.mclk_inv = true;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_64bit));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_diff_mclk));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == rx_handle);
    TEST_ESP_OK(i2s_channel_get_info(rx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == tx_handle);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    /* Case 4: WS/BCK left unused (-1) on both channels must NOT constitute duplex even if everything
     *         else matches, because there is no shared clock line to combine. */
    i2s_std_config_t std_no_clk_pin = std_64bit;
    std_no_clk_pin.gpio_cfg.bclk = I2S_GPIO_UNUSED;
    std_no_clk_pin.gpio_cfg.ws = I2S_GPIO_UNUSED;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_no_clk_pin));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_no_clk_pin));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.pair_chan == NULL);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}
#endif // SOC_I2S_HW_VERSION_2 && SOC_I2S_SUPPORTS_TDM

static volatile bool task_run_flag;
static volatile bool read_task_success = true;
static volatile bool write_task_success = true;

#define TEST_I2S_DATA 0x78

static void i2s_read_check_task(void *args)
{
    i2s_chan_handle_t rx_handle = (i2s_chan_handle_t)args;
    uint8_t *recv_buf = (uint8_t *)calloc(1, 2000);
    TEST_ASSERT(recv_buf);
    size_t recv_size = 0;

    while (task_run_flag) {
        TEST_ASSERT_EQUAL(i2s_channel_read(rx_handle, recv_buf, 2000, &recv_size, 300), ESP_OK);
        TEST_ASSERT_EQUAL(recv_buf[0], TEST_I2S_DATA);
    }

    free(recv_buf);
    vTaskDelete(NULL);
}

static void i2s_read_task(void *args)
{
    i2s_chan_handle_t rx_handle = (i2s_chan_handle_t)args;
    uint8_t *recv_buf = (uint8_t *)calloc(1, 2000);
    TEST_ASSERT(recv_buf);
    size_t recv_size = 0;
    esp_err_t ret = ESP_OK;
    uint32_t cnt = 1;

    while (task_run_flag) {
        ret = i2s_channel_read(rx_handle, recv_buf, 2000, &recv_size, 300);
        if (ret == ESP_ERR_TIMEOUT) {
            printf("Read timeout count: %"PRIu32"\n", cnt++);
            read_task_success = false;
        }
    }

    free(recv_buf);
    vTaskDelete(NULL);
}

static void i2s_write_task(void *args)
{
    i2s_chan_handle_t tx_handle = (i2s_chan_handle_t)args;
    uint8_t *send_buf = (uint8_t *)calloc(1, 2000);
    TEST_ASSERT(send_buf);
    memset(send_buf, TEST_I2S_DATA, 2000);
    size_t send_size = 0;
    esp_err_t ret = ESP_OK;
    uint32_t cnt = 1;

    while (task_run_flag) {
        ret = i2s_channel_write(tx_handle, send_buf, 2000, &send_size, 300);
        if (ret == ESP_ERR_TIMEOUT) {
            printf("Write timeout count: %"PRIu32"\n", cnt++);
            write_task_success = false;
        }
    }

    free(send_buf);
    vTaskDelete(NULL);
}

static void i2s_reconfig_task(void *args)
{
    i2s_chan_handle_t tx_handle = (i2s_chan_handle_t)args;
    i2s_chan_info_t chan_info;
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    i2s_chan_handle_t rx_handle = chan_info.pair_chan;
    int cnt = 1;

    while (task_run_flag) {
        /* Reconfig the slot while reading / writing */
        i2s_std_slot_config_t slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO);
        TEST_ESP_OK(i2s_channel_disable(tx_handle));
        TEST_ESP_OK(i2s_channel_disable(rx_handle));
        printf("[%d] Reconfiguring the slot...\n", cnt);
        TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx_handle, &slot_cfg));
        TEST_ESP_OK(i2s_channel_reconfig_std_slot(rx_handle, &slot_cfg));
        TEST_ESP_OK(i2s_channel_enable(tx_handle));
        TEST_ESP_OK(i2s_channel_enable(rx_handle));
        vTaskDelay(pdMS_TO_TICKS(200));

        /* Reconfig the clock while reading / writing */
        i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE / 2);
        TEST_ESP_OK(i2s_channel_disable(tx_handle));
        TEST_ESP_OK(i2s_channel_disable(rx_handle));
        printf("[%d] Reconfiguring the clock...\n", cnt);
        TEST_ESP_OK(i2s_channel_reconfig_std_clock(tx_handle, &clk_cfg));
        TEST_ESP_OK(i2s_channel_reconfig_std_clock(rx_handle, &clk_cfg));
        TEST_ESP_OK(i2s_channel_enable(tx_handle));
        TEST_ESP_OK(i2s_channel_enable(rx_handle));
        vTaskDelay(pdMS_TO_TICKS(200));

        /* Reconfig the gpio while reading / writing */
        i2s_std_gpio_config_t gpio_cfg = {
            .mclk = MASTER_MCK_IO,
            .bclk = MASTER_WS_IO,
            .ws = MASTER_BCK_IO,
            .dout = DATA_IN_IO,
            .din = DATA_IN_IO,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        };
        TEST_ESP_OK(i2s_channel_disable(tx_handle));
        TEST_ESP_OK(i2s_channel_disable(rx_handle));
        printf("[%d] Reconfiguring the gpio...\n", cnt);
        TEST_ESP_OK(i2s_channel_reconfig_std_gpio(tx_handle, &gpio_cfg));
        TEST_ESP_OK(i2s_channel_reconfig_std_gpio(rx_handle, &gpio_cfg));
        TEST_ESP_OK(i2s_channel_enable(tx_handle));
        TEST_ESP_OK(i2s_channel_enable(rx_handle));
        vTaskDelay(pdMS_TO_TICKS(200));

        cnt++;
    }

    vTaskDelete(NULL);
}

TEST_CASE("I2S_thread_concurrent_safety_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = MASTER_MCK_IO,
            .bclk = MASTER_BCK_IO,
            .ws = MASTER_WS_IO,
            .dout = DATA_OUT_IO,
            .din = DATA_OUT_IO,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
    /* Enable the channels before creating reading/writing task*/
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));

    task_run_flag = true;
    /* reading task to keep reading */
    xTaskCreate(i2s_read_task, "i2s_read_task", 4096, rx_handle, 5, NULL);
    /* writing task to keep writing */
    xTaskCreate(i2s_write_task, "i2s_write_task", 4096, tx_handle, 5, NULL);
    /* reconfig task to reconfigure the settings every 200 ms */
    xTaskCreate(i2s_reconfig_task, "i2s_reconfig_task", 4096, tx_handle, 6, NULL);

    /* Wait 3 seconds to see if any failures occur */
    vTaskDelay(pdMS_TO_TICKS(4000));

    /* Stop those three tasks */
    task_run_flag = false;

    /* Wait for the three thread deleted */
    vTaskDelay(pdMS_TO_TICKS(1000));

    /* Disable the channels, they will keep waiting until the current reading / writing finished */
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    /* Delete the channels */
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}

TEST_CASE("I2S_lazy_duplex_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = MASTER_MCK_IO,
            .bclk = MASTER_BCK_IO,
            .ws = MASTER_WS_IO,
            .dout = DATA_OUT_IO,
            .din = DATA_OUT_IO,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    /* Part 1: test common lazy duplex mode */
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    printf("Enabled TX channel\n");

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
    /* Enable the channels before creating reading/writing task*/
    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    printf("Enabled RX channel\n");

    task_run_flag = true;
    /* writing task to keep writing */
    xTaskCreate(i2s_write_task, "i2s_write_task", 4096, tx_handle, 5, NULL);
    printf("TX started\n");
    vTaskDelay(pdMS_TO_TICKS(1000));
    /* reading task to keep reading */
    xTaskCreate(i2s_read_check_task, "i2s_read_check_task", 4096, rx_handle, 5, NULL);
    printf("RX started\n");

    /* Wait 1 seconds to see if any failures occur */
    vTaskDelay(pdMS_TO_TICKS(1000));
    printf("Finished\n");

    /* Stop those three tasks */
    task_run_flag = false;

    /* Wait for the three thread deleted */
    vTaskDelay(pdMS_TO_TICKS(1000));

    /* Disable the channels, they will keep waiting until the current reading / writing finished */
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    /* Delete the channels */
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    /* Part 2: Test no lazy duplex mode with port auto assignment */
    chan_cfg.id = I2S_NUM_AUTO;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));

    /* Change the config to not constitute full-duplex */
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.ws = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.dout = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.din = I2S_GPIO_UNUSED;
#if CONFIG_IDF_TARGET_ESP32S2
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_init_std_mode(tx_handle, &std_cfg));
    /* Delete the channels */
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
    return;
#else
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
#endif

#if CONFIG_IDF_TARGET_ESP32
    /* On ESP32, if failed to constitute full-duplex with `I2S_NUM_AUTO`,
       the channel will be re-assigned to the next availableport */
    i2s_chan_info_t chan_info;
    TEST_ESP_OK(i2s_channel_get_info(rx_handle, &chan_info));
    TEST_ASSERT(chan_info.id == I2S_NUM_0);
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &chan_info));
    TEST_ASSERT(chan_info.id == I2S_NUM_1);
#endif

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));

    task_run_flag = true;
    read_task_success = true;
    write_task_success = true;
    /* writing task to keep writing */
    xTaskCreate(i2s_write_task, "i2s_write_task", 4096, tx_handle, 5, NULL);
    printf("TX started\n");
    vTaskDelay(pdMS_TO_TICKS(1000));
    /* reading task to keep reading */
    xTaskCreate(i2s_read_task, "i2s_read_task", 4096, rx_handle, 5, NULL);
    printf("RX started\n");

    /* Wait 1 seconds to see if any failures occur */
    vTaskDelay(pdMS_TO_TICKS(1000));
    printf("Finished\n");

    /* Stop those three tasks */
    task_run_flag = false;

    /* Wait for the three thread deleted */
    vTaskDelay(pdMS_TO_TICKS(1000));

    /* Disable the channels, they will keep waiting until the current reading / writing finished */
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    /* Delete the channels */
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
    /* Check if the reading and writing tasks are successful */
    TEST_ASSERT(read_task_success);
    TEST_ASSERT(write_task_success);
}

static bool whether_contains_exapected_data(uint16_t *src, uint32_t src_len, uint32_t src_step, uint32_t start_val, uint32_t val_step)
{
    uint32_t val = start_val;
    uint32_t index_step = 1;
    for (int i = 0; val < 100 && i < src_len; i += index_step) {
        if (src[i] == val) {
            if (val == start_val && i < src_len - 8) {
                printf("start index: %d ---> \n%d %d %d %d %d %d %d %d\n", i,
                       src[i], src[i + 1], src[i + 2], src[i + 3],
                       src[i + 4], src[i + 5], src[i + 6], src[i + 7]);
            }
            index_step = src_step;
            val += val_step;
        } else {
            index_step = 1;
            val = start_val;
        }
    }

    return val >= 100;
}

/**
 * @brief Test mono and stereo mode of I2S by loopback
 * @note  Only rx channel distinguish left mono and right mono, tx channel does not
 * @note  1. Check switch mono/stereo by 'i2s_set_clk'
 *        2. Check rx right mono and left mono (requiring tx works in stereo mode)
 *        3. Check tx mono (requiring rx works in stereo mode)
 */
TEST_CASE("I2S_mono_stereo_loopback_test", "[i2s]")
{
#define WRITE_BUF_LEN  2000
#define READ_BUF_LEN   4000
#define RETEY_TIMES    3

    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    bool is_failed = false;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 8;
    chan_cfg.dma_frame_num = 128;
    i2s_std_config_t tx_std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        // In stereo mode
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = MASTER_MCK_IO,
            .bclk = MASTER_BCK_IO,
            .ws = MASTER_WS_IO,
            .dout = DATA_OUT_IO,
            .din = DATA_OUT_IO,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    i2s_std_config_t rx_std_cfg = tx_std_cfg;
    rx_std_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_MONO;
    rx_std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;

    /* TX channel basic test */
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &rx_std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &tx_std_cfg));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));

    uint16_t *w_buf = calloc(1, WRITE_BUF_LEN);
    uint16_t *r_buf = calloc(1, READ_BUF_LEN);
    size_t w_bytes = 0;
    size_t r_bytes = 0;
    uint32_t retry = 0;
    for (int n = 0; n < WRITE_BUF_LEN / 2; n++) {
        w_buf[n] = n % 100;
    }

    /* rx right mono test
     * tx format: 0x00[L] 0x01[R] 0x02[L] 0x03[R] ...
     * rx receive: 0x01[R] 0x03[R] ... */
    TEST_ESP_OK(i2s_channel_write(tx_handle, w_buf, WRITE_BUF_LEN, &w_bytes, portMAX_DELAY));
    for (retry = 0; retry < RETEY_TIMES; retry++) {
        TEST_ESP_OK(i2s_channel_read(rx_handle, r_buf, READ_BUF_LEN, &r_bytes, portMAX_DELAY));
#if CONFIG_IDF_TARGET_ESP32
        /* The data of tx/rx channels are flipped on ESP32 */
        for (int n = 0; n < READ_BUF_LEN / 2; n += 2) {
            int16_t temp = r_buf[n];
            r_buf[n] = r_buf[n + 1];
            r_buf[n + 1] = temp;
        }
#endif
        /* Expected: 1 3 5 7 9 ... 97 99 */
        if (whether_contains_exapected_data(r_buf, READ_BUF_LEN / 2, 1, 1, 2)) {
            break;
        }
    }
    if (retry >= RETEY_TIMES) {
        printf("rx right mono test failed\n");
        is_failed = true;
        goto err;
    }
    printf("rx right mono test passed\n");

    /* rx left mono test
     * tx format: 0x00[L] 0x01[R] 0x02[L] 0x03[R] ...
     * rx receive: 0x00[R] 0x02[R] ... */
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    rx_std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(rx_handle, &rx_std_cfg.slot_cfg));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_write(tx_handle, w_buf, WRITE_BUF_LEN, &w_bytes, portMAX_DELAY));
    for (retry = 0; retry < RETEY_TIMES; retry++) {
        TEST_ESP_OK(i2s_channel_read(rx_handle, r_buf, READ_BUF_LEN, &r_bytes, portMAX_DELAY));
#if CONFIG_IDF_TARGET_ESP32
        /* The data of tx/rx channels are flipped on ESP32 */
        for (int n = 0; n < READ_BUF_LEN / 2; n += 2) {
            int16_t temp = r_buf[n];
            r_buf[n] = r_buf[n + 1];
            r_buf[n + 1] = temp;
        }
#endif
        /* Expected: 2 4 6 8 10 ... 96 98 */
        if (whether_contains_exapected_data(r_buf, READ_BUF_LEN / 2, 1, 2, 2)) {
            break;
        }
    }
    if (retry >= RETEY_TIMES) {
        printf("rx left mono test failed\n");
        is_failed = true;
        goto err;
    }
    printf("rx left mono test passed\n");

    /* tx/rx stereo test
     * tx format: 0x00[L] 0x01[R] 0x02[L] 0x03[R] ...
     * rx receive: 0x00[L] 0x01[R] 0x02[L] 0x03[R] ... */
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    rx_std_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    rx_std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(rx_handle, &rx_std_cfg.slot_cfg));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_write(tx_handle, w_buf, WRITE_BUF_LEN, &w_bytes, portMAX_DELAY));
    for (retry = 0; retry < RETEY_TIMES; retry++) {
        TEST_ESP_OK(i2s_channel_read(rx_handle, r_buf, READ_BUF_LEN, &r_bytes, portMAX_DELAY));
        /* Expected: 1 2 3 4 ... 98 99 */
        if (whether_contains_exapected_data(r_buf, READ_BUF_LEN / 2, 1, 1, 1)) {
            break;
        }
    }
    if (retry >= RETEY_TIMES) {
        printf("tx/rx stereo test failed\n");
        is_failed = true;
        goto err;
    }
    printf("tx/rx stereo test passed\n");

#if !CONFIG_IDF_TARGET_ESP32 // the 16 bit channel sequence on ESP32 is incorrect
    /* tx mono rx stereo test
     * tx format: 0x01[L] 0x01[R] 0x02[L] 0x02[R] ...
     * rx receive: 0x01[L] 0x01[R] 0x02[L] 0x02[R] ... */
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    i2s_std_slot_config_t std_slot = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx_handle, &std_slot));
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(rx_handle, &rx_std_cfg.slot_cfg));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_write(tx_handle, w_buf, WRITE_BUF_LEN, &w_bytes, portMAX_DELAY));
    for (retry = 0; retry < RETEY_TIMES; retry++) {
        TEST_ESP_OK(i2s_channel_read(rx_handle, r_buf, READ_BUF_LEN, &r_bytes, portMAX_DELAY));
        /* Expected: 1 x 2 x 3 x ... 98 x 99 */
        if (whether_contains_exapected_data(r_buf, READ_BUF_LEN / 2, 2, 1, 1)) {
            break;
        }
    }
    if (retry >= RETEY_TIMES) {
        printf("tx mono rx stereo test failed\n");
        is_failed = true;
        goto err;
    }
    printf("tx mono rx stereo test passed\n");
#endif

err:
    if (is_failed) {
        for (int i = 0; i < READ_BUF_LEN / 2; i++) {
            printf("%x ", r_buf[i]);
        }
        printf("\n");
    }
    free(w_buf);
    free(r_buf);
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
    TEST_ASSERT_FALSE(is_failed);
}

TEST_CASE("I2S_memory_leak_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };

    /* The first operation will always take some memory */
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
    std_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx_handle, &std_cfg.slot_cfg));
    std_cfg.clk_cfg.sample_rate_hz = 44100;
    TEST_ESP_OK(i2s_channel_reconfig_std_clock(tx_handle, &std_cfg.clk_cfg));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    int memory_left = esp_get_free_heap_size();
    printf("\r\nHeap size before: %d\n", memory_left);
    for (int i = 0; i < 30; i++) {
        TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
        TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
        TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
        std_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
        TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx_handle, &std_cfg.slot_cfg));
        std_cfg.clk_cfg.sample_rate_hz = 44100;
        TEST_ESP_OK(i2s_channel_reconfig_std_clock(tx_handle, &std_cfg.clk_cfg));
        TEST_ESP_OK(i2s_del_channel(tx_handle));
        TEST_ESP_OK(i2s_del_channel(rx_handle));
        TEST_ASSERT(memory_left == esp_get_free_heap_size());
    }
    printf("\r\nHeap size after: %"PRIu32"\n", esp_get_free_heap_size());
}

#if SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
static IRAM_ATTR bool i2s_record_external_ram_buf(i2s_chan_handle_t handle, i2s_event_data_t *event, void *user_ctx)
{
    *((volatile bool *)user_ctx) |= esp_ptr_external_ram(event->dma_buf);
    return false;
}
#endif

/* Re-enable after disable checks that the circular DMA link restarts from its head. */
static void i2s_std_master_loopback_test(bool dma_buffer_in_psram)
{
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_buffer_in_psram = dma_buffer_in_psram;
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    std_cfg.gpio_cfg.din = std_cfg.gpio_cfg.dout;
#if SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
    volatile bool tx_in_ext = false;
    volatile bool rx_in_ext = false;
#endif

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
#if SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
    if (dma_buffer_in_psram) {
        i2s_event_callbacks_t tx_cbs = {
            .on_sent = i2s_record_external_ram_buf,
        };
        i2s_event_callbacks_t rx_cbs = {
            .on_recv = i2s_record_external_ram_buf,
        };
        TEST_ESP_OK(i2s_channel_register_event_callback(tx_handle, &tx_cbs, (void *)&tx_in_ext));
        TEST_ESP_OK(i2s_channel_register_event_callback(rx_handle, &rx_cbs, (void *)&rx_in_ext));
    }
#endif

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    /* Loopback data may remain valid if TX and RX clocks pause together, so this does not prove waveform continuity. */
    i2s_read_write_test(tx_handle, rx_handle);
#if CONFIG_PM_ENABLE
    printf("PM locks while I2S is enabled (psram_dma=%d)\n", dma_buffer_in_psram);
    TEST_ESP_OK(esp_pm_dump_locks(stdout));
#endif
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    i2s_read_write_test(tx_handle, rx_handle);
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));

#if SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
    if (dma_buffer_in_psram) {
        TEST_ASSERT_TRUE(tx_in_ext);
        TEST_ASSERT_TRUE(rx_in_ext);
    }
#endif
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}

TEST_CASE("I2S_loopback_test", "[i2s]")
{
    i2s_std_master_loopback_test(false);

#if SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
    i2s_std_master_loopback_test(true);
#endif
}

#if !(SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM)
TEST_CASE("I2S_psram_dma_buffer_rejected_when_unavailable", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    chan_cfg.dma_buffer_in_psram = true;
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_new_channel(&chan_cfg, &tx_handle, NULL));
}
#endif

#if CONFIG_I2S_ISR_IRAM_SAFE && SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
TEST_CASE("I2S_psram_auto_clear_rejected_with_iram_safe", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    chan_cfg.dma_buffer_in_psram = true;

    chan_cfg.auto_clear_before_cb = true;
    chan_cfg.auto_clear_after_cb = false;
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_new_channel(&chan_cfg, &tx_handle, NULL));

    chan_cfg.auto_clear_before_cb = false;
    chan_cfg.auto_clear_after_cb = true;
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_new_channel(&chan_cfg, &tx_handle, NULL));
}
#endif

#if SOC_I2S_SUPPORTS_TDM
#define I2S_TDM_INTEGRITY_MAGIC            0xA55A5AA5UL
#define I2S_TDM_INTEGRITY_DESC_NUM         6
#define I2S_TDM_INTEGRITY_FRAME_NUM        32
#define I2S_TDM_INTEGRITY_DMA_FRAMES       (I2S_TDM_INTEGRITY_DESC_NUM * I2S_TDM_INTEGRITY_FRAME_NUM)
#define I2S_TDM_INTEGRITY_VERIFY_FRAMES    1024
#define I2S_TDM_INTEGRITY_SEND_FRAMES      (I2S_TDM_INTEGRITY_VERIFY_FRAMES + I2S_TDM_INTEGRITY_FRAME_NUM)
#define I2S_TDM_INTEGRITY_TIMEOUT_MS       2000

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint32_t seq_inv;
    uint32_t checksum;
} i2s_tdm_integrity_frame_t;

_Static_assert(sizeof(i2s_tdm_integrity_frame_t) == 16, "TDM integrity frame must be 16 bytes");

static uint32_t i2s_tdm_integrity_checksum(uint32_t magic, uint32_t seq, uint32_t seq_inv)
{
    /* Mix seq before combining with seq_inv so seq ^ ~seq cannot collapse to a constant. */
    uint32_t c = magic ^ (seq * 0x9E3779B1UL);
    c = (c << 7) | (c >> 25);
    return c ^ seq_inv ^ 0x13579BDFUL;
}

static void i2s_tdm_integrity_fill_frame(i2s_tdm_integrity_frame_t *frame, uint32_t seq)
{
    frame->magic = I2S_TDM_INTEGRITY_MAGIC;
    frame->seq = seq;
    frame->seq_inv = ~seq;
    frame->checksum = i2s_tdm_integrity_checksum(frame->magic, frame->seq, frame->seq_inv);
}

static bool i2s_tdm_integrity_frame_valid(const i2s_tdm_integrity_frame_t *frame)
{
    return frame->magic == I2S_TDM_INTEGRITY_MAGIC &&
           frame->seq_inv == ~frame->seq &&
           frame->checksum == i2s_tdm_integrity_checksum(frame->magic, frame->seq, frame->seq_inv);
}

typedef struct {
    i2s_chan_handle_t tx_handle;
    const uint8_t *buf;
    size_t len;
    SemaphoreHandle_t start_sem;
    SemaphoreHandle_t done_sem;
    volatile esp_err_t ret;
} i2s_tdm_integrity_writer_ctx_t;

static void i2s_tdm_integrity_writer_task(void *args)
{
    i2s_tdm_integrity_writer_ctx_t *ctx = (i2s_tdm_integrity_writer_ctx_t *)args;
    size_t bytes_written = 0;
    xSemaphoreTake(ctx->start_sem, portMAX_DELAY);
    ctx->ret = i2s_channel_write(ctx->tx_handle, ctx->buf, ctx->len, &bytes_written,
                                 I2S_TDM_INTEGRITY_TIMEOUT_MS);
    if (ctx->ret == ESP_OK && bytes_written != ctx->len) {
        ctx->ret = ESP_ERR_INVALID_SIZE;
    }
    xSemaphoreGive(ctx->done_sem);
    /* Suspend so the test task can delete this task synchronously and reclaim its stack/TCB before leak checks. */
    vTaskSuspend(NULL);
}

static void i2s_tdm_integrity_loopback_test(bool dma_buffer_in_psram)
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx_handle = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = I2S_TDM_INTEGRITY_DESC_NUM;
    chan_cfg.dma_frame_num = I2S_TDM_INTEGRITY_FRAME_NUM;
    chan_cfg.dma_buffer_in_psram = dma_buffer_in_psram;

    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO, 0x0F),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    tdm_cfg.gpio_cfg.din = tdm_cfg.gpio_cfg.dout;
    /* Full-duplex RX is forced to slave; default mclk/bclk=3 is below the driver's measured minimum of 4. */
    tdm_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_512;
#if CONFIG_IDF_TARGET_ESP32S31
    // S31 uses XTAL as default clock source, which cannot support high sample rate in this test
    tdm_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
#endif
    const size_t send_bytes = I2S_TDM_INTEGRITY_SEND_FRAMES * sizeof(i2s_tdm_integrity_frame_t);
    const size_t recv_bytes = I2S_TDM_INTEGRITY_FRAME_NUM * sizeof(i2s_tdm_integrity_frame_t);
    i2s_tdm_integrity_frame_t *send_frames = calloc(I2S_TDM_INTEGRITY_SEND_FRAMES, sizeof(i2s_tdm_integrity_frame_t));
    i2s_tdm_integrity_frame_t *preamble_frames = calloc(I2S_TDM_INTEGRITY_DMA_FRAMES,
                                                        sizeof(i2s_tdm_integrity_frame_t));
    uint8_t *recv_buf = calloc(1, recv_bytes);
    TEST_ASSERT_NOT_NULL(send_frames);
    TEST_ASSERT_NOT_NULL(preamble_frames);
    TEST_ASSERT_NOT_NULL(recv_buf);

    for (uint32_t i = 0; i < I2S_TDM_INTEGRITY_SEND_FRAMES; i++) {
        i2s_tdm_integrity_fill_frame(&send_frames[i], i);
    }

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(tx_handle, &tdm_cfg));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(rx_handle, &tdm_cfg));

    size_t bytes_preloaded = 0;
    const size_t preamble_bytes = I2S_TDM_INTEGRITY_DMA_FRAMES * sizeof(i2s_tdm_integrity_frame_t);
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, preamble_frames, preamble_bytes, &bytes_preloaded));
    TEST_ASSERT_EQUAL(preamble_bytes, bytes_preloaded);
    free(preamble_frames);

    SemaphoreHandle_t writer_start_sem = xSemaphoreCreateBinary();
    SemaphoreHandle_t writer_done_sem = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(writer_start_sem);
    TEST_ASSERT_NOT_NULL(writer_done_sem);
    i2s_tdm_integrity_writer_ctx_t writer_ctx = {
        .tx_handle = tx_handle,
        .buf = (const uint8_t *)send_frames,
        .len = send_bytes,
        .start_sem = writer_start_sem,
        .done_sem = writer_done_sem,
        .ret = ESP_FAIL,
    };
    TaskHandle_t writer_handle = NULL;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(i2s_tdm_integrity_writer_task, "i2s_tdm_wr", 4096,
                                                      &writer_ctx, 5, &writer_handle, xPortGetCoreID()));

    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreGive(writer_start_sem));

    const TickType_t read_timeout_ticks = pdMS_TO_TICKS(I2S_TDM_INTEGRITY_TIMEOUT_MS);
    const TickType_t read_start_ticks = xTaskGetTickCount();
    bool synced = false;
    bool frame_aligned = true;
    bool frame_valid = true;
    bool sequence_valid = true;
    uint32_t expected_seq = 0;
    uint32_t received_seq = 0;
    uint32_t verified = 0;
    esp_err_t read_ret = ESP_OK;

    while (verified < I2S_TDM_INTEGRITY_VERIFY_FRAMES && frame_valid && sequence_valid) {
        TickType_t elapsed_ticks = xTaskGetTickCount() - read_start_ticks;
        if (elapsed_ticks >= read_timeout_ticks) {
            break;
        }
        uint32_t remaining_ms = pdTICKS_TO_MS(read_timeout_ticks - elapsed_ticks);
        if (remaining_ms == 0) {
            remaining_ms = 1;
        }

        size_t bytes_read = 0;
        read_ret = i2s_channel_read(rx_handle, recv_buf, recv_bytes, &bytes_read, remaining_ms);
        frame_aligned = bytes_read % sizeof(i2s_tdm_integrity_frame_t) == 0;
        if (!frame_aligned) {
            break;
        }

        const i2s_tdm_integrity_frame_t *recv_frames = (const i2s_tdm_integrity_frame_t *)recv_buf;
        const size_t recv_frame_count = bytes_read / sizeof(i2s_tdm_integrity_frame_t);
        for (size_t i = 0; i < recv_frame_count && verified < I2S_TDM_INTEGRITY_VERIFY_FRAMES; i++) {
            if (!synced) {
                if (i2s_tdm_integrity_frame_valid(&recv_frames[i])) {
                    expected_seq = recv_frames[i].seq;
                    synced = true;
                } else {    // skip non-synced preamble frames
                    continue;
                }
            }

            if (!i2s_tdm_integrity_frame_valid(&recv_frames[i])) {
                frame_valid = false;
                break;
            }
            received_seq = recv_frames[i].seq;
            if (received_seq != expected_seq) {
                sequence_valid = false;
                break;
            }
            expected_seq++;
            verified++;
        }

        if (read_ret != ESP_OK) {
            break;
        }
    }

    BaseType_t writer_done = xSemaphoreTake(writer_done_sem, pdMS_TO_TICKS(I2S_TDM_INTEGRITY_TIMEOUT_MS + 1000));
    TEST_ASSERT_EQUAL(pdTRUE, writer_done);
    unity_utils_task_delete(writer_handle);
    vSemaphoreDelete(writer_start_sem);
    vSemaphoreDelete(writer_done_sem);

    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    free(send_frames);
    free(recv_buf);
    TEST_ESP_OK(writer_ctx.ret);
    TEST_ASSERT_TRUE_MESSAGE(read_ret == ESP_OK || read_ret == ESP_ERR_TIMEOUT, "failed to read TDM integrity frames");
    TEST_ASSERT_TRUE_MESSAGE(frame_aligned, "received partial TDM integrity frame");
    TEST_ASSERT_TRUE_MESSAGE(synced, "failed to find TDM integrity sync frame\n");
    TEST_ASSERT_TRUE_MESSAGE(frame_valid, "corrupted TDM integrity frame after sync");
    if (!sequence_valid) {
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(expected_seq, received_seq, "non-contiguous TDM integrity sequence");
    }
    TEST_ASSERT_EQUAL_UINT32(I2S_TDM_INTEGRITY_VERIFY_FRAMES, verified);
}

TEST_CASE("I2S_tdm_integrity_loopback_test", "[i2s]")
{
    i2s_tdm_integrity_loopback_test(false);
#if SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
    i2s_tdm_integrity_loopback_test(true);
#endif
}
#endif // SOC_I2S_SUPPORTS_TDM

#if I2S_LL_GET(INST_NUM) > 1 && !CONFIG_ESP32P4_SELECTS_REV_LESS_V3
TEST_CASE("I2S_master_write_slave_read_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    i2s_chan_config_t mst_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_chan_config_t slv_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);

    i2s_std_config_t std_mst_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };

    i2s_std_config_t std_slv_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_SLAVE_DEFAULT_PIN,
    };

    TEST_ESP_OK(i2s_new_channel(&mst_chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_new_channel(&slv_chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_mst_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_slv_cfg));
    i2s_test_io_config(I2S_TEST_MODE_MASTER_TO_SLAVE);

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));

    i2s_read_write_test(tx_handle, rx_handle);

    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}

TEST_CASE("I2S_master_read_slave_write_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    i2s_chan_config_t mst_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_chan_config_t slv_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
    i2s_std_config_t std_mst_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };

    i2s_std_config_t std_slv_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_SLAVE_DEFAULT_PIN,
    };

    TEST_ESP_OK(i2s_new_channel(&mst_chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_new_channel(&slv_chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_slv_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_mst_cfg));
    i2s_test_io_config(I2S_TEST_MODE_SLAVE_TO_MASTER);

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));

    i2s_read_write_test(tx_handle, rx_handle);

    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}
#endif

/*------------------------------ Clock Test --------------------------------*/
#define TEST_I2S_UART_PORT      UART_NUM_1

void i2s_test_check_sample_rate(i2s_chan_handle_t rx_chan, uint32_t expected_rate_hz,
                                uint32_t error_divisor)
{
    TEST_ASSERT_NOT_NULL(rx_chan);
    TEST_ASSERT_NOT_EQUAL_UINT32(0, expected_rate_hz);
    TEST_ASSERT_NOT_EQUAL_UINT32(0, error_divisor);

    uart_bitrate_detect_config_t uart_cfg = {
        .rx_io_num = MASTER_WS_IO,
        .source_clk = UART_SCLK_DEFAULT,
    };

    // Route the I2S WS signal to the GPIO monitored by UART
    gpio_func_sel(MASTER_WS_IO, PIN_FUNC_GPIO);
    gpio_set_direction(MASTER_WS_IO, GPIO_MODE_INPUT_OUTPUT);
    esp_rom_gpio_connect_out_signal(MASTER_WS_IO, i2s_periph_signal[0].m_rx_ws_sig, 0, 0);

#if SOC_UART_SUPPORT_RTC_CLK
    // Use a slower clock source to avoid period counter overflow at low sample rates
    uart_cfg.source_clk = expected_rate_hz < 20000 ? UART_SCLK_RTC : UART_SCLK_DEFAULT;
#endif
    TEST_ESP_OK(i2s_channel_enable(rx_chan));
    TEST_ESP_OK(uart_detect_bitrate_start(TEST_I2S_UART_PORT, &uart_cfg));
    esp_rom_delay_us(1 * 1000); // Waiting for hardware totally started

    uart_bitrate_res_t uart_res = {};
    TEST_ESP_OK(uart_detect_bitrate_stop(TEST_I2S_UART_PORT, true, &uart_res));
    TEST_ESP_OK(i2s_channel_disable(rx_chan));
    TEST_ASSERT_NOT_EQUAL_UINT32(0, uart_res.pos_period);

    uint32_t real_sample_rate = (uart_res.clk_freq_hz + uart_res.pos_period / 2) / uart_res.pos_period;
    printf("[%"PRIu32" Hz] measured sample rate: %"PRIu32" Hz, error: %"PRId32" Hz\n",
           expected_rate_hz, real_sample_rate, (int32_t)real_sample_rate - (int32_t)expected_rate_hz);

    uint32_t expected_error_hz = expected_rate_hz / error_divisor;
    TEST_ASSERT_UINT32_WITHIN(expected_error_hz, expected_rate_hz, real_sample_rate);
}

void i2s_test_common_sample_rate(i2s_chan_handle_t rx_chan, i2s_std_clk_config_t *clk_cfg,
                                 uint32_t error_divisor)
{
    TEST_ASSERT_NOT_NULL(rx_chan);
    TEST_ASSERT_NOT_NULL(clk_cfg);

    const uint32_t test_freq[] = {
        8000,  10000, 11025, 12000, 16000, 22050,
        24000, 32000, 44100, 48000, 64000, 88200,
        96000, 128000, 144000, 196000
    };
    int case_cnt = sizeof(test_freq) / sizeof(uint32_t);
#if I2S_LL_DEFAULT_CLK_FREQ == 96000000
    // 196000 Hz sample rate doesn't support on PLL_96M target
    case_cnt = 15;
#endif
#if I2S_LL_SUPPORT(XTAL)
    // Can't support a very high sample rate while using XTAL as clock source
    if (clk_cfg->clk_src == I2S_CLK_SRC_XTAL) {
        case_cnt = 10;
    }
#endif
#if CONFIG_IDF_ENV_FPGA
    // Limit the test sample rate on FPGA platform due to the low frequency it supports.
    case_cnt = 10;
#endif
    for (int i = 0; i < case_cnt; i++) {
        clk_cfg->sample_rate_hz = test_freq[i];
        TEST_ESP_OK(i2s_channel_reconfig_std_clock(rx_chan, clk_cfg));
        i2s_test_check_sample_rate(rx_chan, test_freq[i], error_divisor);
    }
}

TEST_CASE("I2S_default_PLL_clock_test", "[i2s]")
{
    i2s_chan_handle_t rx_handle;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));

#ifdef I2S_LL_DEFAULT_CLK_SRC
    std_cfg.clk_cfg.clk_src = I2S_LL_DEFAULT_CLK_SRC;
#endif
    // expected error < 2%
    i2s_test_common_sample_rate(rx_handle, &std_cfg.clk_cfg, 50);
#if I2S_LL_SUPPORT(XTAL)
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_XTAL;
    // expected error < 2%
    i2s_test_common_sample_rate(rx_handle, &std_cfg.clk_cfg, 50);
#endif
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}

static IRAM_ATTR bool i2s_rx_queue_overflow_callback(i2s_chan_handle_t handle, i2s_event_data_t *event, void *user_ctx)
{
    int *cnt = (int *)user_ctx;
    (*cnt)++;
    return false;
}
#include "esp_clk_tree.h"
TEST_CASE("I2S_package_lost_test", "[i2s]")
{
    /* Steps of calculate appropriate parameters of I2S buffer:
     * Known by user: sample_rate = 144k, data_bit_width = 32, slot_num = 2, polling_cycle = 10 ms
     * 1. dma_buffer_size = dma_frame_num * slot_num * data_bit_width / 8 <= DMA_MAX_ALIGNED_SIZE
     *    dma_frame_num <= DMA_MAX_ALIGNED_SIZE / data_bit_width / slot_num * 8, dma_frame_num is as big as possible.
     *    interrupt_interval = dma_frame_num / sample_rate = 3.549 ms
     * 2. dma_desc_num > polling_cycle / interrupt_interval = cell(2.818) = 3
     * 3. recv_buffer_size > dma_desc_num * dma_buffer_size = 3 * DMA_MAX_ALIGNED_SIZE */
#if SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
#define TEST_RECV_BUF_LEN   (3 * DMA_DESCRIPTOR_BUFFER_MAX_SIZE_64B_ALIGNED)
#else
#define TEST_RECV_BUF_LEN   (3 * DMA_DESCRIPTOR_BUFFER_MAX_SIZE_4B_ALIGNED)
#endif
    i2s_chan_handle_t rx_handle;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 3;
#if SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
    chan_cfg.dma_frame_num = 504;
#else
    chan_cfg.dma_frame_num = 511;
#endif
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
#if CONFIG_IDF_TARGET_ESP32S31  // esp32s31 doesn't support PLL as clock source, use APLL instead
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
    uint32_t ret_freq_value = 0;
    esp_clk_tree_src_set_freq_hz(I2S_CLK_SRC_APLL, 125000000, &ret_freq_value);
    printf("APLL frequency: %"PRIu32" Hz\n", ret_freq_value);
#endif

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));
    i2s_event_callbacks_t cbs = {
        .on_recv = NULL,
        .on_recv_q_ovf = i2s_rx_queue_overflow_callback,
        .on_sent = NULL,
        .on_send_q_ovf = NULL,
    };
    int count = 0;
    TEST_ESP_OK(i2s_channel_register_event_callback(rx_handle, &cbs, &count));

    uint32_t test_freq[] = {16000, 32000, 48000, 64000, 96000, 128000, 144000};
#if CONFIG_IDF_TARGET_ESP32P4
    uint32_t test_num = 4;
#else
    uint32_t test_num = sizeof(test_freq) / sizeof(uint32_t);
#endif  // CONFIG_IDF_TARGET_ESP32P4
    uint8_t *data = (uint8_t *)calloc(TEST_RECV_BUF_LEN, sizeof(uint8_t));
    size_t bytes_read = 0;
    int i;
    for (i = 0; i < test_num; i++) {
        printf("Testing %"PRIu32" Hz sample rate\n", test_freq[i]);
        std_cfg.clk_cfg.sample_rate_hz = test_freq[i];
        TEST_ESP_OK(i2s_channel_reconfig_std_clock(rx_handle, &std_cfg.clk_cfg));
        TEST_ESP_OK(i2s_channel_enable(rx_handle));
        for (int j = 0; j < 10; j++) {
            TEST_ESP_OK(i2s_channel_read(rx_handle, (void *)data, TEST_RECV_BUF_LEN, &bytes_read, portMAX_DELAY));
            // To simulate 10ms delay caused by other statements like data process
            vTaskDelay(1);
        }
        TEST_ESP_OK(i2s_channel_disable(rx_handle));
        if (count > 0) {
            printf("package lost detected at %"PRIu32" Hz\n", test_freq[i]);
            goto finish;
        }
    }
finish:
    TEST_ESP_OK(i2s_del_channel(rx_handle));
    free(data);
    // Test failed if package lost within 96000
    TEST_ASSERT(i == test_num);
}

#define TEST_I2S_BUF_DATA_OFFSET   100

static IRAM_ATTR bool i2s_tx_on_sent_callback(i2s_chan_handle_t handle, i2s_event_data_t *event, void *user_ctx)
{
    uint32_t *dma_buf = (uint32_t *)(event->dma_buf);
    size_t len = event->size / sizeof(uint32_t);
    for (int i = 0; i < len; i++) {
        dma_buf[i] = i + TEST_I2S_BUF_DATA_OFFSET;
    }
    return false;
}

static IRAM_ATTR bool i2s_rx_on_recv_callback(i2s_chan_handle_t handle, i2s_event_data_t *event, void *user_ctx)
{
    bool *received = (bool *)user_ctx;
    uint32_t *dma_buf = (uint32_t *)(event->dma_buf);
    size_t len = event->size / sizeof(uint32_t);
    for (int i = 0; i < len; i++) {
        if (dma_buf[i] == TEST_I2S_BUF_DATA_OFFSET) {
            for (int j = 0; i < len && dma_buf[i] == (j + TEST_I2S_BUF_DATA_OFFSET); i++, j++);
            if (i == len) {
                *received = true;
                break;
            }
        }
    }
    return false;
}

TEST_CASE("I2S_asynchronous_read_write", "[i2s]")
{
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    // Only clear the data before callback, so that won't clear the user given data in the callback
    chan_cfg.auto_clear_before_cb = true;
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    std_cfg.gpio_cfg.din = std_cfg.gpio_cfg.dout;  // GPIO loopback

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));

    i2s_event_callbacks_t cbs = {
        .on_sent = i2s_tx_on_sent_callback,
        .on_recv = i2s_rx_on_recv_callback,
    };
    bool received = false;
    TEST_ESP_OK(i2s_channel_register_event_callback(rx_handle, &cbs, &received));
    TEST_ESP_OK(i2s_channel_register_event_callback(tx_handle, &cbs, NULL));

    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));

    /* Wait until receive correct data */
    uint32_t timeout_ms = 3000;
    while (!received) {
        vTaskDelay(pdMS_TO_TICKS(10));
        timeout_ms -= 10;
        if (timeout_ms <= 0) {
            break;
        }
    }

    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));

    TEST_ASSERT(received);
}

#if SOC_I2S_SUPPORTS_PDM2PCM
TEST_CASE("I2S_PDM2PCM_existence_test", "[i2s]")
{
    i2s_chan_handle_t rx_handle;
    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    TEST_ESP_OK(i2s_new_channel(&rx_chan_cfg, NULL, &rx_handle));

    i2s_pdm_rx_config_t pdm_rx_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(16000),
        .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .clk = MASTER_BCK_IO,
            .din = DATA_IN_IO,
            .invert_flags = {
                .clk_inv = false,
            },
        },
    };
    TEST_ESP_OK(i2s_channel_init_pdm_rx_mode(rx_handle, &pdm_rx_cfg));
    TEST_ESP_OK(i2s_channel_enable(rx_handle));

    uint8_t *r_buf[64] = {};
    size_t r_bytes = 0;
    // If PDM2PCM is not supported in the hardware, it will fail to read.
    TEST_ESP_OK(i2s_channel_read(rx_handle, r_buf, 64, &r_bytes, 1000));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}
#endif

#if SOC_I2S_SUPPORTS_PDM_TX && SOC_I2S_SUPPORTS_PDM_RX
#define TEST_PDM_DIFF_DMA_DESC_NUM      (6)
#define TEST_PDM_DIFF_RX_BUF_BYTES      (2048)

#if SOC_I2S_HW_VERSION_1 || (SOC_I2S_PDM_MAX_TX_LINES > 1 && SOC_I2S_SUPPORTS_PDM2PCM)
/* Zero-DC asymmetric PCM pulse train (4 frames of +24000, 12 frames of -8000): the non-inverted
 * pin reconstructs max > |min| (max + min > 0), while the bit-inverted pin reconstructs the
 * negated waveform with |min| > max (max + min < 0). Used on HW version 1 (where PDM TX/RX
 * require the converters enabled) and for two-line DAC differential loopback (where dout2 is
 * driven by the PCM2PDM converter). */
#define TEST_PDM_PCM_SAMPLE_RATE_HZ     (16000)
#define TEST_PDM_PCM_DMA_FRAME_NUM      (256)
#define TEST_PDM_PCM_TX_BUF_BYTES       (TEST_PDM_DIFF_DMA_DESC_NUM * TEST_PDM_PCM_DMA_FRAME_NUM * sizeof(int16_t) * 2)
#define TEST_PDM_PCM_SKIP_SAMPLES       (256)
#define TEST_PDM_PCM_PERIOD_FRAMES      (16)
#define TEST_PDM_PCM_HIGH_FRAMES        (4)
#define TEST_PDM_PCM_HIGH_VAL           (24000)
#define TEST_PDM_PCM_LOW_VAL            (-8000)
#define TEST_PDM_PCM_ASYM_THRESHOLD     (4000)
#endif

#if SOC_I2S_HW_VERSION_1
#define TEST_PDM_DIFF_SAMPLE_RATE_HZ    TEST_PDM_PCM_SAMPLE_RATE_HZ
#define TEST_PDM_DIFF_DMA_FRAME_NUM     TEST_PDM_PCM_DMA_FRAME_NUM
#else
#define TEST_PDM_DIFF_SAMPLE_RATE_HZ    (1000000)
#define TEST_PDM_DIFF_DMA_FRAME_NUM     (512)
#define TEST_PDM_RAW_PATTERN            (0xE130)
#define TEST_PDM_RAW_MIN_VERIFIED_WORDS (512)
#endif
#define TEST_PDM_DIFF_TX_BUF_BYTES      (TEST_PDM_DIFF_DMA_DESC_NUM * TEST_PDM_DIFF_DMA_FRAME_NUM * sizeof(uint16_t) * 2)

static void pdm_loopback_capture(i2s_chan_handle_t tx_handle, i2s_chan_handle_t rx_handle,
                                 gpio_num_t probe_pin, const void *tx_buf, size_t tx_bytes,
                                 void *rx_buf, size_t rx_bytes)
{
    /* Clock is shared internally via sig_loopback, so keep RX clk pin unused to avoid conflicts. */
    i2s_pdm_rx_gpio_config_t rx_gpio_cfg = {
        .clk = I2S_GPIO_UNUSED,
        .din = probe_pin,
        .invert_flags = {
            .clk_inv = false,
        },
    };
    TEST_ESP_OK(i2s_channel_reconfig_pdm_rx_gpio(rx_handle, &rx_gpio_cfg));

    size_t loaded_bytes = 0;
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, tx_bytes, &loaded_bytes));
    TEST_ASSERT_EQUAL(tx_bytes, loaded_bytes);

    memset(rx_buf, 0, rx_bytes);
    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));

    size_t read_bytes = 0;
    esp_err_t read_ret = i2s_channel_read(rx_handle, rx_buf, rx_bytes, &read_bytes, 1000);
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    TEST_ESP_OK(read_ret);
    TEST_ASSERT_EQUAL(rx_bytes, read_bytes);
}

#if SOC_I2S_HW_VERSION_1 || (SOC_I2S_PDM_MAX_TX_LINES > 1 && SOC_I2S_SUPPORTS_PDM2PCM)
static void pdm_fill_asymmetric_pcm_buffer(int16_t *tx_buf, size_t frame_cnt, bool invert_right)
{
    for (size_t f = 0; f < frame_cnt; f++) {
        int16_t val = ((f % TEST_PDM_PCM_PERIOD_FRAMES) < TEST_PDM_PCM_HIGH_FRAMES) ?
                      TEST_PDM_PCM_HIGH_VAL : TEST_PDM_PCM_LOW_VAL;
        tx_buf[2 * f] = val;
        tx_buf[2 * f + 1] = invert_right ? (int16_t)(-val) : val;
    }
}

static void pdm_verify_pcm_polarity(const int16_t *rx_buf, size_t sample_cnt,
                                    gpio_num_t probe_pin, bool expect_positive)
{
    int16_t min_val = INT16_MAX;
    int16_t max_val = INT16_MIN;
    for (size_t i = TEST_PDM_PCM_SKIP_SAMPLES; i < sample_cnt; i++) {
        if (rx_buf[i] < min_val) {
            min_val = rx_buf[i];
        }
        if (rx_buf[i] > max_val) {
            max_val = rx_buf[i];
        }
    }
    int32_t peak_sum = (int32_t)max_val + (int32_t)min_val;
    if (expect_positive) {
        if (peak_sum <= TEST_PDM_PCM_ASYM_THRESHOLD) {
            printf("PDM PCM loopback mismatch on pin %d (expect_pos=1): min=%d max=%d sum=%"PRId32"\n",
                   probe_pin, min_val, max_val, peak_sum);
        }
        TEST_ASSERT_GREATER_THAN_INT32(TEST_PDM_PCM_ASYM_THRESHOLD, peak_sum);
    } else {
        if (peak_sum >= -TEST_PDM_PCM_ASYM_THRESHOLD) {
            printf("PDM PCM loopback mismatch on pin %d (expect_pos=0): min=%d max=%d sum=%"PRId32"\n",
                   probe_pin, min_val, max_val, peak_sum);
        }
        TEST_ASSERT_LESS_THAN_INT32(-TEST_PDM_PCM_ASYM_THRESHOLD, peak_sum);
    }
}
#endif

#if !SOC_I2S_HW_VERSION_1
static uint16_t pdm_rotl16(uint16_t val, int shift)
{
    shift &= 0x0F;
    if (shift == 0) {
        return val;
    }
    return (uint16_t)((val << shift) | (val >> (16 - shift)));
}

static int pdm_find_rotl16_shift(uint16_t actual, uint16_t expected)
{
    for (int shift = 0; shift < 16; shift++) {
        if (actual == pdm_rotl16(expected, shift)) {
            return shift;
        }
    }
    return -1;
}

static void pdm_verify_raw_stream(const uint16_t *rx_buf, size_t word_cnt, gpio_num_t probe_pin,
                                  uint16_t expected_pattern, size_t min_verified_words)
{
    /* Dynamically locate the first steady stereo pair matching a fixed 16-bit rotation of expected_pattern. */
    size_t sync_pos = word_cnt;
    uint16_t expected_even = 0;
    uint16_t expected_odd = 0;
    for (size_t i = 0; i + 4 <= word_cnt; i += 2) {
        int even_shift = pdm_find_rotl16_shift(rx_buf[i], expected_pattern);
        int odd_shift = pdm_find_rotl16_shift(rx_buf[i + 1], expected_pattern);
        if (even_shift >= 0 && odd_shift >= 0 &&
                rx_buf[i + 2] == rx_buf[i] && rx_buf[i + 3] == rx_buf[i + 1]) {
            sync_pos = i;
            expected_even = rx_buf[i];
            expected_odd = rx_buf[i + 1];
            break;
        }
    }

    if (sync_pos >= word_cnt) {
        size_t sample_idx = word_cnt / 2;
        printf("PDM RX sync failed on pin %d (expected 0x%04x): mid words=[0x%04x, 0x%04x, 0x%04x, 0x%04x]\n",
               probe_pin, expected_pattern,
               rx_buf[sample_idx], rx_buf[sample_idx + 1],
               rx_buf[sample_idx + 2], rx_buf[sample_idx + 3]);
    }
    TEST_ASSERT_MESSAGE(sync_pos < word_cnt, "failed to sync raw PDM stream to expected bit pattern");
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(min_verified_words, word_cnt - sync_pos);

    for (size_t i = sync_pos; i < word_cnt; i++) {
        uint16_t expected_word = (i & 1) ? expected_odd : expected_even;
        TEST_ASSERT_EQUAL_HEX16(expected_word, rx_buf[i]);
    }
}
#endif

static void pdm_capture_and_verify_diff_pin(i2s_chan_handle_t tx_handle, i2s_chan_handle_t rx_handle,
                                            gpio_num_t probe_pin, const void *tx_buf, void *rx_buf,
                                            bool expect_positive)
{
    pdm_loopback_capture(tx_handle, rx_handle, probe_pin,
                         tx_buf, TEST_PDM_DIFF_TX_BUF_BYTES,
                         rx_buf, TEST_PDM_DIFF_RX_BUF_BYTES);
#if SOC_I2S_HW_VERSION_1
    pdm_verify_pcm_polarity((const int16_t *)rx_buf, TEST_PDM_DIFF_RX_BUF_BYTES / sizeof(int16_t),
                            probe_pin, expect_positive);
#else
    uint16_t expected_pattern = expect_positive ? TEST_PDM_RAW_PATTERN : (uint16_t)(~TEST_PDM_RAW_PATTERN);
    pdm_verify_raw_stream((const uint16_t *)rx_buf, TEST_PDM_DIFF_RX_BUF_BYTES / sizeof(uint16_t),
                          probe_pin, expected_pattern, TEST_PDM_RAW_MIN_VERIFIED_WORDS);
#endif
}

TEST_CASE("I2S_PDM_TX_differential_output_loopback", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx_handle = NULL;

    i2s_chan_config_t tx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    tx_chan_cfg.dma_desc_num = TEST_PDM_DIFF_DMA_DESC_NUM;
    tx_chan_cfg.dma_frame_num = TEST_PDM_DIFF_DMA_FRAME_NUM;
    TEST_ESP_OK(i2s_new_channel(&tx_chan_cfg, &tx_handle, NULL));

    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_SLAVE);
    rx_chan_cfg.dma_desc_num = TEST_PDM_DIFF_DMA_DESC_NUM;
    rx_chan_cfg.dma_frame_num = TEST_PDM_DIFF_DMA_FRAME_NUM;
    TEST_ESP_OK(i2s_new_channel(&rx_chan_cfg, NULL, &rx_handle));

    i2s_pdm_tx_config_t pdm_tx_cfg = {
        .clk_cfg = I2S_PDM_TX_CLK_DEFAULT_CONFIG(TEST_PDM_DIFF_SAMPLE_RATE_HZ),
#if SOC_I2S_HW_VERSION_1
        .slot_cfg = I2S_PDM_TX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
#else
        .slot_cfg = I2S_PDM_TX_SLOT_RAW_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
#endif
        .gpio_cfg = {
            .clk = MASTER_WS_IO,
            .dout = DATA_OUT_IO,
            .dout_neg = DATA_IN_IO,
            .dout_differential = true,
            .invert_flags = {
                .clk_inv = false,
            },
        },
    };
    TEST_ESP_OK(i2s_channel_init_pdm_tx_mode(tx_handle, &pdm_tx_cfg));

    i2s_pdm_rx_config_t pdm_rx_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(TEST_PDM_DIFF_SAMPLE_RATE_HZ),
#if SOC_I2S_HW_VERSION_1
        .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
#else
        .slot_cfg = I2S_PDM_RX_SLOT_RAW_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
#endif
        .gpio_cfg = {
            .clk = I2S_GPIO_UNUSED,
            .din = DATA_OUT_IO,
            .invert_flags = {
                .clk_inv = false,
            },
        },
    };
#if SOC_I2S_HW_VERSION_1
    pdm_rx_cfg.clk_cfg.dn_sample_mode = I2S_PDM_DSR_16S;
#endif
    TEST_ESP_OK(i2s_channel_init_pdm_rx_mode(rx_handle, &pdm_rx_cfg));

    /* Share TX master BCK/WS internally with RX slave so RX samples synchronously with TX. */
    i2s_ll_share_bck_ws(I2S_LL_GET_HW(0), true);

    void *tx_buf = calloc(1, TEST_PDM_DIFF_TX_BUF_BYTES);
    void *rx_buf = calloc(1, TEST_PDM_DIFF_RX_BUF_BYTES);
    TEST_ASSERT_NOT_NULL(tx_buf);
    TEST_ASSERT_NOT_NULL(rx_buf);

#if SOC_I2S_HW_VERSION_1
    pdm_fill_asymmetric_pcm_buffer((int16_t *)tx_buf, TEST_PDM_DIFF_TX_BUF_BYTES / (sizeof(int16_t) * 2), false);
#else
    uint16_t *raw_tx = (uint16_t *)tx_buf;
    for (size_t i = 0; i < TEST_PDM_DIFF_TX_BUF_BYTES / sizeof(uint16_t); i++) {
        raw_tx[i] = TEST_PDM_RAW_PATTERN;
    }
#endif

    pdm_capture_and_verify_diff_pin(tx_handle, rx_handle, DATA_OUT_IO, tx_buf, rx_buf, true);
    pdm_capture_and_verify_diff_pin(tx_handle, rx_handle, DATA_IN_IO, tx_buf, rx_buf, false);

    /* Swap positive and negative pins and verify polarities flip accordingly. */
    pdm_tx_cfg.gpio_cfg.dout = DATA_IN_IO;
    pdm_tx_cfg.gpio_cfg.dout_neg = DATA_OUT_IO;
    TEST_ESP_OK(i2s_channel_reconfig_pdm_tx_gpio(tx_handle, &pdm_tx_cfg.gpio_cfg));

    pdm_capture_and_verify_diff_pin(tx_handle, rx_handle, DATA_IN_IO, tx_buf, rx_buf, true);
    pdm_capture_and_verify_diff_pin(tx_handle, rx_handle, DATA_OUT_IO, tx_buf, rx_buf, false);

    free(tx_buf);
    free(rx_buf);
    i2s_ll_share_bck_ws(I2S_LL_GET_HW(0), false);
    TEST_ESP_OK(i2s_del_channel(rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
}

#if SOC_I2S_PDM_MAX_TX_LINES > 1 && SOC_I2S_SUPPORTS_PDM2PCM
static void pdm_capture_and_verify_pcm_pin(i2s_chan_handle_t tx_handle, i2s_chan_handle_t rx_handle,
                                           gpio_num_t probe_pin, const int16_t *tx_buf, int16_t *rx_buf,
                                           bool expect_positive)
{
    pdm_loopback_capture(tx_handle, rx_handle, probe_pin,
                         tx_buf, TEST_PDM_PCM_TX_BUF_BYTES,
                         rx_buf, TEST_PDM_DIFF_RX_BUF_BYTES);
    pdm_verify_pcm_polarity(rx_buf, TEST_PDM_DIFF_RX_BUF_BYTES / sizeof(int16_t),
                            probe_pin, expect_positive);
}

TEST_CASE("I2S_PDM_TX_two_line_dac_differential_output_loopback", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx_handle = NULL;

    i2s_chan_config_t tx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    tx_chan_cfg.dma_desc_num = TEST_PDM_DIFF_DMA_DESC_NUM;
    tx_chan_cfg.dma_frame_num = TEST_PDM_PCM_DMA_FRAME_NUM;
    TEST_ESP_OK(i2s_new_channel(&tx_chan_cfg, &tx_handle, NULL));

    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_SLAVE);
    rx_chan_cfg.dma_desc_num = TEST_PDM_DIFF_DMA_DESC_NUM;
    rx_chan_cfg.dma_frame_num = TEST_PDM_PCM_DMA_FRAME_NUM;
    TEST_ESP_OK(i2s_new_channel(&rx_chan_cfg, NULL, &rx_handle));

    i2s_pdm_tx_config_t pdm_tx_cfg = {
        /* Use Fpdm = 128 * sample_rate_hz (2.048 MHz) so MCLK fits 40 MHz default clocks and matches RX DSR_16S. */
        .clk_cfg = I2S_PDM_TX_CLK_DEFAULT_CONFIG(TEST_PDM_PCM_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_PDM_TX_SLOT_DAC_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .clk = I2S_GPIO_UNUSED,
            .dout = DATA_OUT_IO,
            .dout_neg = DATA_IN_IO,
            .dout_differential = true,
            .dout2 = SLAVE_BCK_IO,
            .dout2_neg = SLAVE_WS_IO,
            .dout2_differential = true,
        },
    };
    TEST_ESP_OK(i2s_channel_init_pdm_tx_mode(tx_handle, &pdm_tx_cfg));

    i2s_pdm_rx_config_t pdm_rx_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(TEST_PDM_PCM_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .clk = I2S_GPIO_UNUSED,
            .din = DATA_OUT_IO,
        },
    };
    pdm_rx_cfg.clk_cfg.dn_sample_mode = I2S_PDM_DSR_16S;
    TEST_ESP_OK(i2s_channel_init_pdm_rx_mode(rx_handle, &pdm_rx_cfg));

    /* Share TX master BCK/WS internally with RX slave so RX samples synchronously with TX. */
    i2s_ll_share_bck_ws(I2S_LL_GET_HW(0), true);

    int16_t *tx_buf = calloc(1, TEST_PDM_PCM_TX_BUF_BYTES);
    int16_t *rx_buf = calloc(1, TEST_PDM_DIFF_RX_BUF_BYTES);
    TEST_ASSERT_NOT_NULL(tx_buf);
    TEST_ASSERT_NOT_NULL(rx_buf);

    /* Drive opposite polarities on left (dout) and right (dout2) to verify channel separation too. */
    pdm_fill_asymmetric_pcm_buffer(tx_buf, TEST_PDM_PCM_TX_BUF_BYTES / (sizeof(int16_t) * 2), true);

    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, DATA_OUT_IO, tx_buf, rx_buf, true);
    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, DATA_IN_IO, tx_buf, rx_buf, false);
    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, SLAVE_BCK_IO, tx_buf, rx_buf, false);
    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, SLAVE_WS_IO, tx_buf, rx_buf, true);

    /* Swap both differential pairs and verify polarities flip on all four pins. */
    pdm_tx_cfg.gpio_cfg.dout = DATA_IN_IO;
    pdm_tx_cfg.gpio_cfg.dout_neg = DATA_OUT_IO;
    pdm_tx_cfg.gpio_cfg.dout2 = SLAVE_WS_IO;
    pdm_tx_cfg.gpio_cfg.dout2_neg = SLAVE_BCK_IO;
    TEST_ESP_OK(i2s_channel_reconfig_pdm_tx_gpio(tx_handle, &pdm_tx_cfg.gpio_cfg));

    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, DATA_IN_IO, tx_buf, rx_buf, true);
    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, DATA_OUT_IO, tx_buf, rx_buf, false);
    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, SLAVE_WS_IO, tx_buf, rx_buf, false);
    pdm_capture_and_verify_pcm_pin(tx_handle, rx_handle, SLAVE_BCK_IO, tx_buf, rx_buf, true);

    free(tx_buf);
    free(rx_buf);
    i2s_ll_share_bck_ws(I2S_LL_GET_HW(0), false);
    TEST_ESP_OK(i2s_del_channel(rx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
}
#endif
#endif

TEST_CASE("I2S_rate_tunning", "[i2s]")
{
    i2s_chan_handle_t tx_handle;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
#if SOC_CLK_APLL_SUPPORTED
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
#endif

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));

    TEST_ESP_OK(i2s_channel_enable(tx_handle));

    i2s_tuning_info_t tune_init_res = {};
    TEST_ESP_OK(i2s_channel_tune_rate(tx_handle, NULL, &tune_init_res));
    i2s_tuning_info_t tune_info = {};
    TEST_ESP_OK(i2s_channel_disable(tx_handle));

    // Add/subtract case
    int32_t tune_val = 400;
    i2s_tuning_config_t tune_addsub_cfg = {
        .tune_mode = I2S_TUNING_MODE_ADDSUB,
        .tune_mclk_val = tune_val,
        .max_delta_mclk = 1000,
        .min_delta_mclk = -1000,
    };
    TEST_ESP_OK(i2s_channel_tune_rate(tx_handle, &tune_addsub_cfg, &tune_info));
    printf("# Addsub case: init mclk: %"PRIu32" tune val: %"PRId32" curr mclk: %"PRId32" delta mclk: %"PRId32"\n",
           tune_init_res.curr_mclk_hz, tune_val, tune_info.curr_mclk_hz, tune_info.delta_mclk_hz);
    TEST_ASSERT_UINT32_WITHIN(50, tune_init_res.curr_mclk_hz + tune_val, tune_info.curr_mclk_hz);

    // Set case
    tune_val = tune_init_res.curr_mclk_hz - 500;
    i2s_tuning_config_t tune_set_cfg = {
        .tune_mode = I2S_TUNING_MODE_SET,
        .tune_mclk_val = tune_val,
        .max_delta_mclk = 1000,
        .min_delta_mclk = -1000,
    };
    TEST_ESP_OK(i2s_channel_tune_rate(tx_handle, &tune_set_cfg, &tune_info));
    printf("# Set case: init mclk: %"PRIu32" tune val: %"PRId32" curr mclk: %"PRId32" delta mclk: %"PRId32"\n",
           tune_init_res.curr_mclk_hz, tune_val, tune_info.curr_mclk_hz, tune_info.delta_mclk_hz);
    TEST_ASSERT_UINT32_WITHIN(50, tune_val, tune_info.curr_mclk_hz);

    // Out of range case
    tune_set_cfg.min_delta_mclk = -400;
    TEST_ESP_OK(i2s_channel_tune_rate(tx_handle, &tune_set_cfg, &tune_info));
    printf("# Out of range case: init mclk: %"PRIu32" tune val: %"PRId32" curr mclk: %"PRId32" delta mclk: %"PRId32"\n",
           tune_init_res.curr_mclk_hz, tune_val, tune_info.curr_mclk_hz, tune_info.delta_mclk_hz);
    TEST_ASSERT_UINT32_WITHIN(50, tune_init_res.curr_mclk_hz + tune_set_cfg.min_delta_mclk, tune_info.curr_mclk_hz);

    // Reset case
    i2s_tuning_config_t tune_reset_cfg = {
        .tune_mode = I2S_TUNING_MODE_RESET,
    };
    TEST_ESP_OK(i2s_channel_tune_rate(tx_handle, &tune_reset_cfg, &tune_info));
    printf("# Reset case: init mclk: %"PRIu32" tune val: %"PRId32" curr mclk: %"PRId32" delta mclk: %"PRId32"\n",
           tune_init_res.curr_mclk_hz, tune_val, tune_info.curr_mclk_hz, tune_info.delta_mclk_hz);
    TEST_ASSERT_EQUAL_UINT32(tune_init_res.curr_mclk_hz, tune_info.curr_mclk_hz);

    TEST_ESP_OK(i2s_del_channel(tx_handle));
}

#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
#define I2S_TX_SYNC_TEST_TIMER_RES_HZ      (1000 * 1000)
#define I2S_TX_SYNC_TEST_ALARM_COUNT       (5000)
#define I2S_TX_SYNC_TEST_IDEAL_CNT         (1000)
#define I2S_TX_SYNC_TEST_MANUAL_THRESH     (64)
#define I2S_TX_SYNC_TEST_BUF_SIZE          (4096)

typedef struct {
    SemaphoreHandle_t sem;
    int32_t diff_count;
} i2s_tx_sync_test_ctx_t;

static IRAM_ATTR bool i2s_tx_sync_test_callback(i2s_chan_handle_t handle, const i2s_sync_event_data_t *event, void *user_ctx)
{
    (void)handle;
    i2s_tx_sync_test_ctx_t *ctx = (i2s_tx_sync_test_ctx_t *)user_ctx;
    ctx->diff_count = event->diff_count;

    BaseType_t need_yield = pdFALSE;
    xSemaphoreGiveFromISR(ctx->sem, &need_yield);
    return need_yield == pdTRUE;
}

TEST_CASE("I2S TX sync callback can be registered while running", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    std_cfg.gpio_cfg.mclk = -1;
#if CONFIG_IDF_TARGET_ESP32S31
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
#endif

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));

    i2s_event_callbacks_t dma_cbs = {
        .on_sent = i2s_tx_on_sent_callback,
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, i2s_channel_register_event_callback(tx_handle, &dma_cbs, NULL));

    i2s_event_callbacks_t sync_cbs = {
        .on_tx_sync_evt = i2s_tx_sync_test_callback,
    };
    TEST_ESP_OK(i2s_channel_register_event_callback(tx_handle, &sync_cbs, NULL));
    sync_cbs.on_tx_sync_evt = NULL;
    TEST_ESP_OK(i2s_channel_register_event_callback(tx_handle, &sync_cbs, NULL));

    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
}

TEST_CASE("I2S TX sync callback is triggered by GPTimer ETM alarm", "[i2s][etm]")
{
    i2s_chan_handle_t tx_handle = NULL;
    gptimer_handle_t timer = NULL;
    esp_etm_event_handle_t timer_event = NULL;
    esp_etm_task_handle_t i2s_sync_task = NULL;
    esp_etm_channel_handle_t etm_channel = NULL;
    uint8_t *buf = NULL;

    i2s_tx_sync_test_ctx_t cb_ctx = {
        .sem = xSemaphoreCreateBinary(),
    };
    TEST_ASSERT_NOT_NULL(cb_ctx.sem);

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 256;
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    std_cfg.gpio_cfg.mclk = -1;
#if CONFIG_IDF_TARGET_ESP32S31
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
#endif

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));

    buf = (uint8_t *)calloc(1, I2S_TX_SYNC_TEST_BUF_SIZE);
    TEST_ASSERT_NOT_NULL(buf);
    size_t bytes_loaded = 0;
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, buf, I2S_TX_SYNC_TEST_BUF_SIZE, &bytes_loaded));
    TEST_ASSERT_GREATER_THAN(0, bytes_loaded);

    i2s_tx_fifo_sync_config_t sync_cfg = {
        .auto_suppl_thresh = 0,
        .manual_suppl_thresh = I2S_TX_SYNC_TEST_MANUAL_THRESH,
        .ideal_cnt = I2S_TX_SYNC_TEST_IDEAL_CNT,
        .suppl_mode = I2S_TX_FIFO_SYNC_SUPPL_MODE_LAST_DATA,
    };
    i2s_event_callbacks_t cbs = {
        .on_tx_sync_evt = i2s_tx_sync_test_callback,
    };
    TEST_ESP_OK(i2s_channel_register_event_callback(tx_handle, &cbs, &cb_ctx));

    i2s_sync_count_t sync_count = {};
    TEST_ESP_OK(i2s_channel_get_sync_count(tx_handle, &sync_count, true));
    TEST_ESP_OK(i2s_channel_get_sync_count(tx_handle, &sync_count, false));
    printf("TX sync API before start: diff=%"PRId32", fifo=%"PRIu32", bclk=%"PRIu32"\n",
           sync_count.diff_count, sync_count.fifo_count, sync_count.bclk_count);

    i2s_etm_task_config_t i2s_task_cfg = {
        .task_type = I2S_ETM_TASK_SYNC_FIFO,
    };
    TEST_ESP_OK(i2s_new_etm_task(tx_handle, &i2s_task_cfg, &i2s_sync_task));

    gptimer_config_t timer_cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = I2S_TX_SYNC_TEST_TIMER_RES_HZ,
    };
    TEST_ESP_OK(gptimer_new_timer(&timer_cfg, &timer));
    gptimer_alarm_config_t alarm_cfg = {
        .alarm_count = I2S_TX_SYNC_TEST_ALARM_COUNT,
    };
    TEST_ESP_OK(gptimer_set_alarm_action(timer, &alarm_cfg));

    gptimer_etm_event_config_t timer_event_cfg = {
        .event_type = GPTIMER_ETM_EVENT_ALARM_MATCH,
    };
    TEST_ESP_OK(gptimer_new_etm_event(timer, &timer_event_cfg, &timer_event));

    esp_etm_channel_config_t etm_cfg = {};
    TEST_ESP_OK(esp_etm_new_channel(&etm_cfg, &etm_channel));
    TEST_ESP_OK(esp_etm_channel_connect(etm_channel, timer_event, i2s_sync_task));

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    // TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, i2s_channel_enable_tx_fifo_sync(tx_handle, true));
    TEST_ESP_OK(i2s_channel_config_tx_fifo_sync(tx_handle, &sync_cfg));
    TEST_ESP_OK(i2s_channel_enable_tx_fifo_sync(tx_handle, true));
    TEST_ESP_OK(esp_etm_channel_enable(etm_channel));
    TEST_ESP_OK(gptimer_enable(timer));
    TEST_ESP_OK(gptimer_start(timer));

    bool callback_triggered = xSemaphoreTake(cb_ctx.sem, pdMS_TO_TICKS(100)) == pdTRUE;
    printf("TX sync callback: triggered=%d, diff=%"PRId32"\n", callback_triggered, cb_ctx.diff_count);

    TEST_ESP_OK(gptimer_stop(timer));
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable_tx_fifo_sync(tx_handle, false));
    cbs.on_tx_sync_evt = NULL;
    TEST_ESP_OK(i2s_channel_register_event_callback(tx_handle, &cbs, NULL));
    TEST_ESP_OK(gptimer_disable(timer));
    TEST_ESP_OK(esp_etm_channel_disable(etm_channel));

    TEST_ESP_OK(esp_etm_del_event(timer_event));
    TEST_ESP_OK(esp_etm_del_task(i2s_sync_task));
    TEST_ESP_OK(esp_etm_del_channel(etm_channel));
    TEST_ESP_OK(gptimer_del_timer(timer));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    vSemaphoreDelete(cb_ctx.sem);
    free(buf);

    TEST_ASSERT_TRUE(callback_triggered);

    /* SYNC_CHECK fires at 0.005 s. About 48000 * 2 * 0.005 = 480 samples
     * are sent, so ideal_cnt 1000 should produce diff_count around -520.
     */
    TEST_ASSERT_INT32_WITHIN(52, -520, cb_ctx.diff_count);
}
#endif

TEST_CASE("i2s_destination_test", "[i2s]")
{
    i2s_chan_handle_t tx = NULL;
    i2s_chan_handle_t rx = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    i2s_event_callbacks_t cbs = { 0 };

    // DMA destination is the default path and should support normal callback registration for TX.
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx, &std_cfg));
    TEST_ESP_OK(i2s_channel_register_event_callback(tx, &cbs, NULL));
    TEST_ESP_OK(i2s_del_channel(tx));
    tx = NULL;

    // DMA destination is the default path and should support normal callback registration for RX.
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx, &std_cfg));
    TEST_ESP_OK(i2s_channel_register_event_callback(rx, &cbs, NULL));
    TEST_ESP_OK(i2s_del_channel(rx));
    rx = NULL;

    chan_cfg.id = I2S_NUM_AUTO;
#if SOC_I2S_SUPPORTS_BT_DEST

    // BT destination should be accepted by auto allocation and bypass DMA-only APIs on TX.
    uint8_t buf[16];
    size_t loaded = 0;
    size_t written = 0;
    size_t read_bytes = 0;

    chan_cfg.tx_destination = I2S_DESTINATION_BT;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx, NULL));
    TEST_ESP_OK(i2s_channel_init_std_mode(tx, &std_cfg));
    // DMA event callbacks rely on the DMA data path and are not available on the Bluetooth path.
    i2s_event_callbacks_t tx_dma_cbs = { .on_sent = i2s_tx_on_sent_callback };
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_channel_register_event_callback(tx, &tx_dma_cbs, NULL));
#if SOC_I2S_SUPPORTS_TX_FIFO_SYNC
    // TX FIFO sync callback is a peripheral interrupt event and is available regardless of the data path.
    i2s_event_callbacks_t tx_sync_cbs = { .on_tx_sync_evt = i2s_tx_sync_test_callback };
    TEST_ESP_OK(i2s_channel_register_event_callback(tx, &tx_sync_cbs, NULL));
#endif
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_channel_preload_data(tx, buf, sizeof(buf), &loaded));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_channel_clear_data(tx));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_channel_write(tx, buf, sizeof(buf), &written, 0));
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx, &std_cfg.slot_cfg));
    TEST_ESP_OK(i2s_del_channel(tx));
    tx = NULL;
    chan_cfg.tx_destination = I2S_DESTINATION_DMA;

    // BT destination should be accepted by auto allocation and bypass DMA-only APIs on RX.
    chan_cfg.rx_destination = I2S_DESTINATION_BT;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx, &std_cfg));
    // DMA event callbacks rely on the DMA data path and are not available on the Bluetooth path.
    i2s_event_callbacks_t rx_dma_cbs = { .on_recv = i2s_rx_on_recv_callback };
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_channel_register_event_callback(rx, &rx_dma_cbs, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_channel_clear_data(rx));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_channel_read(rx, buf, sizeof(buf), &read_bytes, 0));
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(rx, &std_cfg.slot_cfg));
    TEST_ESP_OK(i2s_del_channel(rx));
    rx = NULL;
    chan_cfg.rx_destination = I2S_DESTINATION_DMA;
#else
    // BT destination should be rejected on chips without hardware support.
    chan_cfg.tx_destination = I2S_DESTINATION_BT;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_new_channel(&chan_cfg, &tx, NULL));
    chan_cfg.tx_destination = I2S_DESTINATION_DMA;

    chan_cfg.rx_destination = I2S_DESTINATION_BT;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, i2s_new_channel(&chan_cfg, NULL, &rx));
    chan_cfg.rx_destination = I2S_DESTINATION_DMA;
#endif
}

static void i2s_channel_clear_data_test(bool dma_buffer_in_psram)
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx_handle = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 128;
    chan_cfg.auto_clear_before_cb = false;
    chan_cfg.auto_clear_after_cb = false;
    chan_cfg.dma_buffer_in_psram = dma_buffer_in_psram;

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    std_cfg.gpio_cfg.din = std_cfg.gpio_cfg.dout;  // GPIO loopback

    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));

    i2s_chan_info_t tx_info = {};
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &tx_info));
    size_t total_size = tx_info.total_dma_buf_size;
    TEST_ASSERT_GREATER_THAN(0, total_size);

    uint8_t *tx_buf = calloc(1, total_size);
    uint8_t *rx_buf = calloc(1, total_size);
    TEST_ASSERT_NOT_NULL(tx_buf);
    TEST_ASSERT_NOT_NULL(rx_buf);

    /* Fill all DMA buffers with pattern A, clear, then preload only half with pattern B:
     * verifies queue/pointer reset (preload succeeds), new data (0xA5), and zeroed remainder (0x00, no 0x5A). */
    size_t loaded = 0;
    memset(tx_buf, 0x5A, total_size);
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, total_size, &loaded));
    TEST_ASSERT_EQUAL(total_size, loaded);

    TEST_ESP_OK(i2s_channel_clear_data(tx_handle));
    TEST_ESP_OK(i2s_channel_clear_data(rx_handle));

    size_t half_size = total_size / 2;
    memset(tx_buf, 0xA5, half_size);
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, half_size, &loaded));
    TEST_ASSERT_EQUAL(half_size, loaded);

    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    size_t read_bytes = 0;
    TEST_ESP_OK(i2s_channel_read(rx_handle, rx_buf, total_size, &read_bytes, 1000));
    TEST_ASSERT_EQUAL(total_size, read_bytes);

    bool found_pattern_b = false;
    bool found_zero = false;
    for (size_t i = 0; i < total_size; i++) {
        TEST_ASSERT_NOT_EQUAL_UINT8(0x5A, rx_buf[i]);
        if (rx_buf[i] == 0xA5) {
            found_pattern_b = true;
        } else if (rx_buf[i] == 0x00) {
            found_zero = true;
        }
    }
    TEST_ASSERT_TRUE(found_pattern_b);
    TEST_ASSERT_TRUE(found_zero);

    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));
    free(tx_buf);
    free(rx_buf);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}

TEST_CASE("I2S_channel_clear_data_test", "[i2s]")
{
    i2s_channel_clear_data_test(false);

#if SOC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM
    i2s_channel_clear_data_test(true);
#endif
}

TEST_CASE("I2S_reconfig_slot_reset_dma_state_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx_handle = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 128;

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    std_cfg.gpio_cfg.din = std_cfg.gpio_cfg.dout;  // GPIO loopback

    TEST_ESP_OK(i2s_channel_init_std_mode(tx_handle, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_handle, &std_cfg));

    i2s_chan_info_t tx_info = {};
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &tx_info));
    size_t stereo_total_size = tx_info.total_dma_buf_size;
    size_t stereo_buf_size = stereo_total_size / chan_cfg.dma_desc_num;
    TEST_ASSERT_GREATER_THAN(0, stereo_buf_size);

    uint8_t *tx_buf = calloc(1, stereo_total_size);
    uint8_t *rx_buf = calloc(1, stereo_total_size);
    TEST_ASSERT_NOT_NULL(tx_buf);
    TEST_ASSERT_NOT_NULL(rx_buf);

    /* Case 1: Preload past the first DMA buffer so curr_ptr != NULL and rw_pos > new mono buf_size,
     * then shrink DMA buffers via STEREO -> MONO slot reconfig. Reconfig must reset curr_ptr/rw_pos/msg_queue
     * so subsequent preload and enable/write operate on the newly allocated buffers. */
    size_t loaded = 0;
    size_t partial_preload = stereo_buf_size + (stereo_buf_size * 3) / 4;
    memset(tx_buf, 0x5A, partial_preload);
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, partial_preload, &loaded));
    TEST_ASSERT_EQUAL(partial_preload, loaded);

    i2s_std_slot_config_t mono_slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_MONO);
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx_handle, &mono_slot_cfg));
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(rx_handle, &mono_slot_cfg));

    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &tx_info));
    size_t mono_total_size = tx_info.total_dma_buf_size;
    TEST_ASSERT_LESS_THAN(stereo_total_size, mono_total_size);

    memset(tx_buf, 0xA5, mono_total_size);
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, mono_total_size, &loaded));
    TEST_ASSERT_EQUAL(mono_total_size, loaded);

    TEST_ESP_OK(i2s_channel_enable(rx_handle));
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    size_t read_bytes = 0;
    TEST_ESP_OK(i2s_channel_read(rx_handle, rx_buf, mono_total_size, &read_bytes, 1000));
    TEST_ASSERT_EQUAL(mono_total_size, read_bytes);

    bool found_pattern = false;
    for (size_t i = 0; i < mono_total_size; i++) {
        TEST_ASSERT_NOT_EQUAL_UINT8(0x5A, rx_buf[i]);
        if (rx_buf[i] == 0xA5) {
            found_pattern = true;
        }
    }
    TEST_ASSERT_TRUE(found_pattern);

    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_channel_disable(rx_handle));

    /* Case 2: Reconfiguring slot without changing DMA buffer size also resets preload state. */
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, mono_total_size, &loaded));
    TEST_ASSERT_EQUAL(mono_total_size, loaded);
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, mono_total_size, &loaded));
    TEST_ASSERT_EQUAL(0, loaded);

    mono_slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;
    TEST_ESP_OK(i2s_channel_reconfig_std_slot(tx_handle, &mono_slot_cfg));
    TEST_ESP_OK(i2s_channel_preload_data(tx_handle, tx_buf, mono_total_size, &loaded));
    TEST_ASSERT_EQUAL(mono_total_size, loaded);

    free(tx_buf);
    free(rx_buf);
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_handle));
}

#if SOC_I2S_SUPPORTS_RX_RECOMB
#define I2S_RECOMB_SLOT_NUM       8
#define I2S_RECOMB_DESC_NUM       6
#define I2S_RECOMB_FRAME_NUM      32
#define I2S_RECOMB_VERIFY_FRAMES  128
/* Cover the buffers already queued before the reader runs, then the frames under check. */
#define I2S_RECOMB_READ_FRAMES    ((I2S_RECOMB_DESC_NUM + 2) * I2S_RECOMB_FRAME_NUM + I2S_RECOMB_VERIFY_FRAMES)

typedef struct {
    i2s_chan_handle_t rx_handle;
    void *buf;
    size_t len;
    volatile size_t bytes_read;
    volatile esp_err_t ret;
    volatile bool done;
} i2s_recomb_reader_ctx_t;

typedef struct {
    volatile uint32_t cb_count;
    volatile size_t last_size;
    volatile i2s_chan_handle_t last_handle;
} i2s_recomb_cb_ctx_t;

static IRAM_ATTR bool i2s_recomb_on_recv_callback(i2s_chan_handle_t handle, i2s_event_data_t *event, void *user_ctx)
{
    i2s_recomb_cb_ctx_t *ctx = (i2s_recomb_cb_ctx_t *)user_ctx;
    ctx->cb_count++;
    ctx->last_size = event->size;
    ctx->last_handle = handle;
    return false;
}

static void i2s_recomb_reader_task(void *args)
{
    i2s_recomb_reader_ctx_t *ctx = (i2s_recomb_reader_ctx_t *)args;
    size_t bytes_read = 0;
    ctx->ret = i2s_channel_read(ctx->rx_handle, ctx->buf, ctx->len, &bytes_read, 2000);
    ctx->bytes_read = bytes_read;
    if (ctx->ret == ESP_OK && bytes_read != ctx->len) {
        ctx->ret = ESP_ERR_INVALID_SIZE;
    }
    ctx->done = true;
    vTaskDelete(NULL);
}

/* TX writes 0,1,2,... across all 8 slots, so a sample value modulo total_slot is its slot index. */
static bool i2s_recomb_frame_matches(const uint32_t *frame, const int *slots, int slot_num)
{
    uint32_t base = frame[0] - (uint32_t)slots[0];
    if ((base % I2S_RECOMB_SLOT_NUM) != 0) {
        return false;
    }
    for (int i = 0; i < slot_num; i++) {
        if (frame[i] != base + (uint32_t)slots[i]) {
            return false;
        }
    }
    return true;
}

static bool i2s_recomb_frame_continues(const uint32_t *prev, const uint32_t *next, int slot_num)
{
    for (int i = 0; i < slot_num; i++) {
        if (next[i] != prev[i] + I2S_RECOMB_SLOT_NUM) {
            return false;
        }
    }
    return true;
}

static void i2s_recomb_check_stream(const uint32_t *samples, size_t count, const int *slots, int slot_num)
{
    const size_t frame_width = (size_t)slot_num;
    size_t synced_at = count;
    for (size_t i = 0; i + frame_width * 2 <= count; i++) {
        if (!i2s_recomb_frame_matches(&samples[i], slots, slot_num)) {
            continue;
        }
        if (!i2s_recomb_frame_continues(&samples[i], &samples[i + frame_width], slot_num)) {
            continue;
        }
        synced_at = i;
        break;
    }
    TEST_ASSERT_LESS_THAN_MESSAGE(count, synced_at, "failed to find recomb sync frame");

    size_t verified = 0;
    for (size_t i = synced_at; verified < I2S_RECOMB_VERIFY_FRAMES; i += frame_width, verified++) {
        TEST_ASSERT_TRUE_MESSAGE(i + frame_width <= count, "not enough recomb samples after sync");
        TEST_ASSERT_TRUE_MESSAGE(i2s_recomb_frame_matches(&samples[i], slots, slot_num),
                                 "recomb sample is not in the expected slot");
        if (verified > 0) {
            TEST_ASSERT_TRUE_MESSAGE(i2s_recomb_frame_continues(&samples[i - frame_width], &samples[i], slot_num),
                                     "recomb frame sequence broke");
        }
    }
}

static void i2s_recomb_wait_reader(i2s_recomb_reader_ctx_t *ctx)
{
    while (!ctx->done) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    vTaskDelay(1);
    TEST_ESP_OK(ctx->ret);
    TEST_ASSERT_EQUAL_UINT32(ctx->len, ctx->bytes_read);
}

static uint32_t *i2s_recomb_alloc_tx_pattern(size_t *out_bytes)
{
    const size_t total_samples = I2S_RECOMB_READ_FRAMES * I2S_RECOMB_SLOT_NUM;
    const size_t send_bytes = total_samples * sizeof(uint32_t);
    uint32_t *send_buf = calloc(1, send_bytes);
    TEST_ASSERT_NOT_NULL(send_buf);
    for (uint32_t i = 0; i < total_samples; i++) {
        send_buf[i] = i;
    }
    *out_bytes = send_bytes;
    return send_buf;
}

static void i2s_recomb_run_loopback_streams(i2s_chan_handle_t tx_handle, i2s_recomb_reader_ctx_t *readers, size_t reader_num)
{
    size_t send_bytes = 0;
    uint32_t *send_buf = i2s_recomb_alloc_tx_pattern(&send_bytes);
    SemaphoreHandle_t writer_start_sem = xSemaphoreCreateBinary();
    SemaphoreHandle_t writer_done_sem = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(writer_start_sem);
    TEST_ASSERT_NOT_NULL(writer_done_sem);
    i2s_tdm_integrity_writer_ctx_t writer_ctx = {
        .tx_handle = tx_handle,
        .buf = (const uint8_t *)send_buf,
        .len = send_bytes,
        .start_sem = writer_start_sem,
        .done_sem = writer_done_sem,
        .ret = ESP_FAIL,
    };
    TaskHandle_t writer_handle = NULL;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(i2s_tdm_integrity_writer_task, "i2s_recomb_wr", 4096,
                                                      &writer_ctx, 5, &writer_handle, xPortGetCoreID()));
    for (size_t i = 0; i < reader_num; i++) {
        readers[i].ret = ESP_FAIL;
        readers[i].done = false;
        TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(i2s_recomb_reader_task, "i2s_recomb_rd", 4096, &readers[i], 5, NULL));
    }
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreGive(writer_start_sem));
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(writer_done_sem, pdMS_TO_TICKS(I2S_TDM_INTEGRITY_TIMEOUT_MS + 1000)));
    unity_utils_task_delete(writer_handle);
    vSemaphoreDelete(writer_start_sem);
    vSemaphoreDelete(writer_done_sem);
    TEST_ESP_OK(writer_ctx.ret);
    for (size_t i = 0; i < reader_num; i++) {
        i2s_recomb_wait_reader(&readers[i]);
    }
    free(send_buf);
}

static void i2s_recomb_init_loopback_tdm(i2s_chan_handle_t *tx_handle, i2s_chan_handle_t *rx_handle, uint32_t rx_slot_mask)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = I2S_RECOMB_DESC_NUM;
    chan_cfg.dma_frame_num = I2S_RECOMB_FRAME_NUM;

    i2s_tdm_config_t tx_cfg = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO, 0xFF),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
    i2s_tdm_config_t rx_cfg = tx_cfg;
    rx_cfg.slot_cfg.slot_mask = rx_slot_mask;

    tx_cfg.slot_cfg.total_slot = I2S_RECOMB_SLOT_NUM;
    rx_cfg.slot_cfg.total_slot = I2S_RECOMB_SLOT_NUM;
    tx_cfg.gpio_cfg.din = tx_cfg.gpio_cfg.dout;
    rx_cfg.gpio_cfg.din = rx_cfg.gpio_cfg.dout;
    /* Full-duplex RX is forced to slave; 8x32-bit TDM requires mclk_multiple >= 1024 to satisfy mclk/bclk >= 4. */
    tx_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_1024;
    rx_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_1024;
#if CONFIG_IDF_TARGET_ESP32S31
    tx_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
    rx_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
#endif

    TEST_ESP_OK(i2s_new_channel(&chan_cfg, tx_handle, rx_handle));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(*tx_handle, &tx_cfg));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(*rx_handle, &rx_cfg));
}

TEST_CASE("I2S_tdm_rx_recomb_loopback_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx_slot71 = NULL;
    i2s_chan_handle_t rx_slot5 = NULL;
    i2s_chan_handle_t rx_slot1 = NULL;
    i2s_recomb_init_loopback_tdm(&tx_handle, &rx_slot71, 0xAA);

    const uint8_t order_slot71[] = {7, 1};
    const uint8_t order_slot5[] = {5};
    const uint8_t order_slot1[] = {1};
    const i2s_tdm_slot_order_config_t cfg_slot71 = { .slot_order = order_slot71, .slot_num = sizeof(order_slot71) };
    const i2s_tdm_slot_order_config_t cfg_slot5 = { .slot_order = order_slot5, .slot_num = sizeof(order_slot5) };
    const i2s_tdm_slot_order_config_t cfg_slot1 = { .slot_order = order_slot1, .slot_num = sizeof(order_slot1) };
    const int slot71_slots[] = {7, 1};
    const int slot5_slots[] = {5};
    const int slot1_slots[] = {1};

    /* Lazy activation on first reconfig_tdm_slot_order, followed by forks and independent order configs. */
    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx_slot71, &cfg_slot71));
    TEST_ESP_OK(i2s_channel_fork(rx_slot71, &rx_slot5));
    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx_slot5, &cfg_slot5));
    TEST_ESP_OK(i2s_channel_fork(rx_slot71, &rx_slot1));
    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx_slot1, &cfg_slot1));

    const size_t slot71_bytes = I2S_RECOMB_READ_FRAMES * 2 * sizeof(uint32_t);
    const size_t single_bytes = I2S_RECOMB_READ_FRAMES * sizeof(uint32_t);
    uint32_t *slot71_buf = calloc(1, slot71_bytes);
    uint32_t *slot5_buf = calloc(1, single_bytes);
    uint32_t *slot1_buf = calloc(1, single_bytes);
    TEST_ASSERT_NOT_NULL(slot71_buf);
    TEST_ASSERT_NOT_NULL(slot5_buf);
    TEST_ASSERT_NOT_NULL(slot1_buf);

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_slot71));

    i2s_recomb_reader_ctx_t readers[] = {
        { .rx_handle = rx_slot71, .buf = slot71_buf, .len = slot71_bytes },
        { .rx_handle = rx_slot5,  .buf = slot5_buf,  .len = single_bytes },
        { .rx_handle = rx_slot1,  .buf = slot1_buf,  .len = single_bytes },
    };
    i2s_recomb_run_loopback_streams(tx_handle, readers, sizeof(readers) / sizeof(readers[0]));

    TEST_ESP_OK(i2s_channel_disable(rx_slot71));
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx_slot5));
    TEST_ESP_OK(i2s_del_channel(rx_slot1));
    TEST_ESP_OK(i2s_del_channel(rx_slot71));
    TEST_ESP_OK(i2s_del_channel(tx_handle));

    i2s_recomb_check_stream(slot71_buf, slot71_bytes / sizeof(uint32_t), slot71_slots, 2);
    i2s_recomb_check_stream(slot5_buf, single_bytes / sizeof(uint32_t), slot5_slots, 1);
    i2s_recomb_check_stream(slot1_buf, single_bytes / sizeof(uint32_t), slot1_slots, 1);

    free(slot71_buf);
    free(slot5_buf);
    free(slot1_buf);
}

TEST_CASE("I2S_tdm_rx_recomb_lifecycle_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx0 = NULL;
    i2s_chan_handle_t rx1 = NULL;
    i2s_chan_handle_t rx2 = NULL;
    i2s_recomb_init_loopback_tdm(&tx_handle, &rx0, 0xAA);

    const uint8_t order_53[] = {5, 3};
    const i2s_tdm_slot_order_config_t cfg_53 = { .slot_order = order_53, .slot_num = sizeof(order_53) };
    const int slots_53[] = {5, 3};

    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx0, &cfg_53));
    TEST_ESP_OK(i2s_channel_fork(rx0, &rx1));
    TEST_ESP_OK(i2s_channel_fork(rx0, &rx2));

    i2s_chan_info_t info = {};
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &info));
    TEST_ASSERT_EQUAL_PTR(rx0, info.pair_chan);
    TEST_ESP_OK(i2s_channel_get_info(rx1, &info));
    TEST_ASSERT_EQUAL_PTR(tx_handle, info.pair_chan);

    /* Group-level operations must be rejected on forked handles. */
    i2s_chan_handle_t dummy_fork = NULL;
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_fork(rx1, &dummy_fork));
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_enable(rx2));
    TEST_ESP_OK(i2s_channel_enable(rx0));
    TEST_ESP_OK(i2s_channel_get_info(rx1, &info));
    TEST_ASSERT_TRUE(info.is_enabled);
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_disable(rx1));
    TEST_ESP_OK(i2s_channel_disable(rx0));
    TEST_ESP_OK(i2s_channel_get_info(rx1, &info));
    TEST_ASSERT_FALSE(info.is_enabled);

    /* Original handle cannot be deleted while forked handles still exist. */
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_del_channel(rx0));

    /* Deleting a forked handle keeps the original and remaining forked handles operational. */
    TEST_ESP_OK(i2s_del_channel(rx1));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2s_channel_get_info(rx1, &info));
    TEST_ESP_OK(i2s_channel_get_info(tx_handle, &info));
    TEST_ASSERT_EQUAL_PTR(rx0, info.pair_chan);

    const size_t read_bytes = I2S_RECOMB_READ_FRAMES * 2 * sizeof(uint32_t);
    uint32_t *rx0_buf = calloc(1, read_bytes);
    uint32_t *rx2_buf = calloc(1, read_bytes);
    TEST_ASSERT_NOT_NULL(rx0_buf);
    TEST_ASSERT_NOT_NULL(rx2_buf);

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx0));

    i2s_recomb_reader_ctx_t readers[] = {
        { .rx_handle = rx0, .buf = rx0_buf, .len = read_bytes },
        { .rx_handle = rx2, .buf = rx2_buf, .len = read_bytes },
    };
    i2s_recomb_run_loopback_streams(tx_handle, readers, sizeof(readers) / sizeof(readers[0]));

    TEST_ESP_OK(i2s_channel_disable(rx0));
    TEST_ESP_OK(i2s_channel_disable(tx_handle));

    /* Delete remaining forked handle first, then delete the original handle to release I2S0 RX. */
    TEST_ESP_OK(i2s_del_channel(rx2));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2s_channel_get_info(rx2, &info));
    TEST_ESP_OK(i2s_del_channel(rx0));
    TEST_ESP_ERR(ESP_ERR_NOT_FOUND, i2s_channel_get_info(rx0, &info));
    TEST_ESP_OK(i2s_del_channel(tx_handle));

    i2s_recomb_check_stream(rx0_buf, read_bytes / sizeof(uint32_t), slots_53, 2);
    i2s_recomb_check_stream(rx2_buf, read_bytes / sizeof(uint32_t), slots_53, 2);

    /* Verify port I2S0 can be freshly reallocated after deleting all endpoints. */
    i2s_chan_handle_t rx_new = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_new));
    TEST_ESP_OK(i2s_del_channel(rx_new));

    free(rx0_buf);
    free(rx2_buf);
}

TEST_CASE("I2S_tdm_rx_recomb_per_endpoint_ops_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx_2slot = NULL;
    i2s_chan_handle_t rx_1slot = NULL;
    i2s_chan_handle_t rx_no_cb = NULL;
    i2s_recomb_init_loopback_tdm(&tx_handle, &rx_2slot, 0xAA);

    const uint8_t order_2slot[] = {7, 3};
    const uint8_t order_1slot[] = {1};
    const i2s_tdm_slot_order_config_t cfg_2slot = { .slot_order = order_2slot, .slot_num = sizeof(order_2slot) };
    const i2s_tdm_slot_order_config_t cfg_1slot = { .slot_order = order_1slot, .slot_num = sizeof(order_1slot) };

    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx_2slot, &cfg_2slot));

    i2s_recomb_cb_ctx_t *cb_2slot = heap_caps_calloc(1, sizeof(*cb_2slot), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    i2s_recomb_cb_ctx_t *cb_1slot = heap_caps_calloc(1, sizeof(*cb_1slot), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(cb_2slot);
    TEST_ASSERT_NOT_NULL(cb_1slot);

    /* Register callback on source before fork to verify fork does not inherit callbacks. */
    i2s_event_callbacks_t cbs = { .on_recv = i2s_recomb_on_recv_callback };
    TEST_ESP_OK(i2s_channel_register_event_callback(rx_2slot, &cbs, cb_2slot));
    TEST_ESP_OK(i2s_channel_fork(rx_2slot, &rx_no_cb));
    TEST_ESP_OK(i2s_channel_fork(rx_2slot, &rx_1slot));
    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx_1slot, &cfg_1slot));
    TEST_ESP_OK(i2s_channel_register_event_callback(rx_1slot, &cbs, cb_1slot));

    /* Check total_dma_buf_size is proportional to slot count (same effective_frame_num). */
    i2s_chan_info_t info_2slot = {};
    i2s_chan_info_t info_1slot = {};
    TEST_ESP_OK(i2s_channel_get_info(rx_2slot, &info_2slot));
    TEST_ESP_OK(i2s_channel_get_info(rx_1slot, &info_1slot));
    TEST_ASSERT_EQUAL_UINT32(info_1slot.total_dma_buf_size * 2, info_2slot.total_dma_buf_size);

    /* Clear single endpoint in READY state. */
    TEST_ESP_OK(i2s_channel_clear_data(rx_1slot));

    size_t send_bytes = 0;
    uint32_t *send_buf = i2s_recomb_alloc_tx_pattern(&send_bytes);

    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx_2slot));

    size_t written = 0;
    TEST_ESP_OK(i2s_channel_write(tx_handle, send_buf, send_bytes, &written, 2000));
    TEST_ASSERT_EQUAL(send_bytes, written);

    /* Drain rx_1slot only while leaving rx_2slot queued, then compare per-endpoint water_mark. */
    uint8_t drain_buf[256];
    size_t drained = 0;
    TEST_ESP_OK(i2s_channel_read(rx_1slot, drain_buf, sizeof(drain_buf), &drained, 1000));

    i2s_tuning_info_t tune_2slot = {};
    i2s_tuning_info_t tune_1slot = {};
    TEST_ESP_OK(i2s_channel_tune_rate(rx_2slot, NULL, &tune_2slot));
    TEST_ESP_OK(i2s_channel_tune_rate(rx_1slot, NULL, &tune_1slot));
    TEST_ASSERT_GREATER_THAN_UINT32(0, tune_2slot.water_mark);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(100, tune_2slot.water_mark);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(100, tune_1slot.water_mark);

    TEST_ESP_OK(i2s_channel_disable(rx_2slot));
    TEST_ESP_OK(i2s_channel_disable(tx_handle));

    /* Callback count matches across endpoints (same effective_frame_num), bytes proportional to slots,
     * and rx_no_cb did not trigger cb_2slot (cb_2slot.last_handle == rx_2slot). */
    TEST_ASSERT_GREATER_THAN_UINT32(2, cb_2slot->cb_count);
    TEST_ASSERT_GREATER_THAN_UINT32(2, cb_1slot->cb_count);
    TEST_ASSERT_UINT32_WITHIN(1, cb_2slot->cb_count, cb_1slot->cb_count);
    TEST_ASSERT_EQUAL_UINT32(cb_1slot->last_size * 2, cb_2slot->last_size);
    TEST_ASSERT_EQUAL_PTR(rx_2slot, cb_2slot->last_handle);
    TEST_ASSERT_EQUAL_PTR(rx_1slot, cb_1slot->last_handle);

    TEST_ESP_OK(i2s_del_channel(rx_no_cb));
    TEST_ESP_OK(i2s_del_channel(rx_1slot));
    TEST_ESP_OK(i2s_del_channel(rx_2slot));
    TEST_ESP_OK(i2s_del_channel(tx_handle));
    free(send_buf);
    free(cb_2slot);
    free(cb_1slot);
}

TEST_CASE("I2S_tdm_rx_recomb_slot_mask_reconfig_test", "[i2s]")
{
    i2s_chan_handle_t tx_handle = NULL;
    i2s_chan_handle_t rx0 = NULL;
    i2s_chan_handle_t rx1 = NULL;
    i2s_chan_handle_t rx2 = NULL;
    i2s_recomb_init_loopback_tdm(&tx_handle, &rx0, 0xAA);

    const uint8_t order_init[] = {7, 1};
    const i2s_tdm_slot_order_config_t cfg_init = { .slot_order = order_init, .slot_num = sizeof(order_init) };
    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx0, &cfg_init));
    TEST_ESP_OK(i2s_channel_fork(rx0, &rx1));
    TEST_ESP_OK(i2s_channel_fork(rx0, &rx2));

    /* Reconfigure TDM slot_mask (0xAA -> 0x55: slots 0, 2, 4, 6); all orders become invalid. */
    i2s_tdm_slot_config_t new_slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO, 0x55);
    new_slot_cfg.total_slot = I2S_RECOMB_SLOT_NUM;
    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot(rx0, &new_slot_cfg));

    i2s_chan_handle_t dummy_fork = NULL;
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_channel_enable(rx0));
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_channel_fork(rx0, &dummy_fork));

    /* Delete one invalidated endpoint and reconfigure remaining endpoints one by one. */
    TEST_ESP_OK(i2s_del_channel(rx2));
    const uint8_t order_62[] = {6, 2};
    const uint8_t order_4[] = {4};
    const i2s_tdm_slot_order_config_t cfg_62 = { .slot_order = order_62, .slot_num = sizeof(order_62) };
    const i2s_tdm_slot_order_config_t cfg_4 = { .slot_order = order_4, .slot_num = sizeof(order_4) };

    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx0, &cfg_62));
    /* rx1 is still invalid -> enable and fork must still fail. */
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_channel_enable(rx0));
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_channel_fork(rx0, &dummy_fork));

    TEST_ESP_OK(i2s_channel_reconfig_tdm_slot_order(rx1, &cfg_4));
    /* All remaining endpoints valid -> enable succeeds. */
    TEST_ESP_OK(i2s_channel_enable(tx_handle));
    TEST_ESP_OK(i2s_channel_enable(rx0));

    const size_t rx0_bytes = I2S_RECOMB_READ_FRAMES * 2 * sizeof(uint32_t);
    const size_t rx1_bytes = I2S_RECOMB_READ_FRAMES * sizeof(uint32_t);
    uint32_t *rx0_buf = calloc(1, rx0_bytes);
    uint32_t *rx1_buf = calloc(1, rx1_bytes);
    TEST_ASSERT_NOT_NULL(rx0_buf);
    TEST_ASSERT_NOT_NULL(rx1_buf);

    i2s_recomb_reader_ctx_t readers[] = {
        { .rx_handle = rx0, .buf = rx0_buf, .len = rx0_bytes },
        { .rx_handle = rx1, .buf = rx1_buf, .len = rx1_bytes },
    };
    i2s_recomb_run_loopback_streams(tx_handle, readers, sizeof(readers) / sizeof(readers[0]));

    TEST_ESP_OK(i2s_channel_disable(rx0));
    TEST_ESP_OK(i2s_channel_disable(tx_handle));
    TEST_ESP_OK(i2s_del_channel(rx1));
    TEST_ESP_OK(i2s_del_channel(rx0));
    TEST_ESP_OK(i2s_del_channel(tx_handle));

    const int slots_62[] = {6, 2};
    const int slots_4[] = {4};
    i2s_recomb_check_stream(rx0_buf, rx0_bytes / sizeof(uint32_t), slots_62, 2);
    i2s_recomb_check_stream(rx1_buf, rx1_bytes / sizeof(uint32_t), slots_4, 1);

    free(rx0_buf);
    free(rx1_buf);
}

TEST_CASE("I2S_tdm_rx_recomb_negative_and_boundary_test", "[i2s]")
{
    /* 1. Unsupported channel configurations: mono, >4 active slots, non-I2S0, non-DMA path. */
    i2s_chan_handle_t rx_bad = NULL;
    i2s_chan_handle_t fork_bad = NULL;
    const uint8_t valid_one[] = {0};
    const i2s_tdm_slot_order_config_t cfg_one = { .slot_order = valid_one, .slot_num = 1 };

    /* Mono slot mode */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO, 0x03),
        .gpio_cfg = I2S_TEST_MASTER_DEFAULT_PIN,
    };
#if CONFIG_IDF_TARGET_ESP32S31
    tdm_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
#endif
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_bad));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(rx_bad, &tdm_cfg));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_fork(rx_bad, &fork_bad));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_reconfig_tdm_slot_order(rx_bad, &cfg_one));
    TEST_ESP_OK(i2s_del_channel(rx_bad));

    /* More than SOC_I2S_RX_RECOMB_SLOTS_PER_CHAN active slots (5 slots: 0x1F) */
    tdm_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    tdm_cfg.slot_cfg.slot_mask = 0x1F;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_bad));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(rx_bad, &tdm_cfg));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_fork(rx_bad, &fork_bad));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_reconfig_tdm_slot_order(rx_bad, &cfg_one));
    TEST_ESP_OK(i2s_del_channel(rx_bad));

    /* Non-I2S0 port (I2S1) */
#if I2S_LL_GET(INST_NUM) > 1
    chan_cfg.id = I2S_NUM_1;
    tdm_cfg.slot_cfg.slot_mask = 0x0F;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_bad));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(rx_bad, &tdm_cfg));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_fork(rx_bad, &fork_bad));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_reconfig_tdm_slot_order(rx_bad, &cfg_one));
    TEST_ESP_OK(i2s_del_channel(rx_bad));
    chan_cfg.id = I2S_NUM_0;
#endif

    /* Non-DMA path (BT destination) */
#if SOC_I2S_SUPPORTS_BT_DEST
    chan_cfg.rx_destination = I2S_DESTINATION_BT;
    tdm_cfg.slot_cfg.slot_mask = 0x0F;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx_bad));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(rx_bad, &tdm_cfg));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_fork(rx_bad, &fork_bad));
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_reconfig_tdm_slot_order(rx_bad, &cfg_one));
    TEST_ESP_OK(i2s_del_channel(rx_bad));
    chan_cfg.rx_destination = I2S_DESTINATION_DMA;
#endif

    /* 2. Boundary checks on valid I2S0 TDM RX channel (4 endpoints max, invalid orders, RUNNING state, rollback). */
    i2s_chan_handle_t rx[SOC_I2S_RX_RECOMB_CHANNEL_NUM] = { NULL };
    tdm_cfg.slot_cfg.slot_mask = 0xAA;
    tdm_cfg.slot_cfg.total_slot = I2S_RECOMB_SLOT_NUM;
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, NULL, &rx[0]));
    TEST_ESP_OK(i2s_channel_init_tdm_mode(rx[0], &tdm_cfg));

    /* Invalid slot_order configurations must fail with ESP_ERR_INVALID_ARG and leave channel intact. */
    const uint8_t order_outside[] = {0, 1};
    const uint8_t order_dup[] = {3, 3};
    const uint8_t order_too_many[] = {1, 3, 5, 7, 1};
    const i2s_tdm_slot_order_config_t cfg_null_arr = { .slot_order = NULL, .slot_num = 1 };
    const i2s_tdm_slot_order_config_t cfg_zero = { .slot_order = order_outside, .slot_num = 0 };
    const i2s_tdm_slot_order_config_t cfg_oob = { .slot_order = order_too_many, .slot_num = 5 };
    const i2s_tdm_slot_order_config_t cfg_outside = { .slot_order = order_outside, .slot_num = 2 };
    const i2s_tdm_slot_order_config_t cfg_dup = { .slot_order = order_dup, .slot_num = 2 };

    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_reconfig_tdm_slot_order(rx[0], &cfg_null_arr));
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_reconfig_tdm_slot_order(rx[0], &cfg_zero));
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_reconfig_tdm_slot_order(rx[0], &cfg_oob));
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_reconfig_tdm_slot_order(rx[0], &cfg_outside));
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_reconfig_tdm_slot_order(rx[0], &cfg_dup));

    /* Fork up to SOC_I2S_RX_RECOMB_CHANNEL_NUM (4), then 5th must return ESP_ERR_INVALID_STATE. */
    for (int i = 1; i < SOC_I2S_RX_RECOMB_CHANNEL_NUM; i++) {
        TEST_ESP_OK(i2s_channel_fork(rx[0], &rx[i]));
    }
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_channel_fork(rx[0], &fork_bad));

    /* Failed reconfig_tdm_slot (mono / >4 slots) must not corrupt existing valid configuration. */
    i2s_tdm_slot_config_t bad_mono = tdm_cfg.slot_cfg;
    bad_mono.slot_mode = I2S_SLOT_MODE_MONO;
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_reconfig_tdm_slot(rx[0], &bad_mono));

    i2s_tdm_slot_config_t bad_5slot = tdm_cfg.slot_cfg;
    bad_5slot.slot_mask = 0x1F;
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, i2s_channel_reconfig_tdm_slot(rx[0], &bad_5slot));

    /* Failed reconfig_tdm_slot_order must not corrupt existing valid configuration. */
    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, i2s_channel_reconfig_tdm_slot_order(rx[1], &cfg_dup));

    /* RUNNING state rejects fork, order reconfig, and delete. */
    const uint8_t order_ok[] = {7, 5};
    const i2s_tdm_slot_order_config_t cfg_ok = { .slot_order = order_ok, .slot_num = 2 };
    TEST_ESP_OK(i2s_channel_enable(rx[0]));
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_channel_fork(rx[0], &fork_bad));
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_channel_reconfig_tdm_slot_order(rx[1], &cfg_ok));
    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, i2s_del_channel(rx[2]));
    TEST_ESP_OK(i2s_channel_disable(rx[0]));

    for (int i = SOC_I2S_RX_RECOMB_CHANNEL_NUM - 1; i >= 0; i--) {
        TEST_ESP_OK(i2s_del_channel(rx[i]));
    }
}
#endif // SOC_I2S_SUPPORTS_RX_RECOMB
