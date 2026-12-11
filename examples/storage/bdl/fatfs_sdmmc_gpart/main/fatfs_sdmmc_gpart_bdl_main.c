/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * BDL provider (SDMMC) -> BDL middleware (generic partition) -> BDL consumer (VFS FatFS).
 * The slice is a fixed offset and size. This example does not write an MBR.
 */

#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <stdbool.h>
#include <sys/stat.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_blockdev.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "esp_blockdev/generic_partition.h"
#include "example_sdmmc.h"

static const char *TAG = "example";

#define BASE_PATH   "/sdcard"
#define FILE_PATH   BASE_PATH "/hello.txt"
#define FILE_TEXT   "Hello from FatFS over an SD slice!"

static void log_geometry(const char *component_name, esp_blockdev_handle_t dev)
{
    ESP_LOGI(TAG, "%s: disk_size=%" PRIu64 " B, read=%u B, write=%u B, erase=%u B", component_name,
             dev->geometry.disk_size, (unsigned)dev->geometry.read_size,
             (unsigned)dev->geometry.write_size, (unsigned)dev->geometry.erase_size);
}

/* Handles this example owns. The BDL consumer is the VFS mount, not a handle. */
typedef struct {
    sdmmc_card_t *card;              /* host and card; not a BDL handle */
    esp_blockdev_handle_t sd_dev;    /* BDL provider: the whole card */
    esp_blockdev_handle_t part_dev;  /* BDL middleware: one slice of the card */
} bdl_stack_t;


static uint32_t load_le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t load_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Bytes named by a FAT BIOS parameter block, or 0 when sec is not one. */
static uint64_t fat_vbr_bytes(const uint8_t *sec)
{
    if (sec[510] != 0x55 || sec[511] != 0xAA || (sec[0] != 0xEB && sec[0] != 0xE9)) {
        return 0;
    }
    uint32_t bps = load_le16(sec + 11);
    if (bps != 512 && bps != 1024 && bps != 2048 && bps != 4096) {
        return 0;
    }
    uint32_t tot16 = load_le16(sec + 19);
    uint32_t tot32 = load_le32(sec + 32);
    uint32_t tot = tot16 != 0 ? tot16 : tot32;
    if (tot == 0) {
        return 0;
    }
    return (uint64_t)tot * bps;
}

static bool ranges_overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1)
{
    return a0 < b1 && b0 < a1;
}

/* The slice is a raw range. Stop when it covers a filesystem already on the card. */
static esp_err_t slice_overlaps_filesystem(esp_blockdev_handle_t disk, uint64_t start, uint64_t size)
{
    uint8_t sec[512];
    size_t gran = disk->geometry.read_size > 0 ? disk->geometry.read_size : 1;
    if (gran > sizeof(sec) || disk->geometry.disk_size < sizeof(sec) || (gran > 1 && (sizeof(sec) % gran) != 0)) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(disk->ops->read(disk, sec, sizeof(sec), 0, sizeof(sec)), TAG,
                        "failed to read the card's first sector");

    uint64_t slice_end = start + size;
    uint64_t vbr = fat_vbr_bytes(sec);
    if (vbr != 0) {
        ESP_RETURN_ON_FALSE(!ranges_overlap(start, slice_end, 0, vbr), ESP_ERR_INVALID_STATE, TAG,
                            "the slice overlaps the FAT volume already on the card");
        return ESP_OK;
    }
    if (sec[510] != 0x55 || sec[511] != 0xAA) {
        return ESP_OK;
    }
    for (int i = 0; i < 4; i++) {
        const uint8_t *ent = sec + 446 + (i * 16);
        uint32_t nsec = load_le32(ent + 12);
        if (ent[4] == 0 || nsec == 0) {
            continue;
        }
        uint64_t part_start = (uint64_t)load_le32(ent + 8) * 512;
        uint64_t part_end = part_start + (uint64_t)nsec * 512;
        ESP_RETURN_ON_FALSE(!ranges_overlap(start, slice_end, part_start, part_end), ESP_ERR_INVALID_STATE, TAG,
                            "the slice overlaps partition %d already on the card", i + 1);
    }
    return ESP_OK;
}

/* One erase-aligned slice. This example does not write an MBR. */
static esp_err_t take_sd_slice(esp_blockdev_handle_t disk, esp_blockdev_handle_t *out)
{
    uint64_t erase = disk->geometry.erase_size ? disk->geometry.erase_size : 512;
    uint64_t start = 1ULL * 1024 * 1024;
    if ((start % erase) != 0) {
        start += erase - (start % erase);
    }
    ESP_RETURN_ON_FALSE(start < disk->geometry.disk_size, ESP_ERR_INVALID_SIZE, TAG,
                        "the card is too small for the example slice");
    uint64_t size = 16ULL * 1024 * 1024;
    uint64_t avail = disk->geometry.disk_size - start;
    if (size > avail) {
        size = avail;
    }
    size = (size / erase) * erase;
    ESP_RETURN_ON_FALSE(size > 0, ESP_ERR_INVALID_SIZE, TAG, "the slice rounded to zero");
    esp_err_t overlap = slice_overlaps_filesystem(disk, start, size);
    if (overlap != ESP_OK) {
        return overlap;
    }
    ESP_LOGI(TAG, "Generic-partition slice: offset=%" PRIu64 " size=%" PRIu64, start, size);
    return esp_blockdev_generic_partition_get(disk, start, size, out);
}

