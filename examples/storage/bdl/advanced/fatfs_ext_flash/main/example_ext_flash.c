/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <inttypes.h>
#include <stdbool.h>

#include "driver/spi_common.h"
#include "esp_check.h"
#include "esp_flash.h"
#include "esp_flash_spi_init.h"
#include "esp_log.h"
#include "soc/spi_pins.h"

#include "example_ext_flash.h"

#define EXAMPLE_FLASH_FREQ_MHZ 40

static const char *TAG = "example_ext";

#ifdef CONFIG_IDF_TARGET_ESP32
#define HOST_ID  SPI3_HOST
#define PIN_MOSI SPI3_IOMUX_PIN_NUM_MOSI
#define PIN_MISO SPI3_IOMUX_PIN_NUM_MISO
#define PIN_CLK  SPI3_IOMUX_PIN_NUM_CLK
#define PIN_CS   SPI3_IOMUX_PIN_NUM_CS
#define PIN_WP   SPI3_IOMUX_PIN_NUM_WP
#define PIN_HD   SPI3_IOMUX_PIN_NUM_HD
#else
#define HOST_ID  SPI2_HOST
#define PIN_MOSI SPI2_IOMUX_PIN_NUM_MOSI
#define PIN_MISO SPI2_IOMUX_PIN_NUM_MISO
#define PIN_CLK  SPI2_IOMUX_PIN_NUM_CLK
#define PIN_CS   SPI2_IOMUX_PIN_NUM_CS
#define PIN_WP   SPI2_IOMUX_PIN_NUM_WP
#define PIN_HD   SPI2_IOMUX_PIN_NUM_HD
#endif

static bool s_bus_ready;

esp_err_t example_ext_flash_init(esp_flash_t **out)
{
    const spi_bus_config_t bus_config = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = PIN_MISO,
        .sclk_io_num = PIN_CLK,
        .quadhd_io_num = PIN_HD,
        .quadwp_io_num = PIN_WP,
    };
    const esp_flash_spi_device_config_t device_config = {
        .host_id = HOST_ID,
        .cs_id = 0,
        .cs_io_num = PIN_CS,
        .io_mode = SPI_FLASH_DIO,
        .freq_mhz = EXAMPLE_FLASH_FREQ_MHZ,
    };

    ESP_LOGI(TAG, "Initializing external SPI flash");
    ESP_LOGI(TAG, "MOSI: %2d   MISO: %2d   SCLK: %2d   CS: %2d",
             bus_config.mosi_io_num, bus_config.miso_io_num,
             bus_config.sclk_io_num, device_config.cs_io_num);

    ESP_RETURN_ON_ERROR(spi_bus_initialize(HOST_ID, &bus_config, SPI_DMA_CH_AUTO), TAG,
                        "failed to initialize the SPI bus");
    s_bus_ready = true;

    esp_flash_t *chip = NULL;
    esp_err_t ret = spi_bus_add_flash_device(&chip, &device_config);
    if (ret != ESP_OK) {
        (void)example_ext_flash_deinit(NULL);
        return ret;
    }
    ret = esp_flash_init(chip);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "failed to initialize external flash: %s", esp_err_to_name(ret));
        (void)spi_bus_remove_flash_device(chip);
        (void)example_ext_flash_deinit(NULL);
        return ret;
    }

    uint32_t id = 0;
    uint32_t size = 0;
    ret = esp_flash_read_id(chip, &id);
    if (ret == ESP_OK) {
        ret = esp_flash_get_size(chip, &size);
    }
    if (ret != ESP_OK) {
        (void)spi_bus_remove_flash_device(chip);
        (void)example_ext_flash_deinit(NULL);
        return ret;
    }
    ESP_LOGI(TAG, "Initialized external flash, size=%" PRIu32 " KB, ID=0x%" PRIx32, size / 1024, id);
    *out = chip;
    return ESP_OK;
}

esp_err_t example_ext_flash_deinit(esp_flash_t *chip)
{
    esp_err_t ret = ESP_OK;
    if (chip != NULL) {
        ret = spi_bus_remove_flash_device(chip);
    }
    if (s_bus_ready) {
        esp_err_t err = spi_bus_free(HOST_ID);
        s_bus_ready = false;
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    return ret;
}
