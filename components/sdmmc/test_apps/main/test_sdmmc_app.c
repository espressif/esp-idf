/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "unity.h"
#include "unity_fixture.h"
#include "unity_test_utils.h"
#include "sd_protocol_defs.h"
#include "sdmmc_cmd.h"
#include "sdmmc_test_begin_end_sd.h"
#include "sdmmc_test_rw_common.h"
#include "esp_private/sdmmc_common.h"
#include "esp_blockdev.h"
#include "esp_private/sdmmc_blockdev.h"

#define TEST_MEMORY_LEAK_THRESHOLD (200)

static size_t test_get_bus_width(int slot)
{
    (void)slot;
    return 1;
}

static bool test_check_buffer_alignment(int slot, const void *buf, size_t size)
{
    (void)slot;
    (void)buf;
    (void)size;
    return true;
}

static esp_err_t test_fail_transaction(int slot, sdmmc_command_t *cmdinfo)
{
    (void)slot;
    (void)cmdinfo;
    return ESP_ERR_INVALID_STATE;
}

static uint32_t s_erase_timeout_ms;

static esp_err_t test_record_erase_timeout(int slot, sdmmc_command_t *cmdinfo)
{
    (void)slot;
    if (cmdinfo->opcode == MMC_ERASE) {
        s_erase_timeout_ms = cmdinfo->timeout_ms;
    }
    return ESP_OK;
}

static uint32_t test_get_erase_timeout_ms(sdmmc_card_t *card, size_t sector_count)
{
    card->host.do_transaction = test_record_erase_timeout;
    card->ocr = SD_OCR_SDHC_CAP;
    card->csd.sector_size = 512;
    card->csd.capacity = sector_count;
    s_erase_timeout_ms = 0;
    TEST_ESP_OK(sdmmc_erase_sectors(card, 0, sector_count, SDMMC_ERASE_ARG));
    return s_erase_timeout_ms;
}

TEST_CASE("sdmmc erase timeout does not overflow for large erases", "[sdmmc]")
{
    // SD card that does not report erase timeout parameters
    sdmmc_card_t card = {};
    TEST_ASSERT_EQUAL_UINT32(1000, test_get_erase_timeout_ms(&card, 8));
    TEST_ASSERT_EQUAL_UINT32(2048000, test_get_erase_timeout_ms(&card, 8388608));  // 4 GiB
    TEST_ASSERT_EQUAL_UINT32(15218250, test_get_erase_timeout_ms(&card, 62333952));  // 32 GB card

    // SD card that reports erase timeout parameters
    card.ssr.alloc_unit_kb = 4096;
    card.ssr.erase_size_au = 8;
    card.ssr.erase_timeout = 2;
    card.ssr.erase_offset = 1;
    TEST_ASSERT_EQUAL_UINT32(3000, test_get_erase_timeout_ms(&card, 65536));  // 32 MiB
    TEST_ASSERT_EQUAL_UINT32(513000, test_get_erase_timeout_ms(&card, 16777216));  // 8 GiB

    card.ssr.alloc_unit_kb = 65536;
    card.ssr.erase_size_au = 2;
    card.ssr.erase_timeout = 16;
    TEST_ASSERT_EQUAL_UINT32(65544000, test_get_erase_timeout_ms(&card, 1073741824));  // 512 GiB

    // the longest timeout is limited to what the hosts can handle
    card.ssr.alloc_unit_kb = 16;
    card.ssr.erase_size_au = 1;
    card.ssr.erase_timeout = 63;
    card.ssr.erase_offset = 3;
    TEST_ASSERT_EQUAL_UINT32(INT32_MAX, test_get_erase_timeout_ms(&card, 8388608));

    // eMMC
    sdmmc_card_t mmc = {};
    mmc.is_mmc = 1;
    mmc.ext_csd.sec_feature = EXT_CSD_SEC_GB_CL_EN;
    TEST_ASSERT_EQUAL_UINT32(15218250, test_get_erase_timeout_ms(&mmc, 62333952));
}

TEST_CASE("sdmmc card deinit releases allocated aligned buffer", "[sdmmc]")
{
    sdmmc_card_t card = {};
    card.host.flags = SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF;
    card.host.dma_aligned_buffer = malloc(SDMMC_IO_BLOCK_SIZE);
    TEST_ASSERT_NOT_NULL(card.host.dma_aligned_buffer);

    TEST_ESP_OK(sdmmc_card_deinit(&card));
    TEST_ASSERT_NULL(card.host.dma_aligned_buffer);
    TEST_ESP_OK(sdmmc_card_deinit(&card));

    void *caller_owned_buffer = malloc(SDMMC_IO_BLOCK_SIZE);
    TEST_ASSERT_NOT_NULL(caller_owned_buffer);
    card.host.flags = 0;
    card.host.dma_aligned_buffer = caller_owned_buffer;
    TEST_ESP_OK(sdmmc_card_deinit(&card));
    TEST_ASSERT_EQUAL_PTR(caller_owned_buffer, card.host.dma_aligned_buffer);
    free(caller_owned_buffer);

    TEST_ESP_ERR(ESP_ERR_INVALID_ARG, sdmmc_card_deinit(NULL));
}

