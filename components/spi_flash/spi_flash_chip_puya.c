/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Puya PY25Q256HB support. The device exposes a one-bit extended address
 * register (EAR), while the ESP32-S31 SPI0 XIP path uses a 24-bit address
 * window. Keep EAR at zero whenever IDF enters or leaves a flash operation.
 */

#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_flash.h"
#include "esp_macros.h"
#include "esp_rom_sys.h"
#include "esp_flash_chips/spi_flash_chip_generic.h"
#include "esp_flash_chips/spi_flash_chip_puya.h"
#include "esp_flash_chips/spi_flash_chip_winbond.h"

#define PY_EAR_READ       0xC8u
#define PY_EAR_WRITE_EN   0x06u
#define PY_EAR_WRITE      0xC5u
#define PY_EAR_MASK       0x01u
#define PY_EAR_RETRIES    3u
#define PY_RESET_RECOVERY_US  12000u  // Maximum tReady, PY25Q256HB datasheet, Table 5-3-1

/* These operations are shared by the Winbond-compatible driver, but are not
 * part of the public chip-driver header. */
extern esp_err_t spi_flash_chip_winbond_read(esp_flash_t *, void *, uint32_t, uint32_t);
extern esp_err_t spi_flash_chip_winbond_page_program(esp_flash_t *, const void *, uint32_t, uint32_t);
extern esp_err_t spi_flash_chip_winbond_erase_sector(esp_flash_t *, uint32_t);
extern esp_err_t spi_flash_chip_winbond_erase_block(esp_flash_t *, uint32_t);

static DRAM_ATTR uint8_t s_ear_zero;
static const DRAM_ATTR char s_reset_message[] =
    "PY25Q256HB EAR restore failed; resetting flash\r\n";
static const DRAM_ATTR char s_halt_message[] =
    "PY25Q256HB flash recovery failed; power cycle required\r\n";

static esp_err_t IRAM_ATTR py25q256hb_command(esp_flash_t *chip, uint16_t opcode,
                                               const uint8_t *data, uint8_t length)
{
    spi_flash_trans_t trans = {
        .command = opcode,
        .mosi_len = length,
        .mosi_data = data,
    };
    return chip->host->driver->common_command(chip->host, &trans);
}

static esp_err_t IRAM_ATTR py25q256hb_read_ear(esp_flash_t *chip, uint8_t *value)
{
    spi_flash_trans_t trans = {
        .command = PY_EAR_READ,
        .miso_len = 1,
        .miso_data = value,
    };
    return chip->host->driver->common_command(chip->host, &trans);
}

static esp_err_t IRAM_ATTR py25q256hb_restore_ear_zero(esp_flash_t *chip)
{
    if (chip->busy) {
        esp_err_t err = chip->chip_drv->wait_idle(chip, chip->chip_drv->timeout->block_erase_timeout);
        if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
            return err;
        }
    }

    uint8_t value = 0xFF;
    esp_err_t err = py25q256hb_read_ear(chip, &value);
    if (err != ESP_OK) {
        return err;
    }
    if ((value & (uint8_t)~PY_EAR_MASK) != 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if ((value & PY_EAR_MASK) == 0) {
        return ESP_OK;
    }

    for (unsigned attempt = 0; attempt < PY_EAR_RETRIES; ++attempt) {
        err = py25q256hb_command(chip, PY_EAR_WRITE_EN, NULL, 0);
        if (err != ESP_OK) {
            continue;
        }
        err = py25q256hb_command(chip, PY_EAR_WRITE, &s_ear_zero, 1);
        if (err != ESP_OK) {
            continue;
        }
        err = chip->chip_drv->wait_idle(chip, chip->chip_drv->timeout->idle_timeout);
        if (err != ESP_OK) {
            continue;
        }
        value = 0xFF;
        err = py25q256hb_read_ear(chip, &value);
        if (err == ESP_OK && value == 0) {
            return ESP_OK;
        }
    }
    return err == ESP_OK ? ESP_ERR_INVALID_STATE : err;
}

