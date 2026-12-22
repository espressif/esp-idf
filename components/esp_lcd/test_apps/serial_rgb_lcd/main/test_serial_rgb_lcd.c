/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_io_additions.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_st77903_rgb.h"
#include "test_serial_rgb_board.h"

static void test_serial_rgb_close(esp_lcd_panel_io_handle_t io_handle, esp_lcd_panel_handle_t panel_handle)
{
    if (panel_handle) {
        TEST_ESP_OK(esp_lcd_panel_del(panel_handle));
    }
    gpio_set_level(TEST_LCD_ST77903_BL_GPIO, !TEST_LCD_ST77903_BL_ON_LEVEL);
    if (io_handle) {
        TEST_ESP_OK(esp_lcd_panel_io_del(io_handle));
    }
    // The 3-wire SPI driver keeps CS configured after deletion.
    gpio_reset_pin(TEST_LCD_ST77903_SPI_CS_GPIO);
    gpio_reset_pin(TEST_LCD_ST77903_BL_GPIO);
}

// The ST77903 command bus is 3-wire SPI, and the panel driver sends the vendor initialization through it.
static void test_serial_rgb_open_with_bounce_size(esp_lcd_panel_io_handle_t *ret_io, esp_lcd_panel_handle_t *ret_panel, size_t bounce_size_px)
{
    gpio_config_t bl_conf = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << TEST_LCD_ST77903_BL_GPIO,
    };
    TEST_ESP_OK(gpio_config(&bl_conf));
    gpio_set_level(TEST_LCD_ST77903_BL_GPIO, !TEST_LCD_ST77903_BL_ON_LEVEL);

    spi_line_config_t line_config = {
        .cs_io_type = IO_TYPE_GPIO,
        .cs_gpio_num = TEST_LCD_ST77903_SPI_CS_GPIO,
        .scl_io_type = IO_TYPE_GPIO,
        .scl_gpio_num = TEST_LCD_ST77903_SPI_SCK_GPIO,
        .sda_io_type = IO_TYPE_GPIO,
        .sda_gpio_num = TEST_LCD_ST77903_SPI_SDO_GPIO,
        .io_expander = NULL,
    };
    esp_lcd_panel_io_3wire_spi_config_t io_config = ST77903_RGB_PANEL_IO_3WIRE_SPI_CONFIG(line_config, 0);
    TEST_ESP_OK(esp_lcd_new_panel_io_3wire_spi(&io_config, ret_io));

    esp_lcd_rgb_panel_config_t rgb_config = {
        .bus_width = 8,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .dma_burst_size = 64,
        .bounce_buffer_size_px = bounce_size_px,
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .disp_gpio_num = -1,
        .pclk_gpio_num = TEST_LCD_ST77903_PCLK_GPIO,
        .vsync_gpio_num = TEST_LCD_ST77903_VSYNC_GPIO,
        .hsync_gpio_num = TEST_LCD_ST77903_HSYNC_GPIO,
        .de_gpio_num = TEST_LCD_ST77903_DE_GPIO,
        .data_gpio_nums = {
            TEST_LCD_ST77903_DATA0_GPIO,
            TEST_LCD_ST77903_DATA1_GPIO,
            TEST_LCD_ST77903_DATA2_GPIO,
            TEST_LCD_ST77903_DATA3_GPIO,
            TEST_LCD_ST77903_DATA4_GPIO,
            TEST_LCD_ST77903_DATA5_GPIO,
            TEST_LCD_ST77903_DATA6_GPIO,
            TEST_LCD_ST77903_DATA7_GPIO,
        },
        .timings = ST77903_RGB_320_480_PANEL_48HZ_RGB_TIMING(),
        .flags.fb_in_psram = 1,
    };
    st77903_vendor_config_t vendor_config = {
        .rgb_config = &rgb_config,
        .flags.mirror_by_cmd = 1,
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = TEST_LCD_ST77903_RST_GPIO,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 24,
        .vendor_config = &vendor_config,
    };
    TEST_ESP_OK(esp_lcd_new_panel_st77903_rgb(*ret_io, &panel_config, ret_panel));
    // Horizontal mirror matches the example and is stored before the vendor initialization is sent.
    TEST_ESP_OK(esp_lcd_panel_mirror(*ret_panel, true, false));
    TEST_ESP_OK(esp_lcd_panel_reset(*ret_panel));
    TEST_ESP_OK(esp_lcd_panel_init(*ret_panel));
    TEST_ESP_OK(esp_lcd_panel_disp_on_off(*ret_panel, true));
    gpio_set_level(TEST_LCD_ST77903_BL_GPIO, TEST_LCD_ST77903_BL_ON_LEVEL);
}