TEST_CASE("sdmmc card init releases allocated aligned buffer on failure", "[sdmmc]")
{
    sdmmc_host_t host = {
        .flags = SDMMC_HOST_FLAG_1BIT | SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF,
        .get_bus_width = test_get_bus_width,
        .do_transaction = test_fail_transaction,
        .check_buffer_alignment = test_check_buffer_alignment,
    };
    sdmmc_card_t card;

    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, sdmmc_card_init(&host, &card));
    TEST_ASSERT_NULL(card.host.dma_aligned_buffer);
}

TEST_CASE("sdmmc card init rejects preset buffer with ALLOC_ALIGNED_BUF", "[sdmmc]")
{
    void *caller_owned_buffer = malloc(SDMMC_IO_BLOCK_SIZE);
    TEST_ASSERT_NOT_NULL(caller_owned_buffer);

    sdmmc_host_t host = {
        .flags = SDMMC_HOST_FLAG_1BIT | SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF,
        .get_bus_width = test_get_bus_width,
        .do_transaction = test_fail_transaction,
        .check_buffer_alignment = test_check_buffer_alignment,
        .dma_aligned_buffer = caller_owned_buffer,
    };
    sdmmc_card_t card;
    memset(&card, 0xAA, sizeof(card));

    TEST_ESP_ERR(ESP_ERR_INVALID_STATE, sdmmc_card_init(&host, &card));
    /* card must be left untouched, and the caller keeps ownership of the buffer */
    TEST_ASSERT_EQUAL_PTR(caller_owned_buffer, host.dma_aligned_buffer);
    for (size_t i = 0; i < sizeof(card); i++) {
        TEST_ASSERT_EQUAL_UINT8(0xAA, ((uint8_t *)&card)[i]);
    }

    free(caller_owned_buffer);
}

#define TEST_FULL_ERASE_SECTORS 8192

static int s_erase_arg;
static int s_sanitize_count;

static esp_err_t test_record_full_erase(int slot, sdmmc_command_t *cmdinfo)
{
    (void)slot;
    switch (cmdinfo->opcode) {
    case SD_ERASE_GROUP_START:
    case MMC_ERASE_GROUP_START:
        TEST_ASSERT_EQUAL_UINT32(0, cmdinfo->arg);
        break;
    case SD_ERASE_GROUP_END:
    case MMC_ERASE_GROUP_END:
        TEST_ASSERT_EQUAL_UINT32(TEST_FULL_ERASE_SECTORS - 1, cmdinfo->arg);
        break;
    case MMC_ERASE:
        s_erase_arg = cmdinfo->arg;
        break;
    case MMC_SWITCH:
        // sanitize, after the erase command
        TEST_ASSERT_EQUAL_UINT32(EXT_CSD_SANITIZE_START, (cmdinfo->arg >> 16) & 0xff);
        TEST_ASSERT_NOT_EQUAL(-1, s_erase_arg);
        s_sanitize_count++;
        break;
    default:
        TEST_FAIL_MESSAGE("unexpected command");
    }
    return ESP_OK;
}

static esp_err_t test_full_erase(bool is_mmc, uint8_t ext_csd_rev, uint8_t sec_feature)
{
    sdmmc_card_t card = {};
    card.host.do_transaction = test_record_full_erase;
    card.is_mmc = is_mmc;
    card.ocr = SD_OCR_SDHC_CAP;
    card.csd.sector_size = 512;
    card.csd.capacity = TEST_FULL_ERASE_SECTORS;
    card.ext_csd.rev = ext_csd_rev;
    card.ext_csd.sec_feature = sec_feature;
    s_erase_arg = -1;
    s_sanitize_count = 0;
    return sdmmc_full_erase(&card);
}

TEST_CASE("sdmmc full erase of an SD card", "[sdmmc]")
{
    TEST_ESP_OK(test_full_erase(false, 0, 0));
    TEST_ASSERT_EQUAL(SDMMC_SD_ERASE_ARG, s_erase_arg);
    TEST_ASSERT_EQUAL(0, s_sanitize_count);
}

TEST_CASE("sdmmc full erase of MMC with sanitize uses discard and sanitize", "[sdmmc]")
{
    TEST_ESP_OK(test_full_erase(true, EXT_CSD_REV_1_6, EXT_CSD_SEC_GB_CL_EN | EXT_CSD_SEC_SANITIZE));
    TEST_ASSERT_EQUAL(SDMMC_MMC_DISCARD_ARG, s_erase_arg);
    TEST_ASSERT_EQUAL(1, s_sanitize_count);
}

TEST_CASE("sdmmc full erase of MMC without sanitize uses trim", "[sdmmc]")
{
    TEST_ESP_OK(test_full_erase(true, EXT_CSD_REV_1_6, EXT_CSD_SEC_GB_CL_EN));
    TEST_ASSERT_EQUAL(SDMMC_MMC_TRIM_ARG, s_erase_arg);
    TEST_ASSERT_EQUAL(0, s_sanitize_count);
}