static void IRAM_ATTR __attribute__((noreturn)) py25q256hb_reset_before_xip_resume(esp_flash_t *chip)
{
    esp_rom_printf(s_reset_message);
    // An MCU reset alone can leave EAR set. Never reset a flash that may still be programming or erasing.
    const spi_flash_chip_t *drv = chip->chip_drv;
    if (drv->wait_idle(chip, drv->timeout->idle_timeout) == ESP_OK && drv->reset(chip) == ESP_OK) {
        // A status read during tReady may be ignored. Verify the bank before restarting the MCU.
        esp_rom_delay_us(PY_RESET_RECOVERY_US);
        uint8_t ear = 0xFF;
        if (py25q256hb_read_ear(chip, &ear) == ESP_OK && ear == 0) {
            esp_rom_software_reset_system();
        }
    }

    // Stay in IRAM if we cannot confirm that 3-byte boot reads are safe.
    esp_rom_printf(s_halt_message);
    ESP_INFINITE_LOOP();
}

static esp_err_t IRAM_ATTR py25q256hb_pre_operation(esp_flash_t *chip, uint32_t flags)
{
    (void)flags;
    if (py25q256hb_restore_ear_zero(chip) != ESP_OK) {
        py25q256hb_reset_before_xip_resume(chip);
    }
    return ESP_OK;
}

static esp_err_t IRAM_ATTR py25q256hb_post_operation(esp_flash_t *chip, esp_err_t operation_err)
{
    if (py25q256hb_restore_ear_zero(chip) != ESP_OK) {
        py25q256hb_reset_before_xip_resume(chip);
    }
    return operation_err;
}

static esp_err_t py25q256hb_probe(esp_flash_t *chip, uint32_t flash_id)
{
    (void)chip;
    return flash_id == PY25Q256HB_JEDEC_ID ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static spi_flash_caps_t py25q256hb_get_caps(esp_flash_t *chip)
{
    (void)chip;
    return SPI_FLASH_CHIP_CAP_32MB_SUPPORT;
}

const spi_flash_chip_t esp_flash_chip_puya = {
    .name = "puya",
    .probe = py25q256hb_probe,
    .get_chip_caps = py25q256hb_get_caps,
    .timeout = &spi_flash_chip_generic_timeout,
    .reset = spi_flash_chip_generic_reset,
    .detect_size = spi_flash_chip_generic_detect_size,
    .erase_chip = spi_flash_chip_generic_erase_chip,
    .erase_sector = spi_flash_chip_winbond_erase_sector,
    .erase_block = spi_flash_chip_winbond_erase_block,
    .sector_size = 4096,
    .block_erase_size = 65536,
    .get_chip_write_protect = spi_flash_chip_generic_get_write_protect,
    .set_chip_write_protect = spi_flash_chip_generic_set_write_protect,
    .read = spi_flash_chip_winbond_read,
    .write = spi_flash_chip_generic_write,
    .program_page = spi_flash_chip_winbond_page_program,
    .page_size = 256,
    .write_encrypted = spi_flash_chip_generic_write_encrypted,
    .wait_idle = spi_flash_chip_generic_wait_idle,
    .set_io_mode = spi_flash_chip_generic_set_io_mode,
    .get_io_mode = spi_flash_chip_generic_get_io_mode,
    .read_reg = spi_flash_chip_generic_read_reg,
    .yield = spi_flash_chip_generic_yield,
    .sus_setup = spi_flash_chip_generic_suspend_cmd_conf,
    .read_unique_id = spi_flash_chip_generic_read_unique_id_none,
    .config_host_io_mode = spi_flash_chip_generic_config_host_io_mode,
    .pre_operation = py25q256hb_pre_operation,
    .post_operation = py25q256hb_post_operation,
};