/* BDL consumer: mount FatFS on the top handle. */
static esp_err_t mount_fat(esp_blockdev_handle_t dev)
{
    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = 4,
    };
    ESP_RETURN_ON_ERROR(esp_vfs_fat_bdl_mount(BASE_PATH, dev, &mount_config), TAG,
                        "failed to mount the FAT volume");
    ESP_LOGI(TAG, "FAT volume mounted at %s", BASE_PATH);
    return ESP_OK;
}

/* Release every handle top-down. Continue after a failure and return the first error. */
static esp_err_t bdl_stack_release_handles(bdl_stack_t *stack)
{
    esp_err_t ret = ESP_OK;

    if (stack->part_dev != NULL) {
        esp_err_t err = stack->part_dev->ops->release(stack->part_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    if (stack->sd_dev != NULL) {
        esp_err_t err = stack->sd_dev->ops->release(stack->sd_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    if (stack->card != NULL) {
        example_sdmmc_deinit(stack->card);
    }
    *stack = (bdl_stack_t) {};
    return ret;
}

/* Create the stack bottom-up. On failure, release whatever was already created. */
static esp_err_t bdl_stack_create(bdl_stack_t *stack)
{
    esp_err_t ret = ESP_OK;
    *stack = (bdl_stack_t) {};

    ret = example_sdmmc_init(&stack->card);
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to initialize the SD card");

    ret = sdmmc_get_blockdev(stack->card, &stack->sd_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the SDMMC BDL");
    log_geometry("SDMMC BDL", stack->sd_dev);

    ret = take_sd_slice(stack->sd_dev, &stack->part_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the generic-partition BDL");
    log_geometry("Generic-partition BDL", stack->part_dev);

    ret = mount_fat(stack->part_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to mount the FAT volume");
    return ESP_OK;

unwind:
    (void)bdl_stack_release_handles(stack);
    return ret;
}

/* Unmount, then release the handles. Return the first error. */
static esp_err_t bdl_stack_destroy(bdl_stack_t *stack)
{
    esp_err_t ret = esp_vfs_fat_bdl_unmount(BASE_PATH, stack->part_dev);
    esp_err_t rel = bdl_stack_release_handles(stack);
    if (ret == ESP_OK) {
        ret = rel;
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to destroy the BDL stack");
    ESP_LOGI(TAG, "BDL stack destroyed");
    return ESP_OK;
}

/* Write FILE_TEXT to FILE_PATH. */
static esp_err_t file_write(void)
{
    ESP_LOGI(TAG, "Writing %s", FILE_PATH);
    FILE *f = fopen(FILE_PATH, "w");
    ESP_RETURN_ON_FALSE(f != NULL, ESP_FAIL, TAG, "failed to open the file for writing");

    int written = fprintf(f, "%s\n", FILE_TEXT);
    fclose(f);
    ESP_RETURN_ON_FALSE(written > 0, ESP_FAIL, TAG, "failed to write the file");

    ESP_LOGI(TAG, "File written");
    return ESP_OK;
}

/* Read FILE_PATH back and compare it with FILE_TEXT. */
static esp_err_t file_verify(void)
{
    struct stat st = {};
    ESP_RETURN_ON_FALSE(stat(FILE_PATH, &st) == 0, ESP_FAIL, TAG, "%s is missing", FILE_PATH);

    ESP_LOGI(TAG, "Reading %s (%ld B)", FILE_PATH, (long)st.st_size);
    FILE *f = fopen(FILE_PATH, "r");
    ESP_RETURN_ON_FALSE(f != NULL, ESP_FAIL, TAG, "failed to open the file for reading");

    char line[128] = {};
    char *read = fgets(line, sizeof(line), f);
    fclose(f);
    ESP_RETURN_ON_FALSE(read != NULL, ESP_FAIL, TAG, "failed to read the file");

    line[strcspn(line, "\n")] = '\0';
    ESP_LOGI(TAG, "Read from file: '%s'", line);
    ESP_RETURN_ON_FALSE(strcmp(line, FILE_TEXT) == 0, ESP_FAIL, TAG, "the file contents do not match");
    return ESP_OK;
}

void app_main(void)
{
    bdl_stack_t stack = {};

    /* A slice that overlaps a partition already on the card is a refusal, not a crash. */
    esp_err_t ret = bdl_stack_create(&stack);
    if (ret == ESP_ERR_INVALID_STATE) {
        return;
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(file_write());
    ESP_ERROR_CHECK(file_verify());

    ESP_ERROR_CHECK(bdl_stack_destroy(&stack));
}
