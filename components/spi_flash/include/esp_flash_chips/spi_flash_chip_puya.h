/*
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_flash_chips/spi_flash_chip_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PY25Q256HB_JEDEC_ID 0x852019u

#ifdef CONFIG_SPI_FLASH_SUPPORT_PUYA_CHIP
extern const spi_flash_chip_t esp_flash_chip_puya;
#else
extern __attribute__((weak)) const spi_flash_chip_t esp_flash_chip_puya;
#endif

#ifdef __cplusplus
}
#endif
