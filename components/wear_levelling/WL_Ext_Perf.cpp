/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "WL_Ext_Perf.h"
#include "Partition.h"
#include <stdlib.h>
#include <inttypes.h>
#include "esp_log.h"

static const char *TAG = "wl_ext_perf";

#define WL_EXT_RESULT_CHECK(result) \
    if (result != ESP_OK) { \
        ESP_LOGE(TAG,"%s(%d): result = 0x%08" PRIx32, __FUNCTION__, __LINE__, (uint32_t) result); \
        return (result); \
    }

WL_Ext_Perf::WL_Ext_Perf(): WL_Flash()
{
    this->sector_buffer = NULL;
}

WL_Ext_Perf::~WL_Ext_Perf()
{
    free(this->sector_buffer);
}

esp_err_t WL_Ext_Perf::config(WL_Config_s *cfg, Partition *partition)
{
    wl_ext_cfg_t *ext_cfg = (wl_ext_cfg_t *)cfg;

    this->flash_sector_size = ext_cfg->flash_sector_size;
    this->fat_sector_size = ext_cfg->fat_sector_size;

    // How many virtual sectors fit in one physical sector (e.g. 4096 / 512 = 8).
    // Used throughout to convert between virtual sector indices and physical sector indices.
    this->flash_fat_sector_size_factor = this->flash_sector_size / this->fat_sector_size;
    if (this->flash_fat_sector_size_factor < 1) {
        return ESP_ERR_INVALID_ARG;
    }

    // Allocate a buffer large enough to hold one full physical sector.
    // Used by erase_sector_fit() to temporarily store surviving virtual sectors.
    this->sector_buffer = (uint32_t *)malloc(ext_cfg->flash_sector_size);
    if (this->sector_buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }

    return WL_Flash::config(cfg, partition);
}

esp_err_t WL_Ext_Perf::init()
{
    return WL_Flash::init();
}

size_t WL_Ext_Perf::get_flash_size()
{
    return WL_Flash::get_flash_size();
}

size_t WL_Ext_Perf::get_sector_size()
{
    return this->fat_sector_size;
}

esp_err_t WL_Ext_Perf::erase_sector(size_t sector)
{
    return WL_Flash::erase_sector(sector);
}

// Partial-sector erase: erases 'count' consecutive virtual sectors starting at
// 'first_erase_sector', all within the same physical sector.
//
// Since flash can only be erased in full physical sectors (flash_sector_size: the erase
// size of the partition, typically 4096 bytes), this function:
//   1. Reads surviving virtual sectors into sector_buffer (RAM)
//   2. Erases the entire physical sector
//   3. Writes the surviving virtual sectors back from sector_buffer
//
// The loop condition (i < pre_check_start) || (i >= count + pre_check_start)
// selects virtual sectors OUTSIDE the erase range — these are the ones to preserve.
//
// NOT crash-safe: if power is lost between steps 2 and 3, the data in
// sector_buffer is lost and the filesystem on top may become corrupted.
// WL_Ext_Safe overrides this method to add crash safety via write-ahead logging.
esp_err_t WL_Ext_Perf::erase_sector_fit(uint32_t first_erase_sector, uint32_t count)
{
    esp_err_t result = ESP_OK;
    ESP_LOGV(TAG, "%s begin, first_erase_sector = 0x%08" PRIx32 ", count = %" PRIu32, __func__, first_erase_sector, count);

    // Compute which physical sector contains the virtual sector, and the offset within it
    uint32_t flash_sector_base_addr = first_erase_sector / this->flash_fat_sector_size_factor;
    uint32_t pre_check_start = first_erase_sector % this->flash_fat_sector_size_factor;

    // Step 1: Read surviving virtual sectors into RAM
    for (int i = 0; i < this->flash_fat_sector_size_factor; i++) {
        if ((i < pre_check_start) || (i >= count + pre_check_start)) {
            result = this->read(flash_sector_base_addr * this->flash_sector_size + i * this->fat_sector_size,
                                &this->sector_buffer[i * this->fat_sector_size / sizeof(uint32_t)],
                                this->fat_sector_size);
            WL_EXT_RESULT_CHECK(result);
        }
    }

    // Step 2: Erase the full physical sector (destroys all virtual sectors)
    result = WL_Flash::erase_sector(flash_sector_base_addr);
    WL_EXT_RESULT_CHECK(result);

    // Step 3: Restore surviving virtual sectors from RAM
    for (int i = 0; i < this->flash_fat_sector_size_factor; i++) {
        if ((i < pre_check_start) || (i >= count + pre_check_start)) {
            result = this->write(flash_sector_base_addr * this->flash_sector_size + i * this->fat_sector_size,
                                 &this->sector_buffer[i * this->fat_sector_size / sizeof(uint32_t)],
                                 this->fat_sector_size);
            WL_EXT_RESULT_CHECK(result);
        }
    }
    return ESP_OK;
}