TEST_CASE("sdmmc full erase of MMC without discard uses trim", "[sdmmc]")
{
    TEST_ESP_OK(test_full_erase(true, EXT_CSD_REV_1_6 - 1, EXT_CSD_SEC_GB_CL_EN));
    TEST_ASSERT_EQUAL(SDMMC_MMC_TRIM_ARG, s_erase_arg);
    TEST_ASSERT_EQUAL(0, s_sanitize_count);
}

TEST_CASE("sdmmc full erase of MMC without sanitize and trim is not supported", "[sdmmc]")
{
    TEST_ESP_ERR(ESP_ERR_NOT_SUPPORTED, test_full_erase(true, EXT_CSD_REV_1_6, 0));
    TEST_ASSERT_EQUAL(-1, s_erase_arg);
    TEST_ASSERT_EQUAL(0, s_sanitize_count);
}

TEST_CASE("sdmmc blockdev converts byte ranges to sectors", "[sdmmc]")
{
    size_t start_sector;
    size_t sector_count;

    TEST_ESP_OK(sdmmc_blockdev_calculate_sectors(512, UINT64_C(0x100000000), 1024,
                                                 &start_sector, &sector_count));
    TEST_ASSERT_EQUAL_UINT32(8388608, start_sector);
    TEST_ASSERT_EQUAL_UINT32(2, sector_count);

    TEST_ESP_OK(sdmmc_blockdev_calculate_sectors(512, UINT64_C(0x100000000), 0,
                                                 &start_sector, &sector_count));
    TEST_ASSERT_EQUAL_UINT32(8388608, start_sector);
    TEST_ASSERT_EQUAL_UINT32(0, sector_count);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      sdmmc_blockdev_calculate_sectors(512, 1, 512, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      sdmmc_blockdev_calculate_sectors(512, 0, 1, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      sdmmc_blockdev_calculate_sectors(0, 0, 512, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      sdmmc_blockdev_calculate_sectors(512, UINT64_MAX - 511, 512, NULL, NULL));
}

TEST_CASE("sdmmc extra, bdl interface test", "[sdcard]")
{
    sdmmc_card_t card;
    int slot = 1;
    int width = 1;
    int freq_khz = SDMMC_FREQ_DEFAULT;
    sdmmc_test_sd_skip_if_board_incompatible(slot, width, freq_khz, 0, 0);
    sdmmc_test_sd_begin(slot, width, freq_khz, 0, &card);

    uint8_t erased_val = card.scr.erase_mem_state == 0 ? 0 : 255;  // SD card marks erased space either 0 or as 0xFF (255)

    //get the block-device interface instance
    esp_blockdev_handle_t sdmmc_blockdev = NULL;
    TEST_ESP_OK(sdmmc_get_blockdev(&card, &sdmmc_blockdev));
    TEST_ASSERT_NOT_NULL(sdmmc_blockdev);

    const uint64_t target_addr = 512 * 10;// a multiple of 512 (sector size)
    const size_t data_size = 1024; // a multiple of 512 (sector size)

    //write to the blockdev
    uint8_t* test_data = malloc(data_size);
    memset((void*)test_data, 'A', data_size);
    TEST_ESP_OK(sdmmc_blockdev->ops->write(sdmmc_blockdev, test_data, target_addr, data_size));

    //read from the blockdev the data written before
    uint8_t* data_buffer = malloc(data_size);
    memset((void*)data_buffer, 'X', data_size);
    TEST_ESP_OK(sdmmc_blockdev->ops->read(sdmmc_blockdev, data_buffer, data_size, target_addr, data_size));
    TEST_ASSERT_EQUAL(0, memcmp(test_data, data_buffer, data_size));

    //erase the data from the blockdev and check it's really wiped
    TEST_ESP_OK(sdmmc_blockdev->ops->erase(sdmmc_blockdev, target_addr, data_size));
    TEST_ESP_OK(sdmmc_blockdev->ops->read(sdmmc_blockdev, data_buffer, data_size, target_addr, data_size));
    {
        uint8_t ten_erased[10] = {[0 ... 9] = erased_val};
        TEST_ASSERT_EQUAL(0, memcmp(ten_erased, data_buffer, 10));
    }
    free(data_buffer);
    free(test_data);

    //release the BDL object
    TEST_ESP_OK(sdmmc_blockdev->ops->release(sdmmc_blockdev));
    sdmmc_test_sd_end(&card);
}

TEST_CASE("sdmmc extra, multiblock unaligned rw test", "[sdcard]")
{
    sdmmc_card_t card;
    int slot = 1;
    int width = 1;
    int freq_khz = SDMMC_FREQ_DEFAULT;
    sdmmc_test_sd_skip_if_board_incompatible(slot, width, freq_khz, 0, 0);
    sdmmc_test_sd_begin(slot, width, freq_khz, 0, &card);
    sdmmc_test_rw_unaligned_buffer_multiblock(&card, 4);
    sdmmc_test_sd_end(&card);
}

void setUp(void)
{
    unity_utils_record_free_mem();
}

void tearDown(void)
{
    unity_utils_evaluate_leaks_direct(TEST_MEMORY_LEAK_THRESHOLD);
}

void app_main(void)
{
    unity_run_menu();
}