static void test_serial_rgb_open(esp_lcd_panel_io_handle_t *ret_io, esp_lcd_panel_handle_t *ret_panel)
{
    test_serial_rgb_open_with_bounce_size(ret_io, ret_panel, TEST_SERIAL_RGB_H_RES * 20);
}

static void test_serial_rgb_draw_colors(esp_lcd_panel_handle_t panel_handle)
{
    uint8_t *img = malloc(100 * 100 * 3);
    TEST_ASSERT_NOT_NULL(img);
    printf("flush random color block\r\n");
    for (int i = 0; i < 200; i++) {
        uint8_t red = rand() & 0xFF;
        uint8_t green = rand() & 0xFF;
        uint8_t blue = rand() & 0xFF;
        int x_start = rand() % (TEST_SERIAL_RGB_H_RES - 100);
        int y_start = rand() % (TEST_SERIAL_RGB_V_RES - 100);
        for (int px = 0; px < 100 * 100; px++) {
            img[px * 3 + 0] = blue;
            img[px * 3 + 1] = green;
            img[px * 3 + 2] = red;
        }
        esp_lcd_panel_draw_bitmap(panel_handle, x_start, y_start, x_start + 100, y_start + 100, img);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    free(img);
}

TEST_CASE("serial_rgb_lcd_8bit_rgb888_no_conv", "[lcd]")
{
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_handle_t panel_handle = NULL;
    test_serial_rgb_open(&io_handle, &panel_handle);
    test_serial_rgb_draw_colors(panel_handle);
    test_serial_rgb_close(io_handle, panel_handle);
}

#if CONFIG_IDF_TARGET_ESP32S3
TEST_CASE("serial_rgb_lcd_8bit_rgb888_restart", "[lcd]")
{
    const size_t block_size = 256 * 1024;
    uint8_t *load_buf = heap_caps_malloc(2 * block_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(load_buf);
    memset(load_buf, 0xA5, block_size);

    // Let GDMA read directly from PSRAM so the copies compete with the display for bandwidth.
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_handle_t panel_handle = NULL;
    test_serial_rgb_open_with_bounce_size(&io_handle, &panel_handle, 0);

    const int bar_w = TEST_SERIAL_RGB_H_RES / 4;
    // LCD_COLOR_FMT_RGB888 stores pixels as B, G, R.
    const uint8_t colors[4][3] = {
        {0x00, 0x00, 0xFF},
        {0x00, 0xFF, 0x00},
        {0xFF, 0x00, 0x00},
        {0xFF, 0xFF, 0xFF},
    };
    uint8_t *line = malloc(TEST_SERIAL_RGB_H_RES * 3);
    TEST_ASSERT_NOT_NULL(line);
    for (int x = 0; x < TEST_SERIAL_RGB_H_RES; x++) {
        memcpy(&line[x * 3], colors[x / bar_w], 3);
    }
    for (int y = 0; y < TEST_SERIAL_RGB_V_RES; y++) {
        TEST_ESP_OK(esp_lcd_panel_draw_bitmap(panel_handle, 0, y, TEST_SERIAL_RGB_H_RES, y + 1, line));
    }
    free(line);
    printf("Check the red, green, blue and white bars before restart\r\n");
    vTaskDelay(pdMS_TO_TICKS(1000));

    const unsigned stress_pclk_mhz = 80;
    printf("%u MHz PCLK with continuous PSRAM copies for 1 second\r\n", stress_pclk_mhz);
    TEST_ESP_OK(esp_lcd_rgb_panel_set_pclk(panel_handle, stress_pclk_mhz * 1000000U));
    // Keep the compiler from eliminating repeated copies while GDMA scans the unchanged frame buffer.
    void *(*volatile copy_block)(void *, const void *, size_t) = memcpy;
    unsigned copies = 0;
    const TickType_t start = xTaskGetTickCount();
    do {
        copy_block(load_buf + block_size, load_buf, block_size);
        if (++copies % 8 == 0) {
            vTaskDelay(1);
        }
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(1000));
    free(load_buf);
    printf("PSRAM load stopped after %u copies of 256 KiB\r\n", copies);

    const esp_lcd_rgb_timing_t timing = ST77903_RGB_320_480_PANEL_48HZ_RGB_TIMING();
    printf("Restore PCLK to %u Hz, restart, and check the bars and top-left red pixels for 1 second\r\n", (unsigned)timing.pclk_hz);
    TEST_ESP_OK(esp_lcd_rgb_panel_set_pclk(panel_handle, timing.pclk_hz));
    TEST_ESP_OK(esp_lcd_rgb_panel_restart(panel_handle));
    vTaskDelay(pdMS_TO_TICKS(1000));
    test_serial_rgb_close(io_handle, panel_handle);
}
#endif