// Erases a range of virtual sectors specified by byte address and size.
//
// The erase range may span multiple physical sectors and may not be aligned to
// physical sector boundaries. This function splits the range into three parts:
//
//   | physical sec  | physical sec  | physical sec  | physical sec  |
//   |0|0|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|x|0|0|0|0|0|0|
//   | pre           | rest          | rest          | post          |
//
//   x = virtual sectors to erase, 0 = virtual sectors to preserve
//
//   Pre  - partial physical sector at the start (uses erase_sector_fit)
//   Rest - full physical sectors in the middle (erased directly, no buffering needed)
//   Post - partial physical sector at the end (uses erase_sector_fit)
//
// Both start_address and size must be aligned to fat_sector_size, and size must be non-zero.
esp_err_t WL_Ext_Perf::erase_range(size_t start_address, size_t size)
{
    esp_err_t result = ESP_OK;

    // Validate alignment to virtual sector size
    if ((start_address % this->fat_sector_size) != 0) {
        result = ESP_ERR_INVALID_ARG;
    }
    if (((size % this->fat_sector_size) != 0) || (size == 0)) {
        result = ESP_ERR_INVALID_SIZE;
    }
    WL_EXT_RESULT_CHECK(result);

    ESP_LOGV(TAG, "%s begin, addr = 0x%08" PRIx32 ", size = %" PRIu32, __func__, (uint32_t) start_address, (uint32_t) size);
    uint32_t sectors_count = size / this->fat_sector_size;

    // Calculate pre check: virtual sectors at the start that don't fill a full physical sector
    uint32_t pre_check_start = (start_address / this->fat_sector_size) % this->flash_fat_sector_size_factor;
    uint32_t pre_check_count = (this->flash_fat_sector_size_factor - pre_check_start);
    if (pre_check_count > sectors_count) {
        pre_check_count = sectors_count;
    }

    // Calculate post check: virtual sectors at the end that don't fill a full physical sector
    uint32_t post_check_count = (sectors_count - pre_check_count) % this->flash_fat_sector_size_factor;
    uint32_t post_check_start = ((start_address + size - post_check_count * this->fat_sector_size) / this->fat_sector_size);

    // Calculate rest: full physical sectors in the middle that can be erased directly
    uint32_t rest_check_count = sectors_count - pre_check_count - post_check_count;
    // If pre_check covers exactly one full physical sector from the start, treat it as rest instead
    if ((pre_check_count == this->flash_fat_sector_size_factor) && (0 == pre_check_start)) {
        rest_check_count+=this->flash_fat_sector_size_factor;
        pre_check_count = 0;
    }
    uint32_t rest_check_start = start_address + pre_check_count * this->fat_sector_size;

    // Erase partial physical sector at the start (preserves surrounding virtual sectors)
    if (pre_check_count != 0) {
        result = this->erase_sector_fit(start_address / this->fat_sector_size, pre_check_count);
        WL_EXT_RESULT_CHECK(result);
    }
    ESP_LOGV(TAG, "%s rest_check_start = %" PRIu32 ", pre_check_count=%" PRIu32 ", rest_check_count=%" PRIu32 ", post_check_count=%" PRIu32, __func__, rest_check_start, pre_check_count, rest_check_count, post_check_count);

    // Erase full physical sectors in the middle (no buffering needed)
    if (rest_check_count > 0) {
        rest_check_count = rest_check_count / this->flash_fat_sector_size_factor;
        size_t start_sector = rest_check_start / this->flash_sector_size;
        for (size_t i = 0; i < rest_check_count; i++) {
            result = WL_Flash::erase_sector(start_sector + i);
            WL_EXT_RESULT_CHECK(result);
        }
    }

    // Erase partial physical sector at the end (preserves surrounding virtual sectors)
    if (post_check_count != 0) {
        result = this->erase_sector_fit(post_check_start, post_check_count);
        WL_EXT_RESULT_CHECK(result);
    }
    return ESP_OK;
}
