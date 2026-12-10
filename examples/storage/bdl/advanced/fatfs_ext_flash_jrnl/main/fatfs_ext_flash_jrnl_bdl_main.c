/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * External NOR -> generic partition -> wear levelling -> journal -> VFS FatFS.
 * The journal store is wear-levelled. Formatting uses direct I/O.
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
#include "esp_flash.h"
#include "esp_blockdev/generic_partition.h"
#include "wear_levelling.h"
#include "esp_jrnl.h"
#include "example_ext_flash.h"

static const char *TAG = "example";

#define BASE_PATH   "/extflash"
#define FILE_PATH   BASE_PATH "/hello.txt"
#define FILE_TEXT   "Hello from journaled FatFS on extra flash!"

static void log_geometry(const char *component_name, esp_blockdev_handle_t dev)
{
    ESP_LOGI(TAG, "%s: disk_size=%" PRIu64 " B, read=%u B, write=%u B, erase=%u B", component_name,
             dev->geometry.disk_size, (unsigned)dev->geometry.read_size,
             (unsigned)dev->geometry.write_size, (unsigned)dev->geometry.erase_size);
}

/* Handles this example owns. The BDL consumer is the VFS mount, not a handle. */
typedef struct {
    esp_flash_t *chip;                 /* SPI NOR chip; not a BDL handle */
    esp_blockdev_handle_t flash_dev;   /* BDL provider: the whole chip */
    esp_blockdev_handle_t part_dev;    /* BDL middleware: 1 MiB, or the whole chip */
    esp_blockdev_handle_t wl_dev;      /* BDL middleware: wear levelling */
    esp_blockdev_handle_t jrnl_dev;    /* BDL middleware: journal */
} bdl_stack_t;


/* 1 MiB from the start of the chip, or the whole chip when it is smaller. */
static esp_err_t take_flash_slice(esp_blockdev_handle_t disk, esp_blockdev_handle_t *out)
{
    uint64_t erase = disk->geometry.erase_size;
    ESP_RETURN_ON_FALSE(erase > 0, ESP_ERR_INVALID_SIZE, TAG, "the flash erase size is 0");
    uint64_t size = 1ULL * 1024 * 1024;
    if (size > disk->geometry.disk_size) {
        size = disk->geometry.disk_size;
    }
    size = (size / erase) * erase;
    /* ESP_JRNL_DEFAULT_CONFIG() keeps 32 erase blocks, and wear levelling keeps its own
     * state. 512 KiB leaves a FAT volume after both. A 128 KiB chip passes a check sized
     * for the non-journaled example and then fails inside the journal or the mount. */
    ESP_RETURN_ON_FALSE(size >= (512ULL * 1024), ESP_ERR_INVALID_SIZE, TAG,
                        "the external flash is too small for a journaled FAT volume");
    ESP_LOGI(TAG, "Generic-partition slice: offset=0 size=%" PRIu64, size);
    return esp_blockdev_generic_partition_get(disk, 0, size, out);
}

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

/* True when sector 0 describes a filesystem that extends past the journal device.
 * FatFS mounts that volume anyway: it does not compare the BIOS parameter block
 * with the device size, so the journal store and FAT would overwrite each other.
 */
static bool filesystem_exceeds_device(esp_blockdev_handle_t dev)
{
    uint8_t sec[512];
    size_t gran = dev->geometry.read_size > 0 ? dev->geometry.read_size : 1;
    if (gran > sizeof(sec) || dev->geometry.disk_size < sizeof(sec) || (gran > 1 && (sizeof(sec) % gran) != 0)) {
        return false;
    }
    if (dev->ops->read(dev, sec, sizeof(sec), 0, sizeof(sec)) != ESP_OK) {
        return false;
    }
    uint64_t vbr = fat_vbr_bytes(sec);
    if (vbr > dev->geometry.disk_size) {
        return true;
    }
    if (vbr != 0 || sec[510] != 0x55 || sec[511] != 0xAA) {
        return false;
    }
    for (int i = 0; i < 4; i++) {
        const uint8_t *ent = sec + 446 + (i * 16);
        uint32_t nsec = load_le32(ent + 12);
        if (ent[4] == 0 || nsec == 0) {
            continue;
        }
        uint64_t end = ((uint64_t)load_le32(ent + 8) + nsec) * 512;
        if (end > dev->geometry.disk_size) {
            return true;
        }
    }
    return false;
}

/* A format writes more than the journal store can hold, so it runs in direct I/O. */
static esp_err_t mount_fat_formatted(esp_blockdev_handle_t dev)
{
    bool direct = true;
    ESP_RETURN_ON_ERROR(dev->ops->ioctl(dev, ESP_JRNL_IOCTL_SET_DIRECT_IO, &direct), TAG,
                        "failed to switch the journal to direct I/O");
    const esp_vfs_fat_mount_config_t formatted = {
        .format_if_mount_failed = true,
        .max_files = 4,
    };
    esp_err_t ret = esp_vfs_fat_bdl_mount(BASE_PATH, dev, &formatted);
    direct = false;
    esp_err_t back = dev->ops->ioctl(dev, ESP_JRNL_IOCTL_SET_DIRECT_IO, &direct);
    if (ret == ESP_OK && back != ESP_OK) {
        (void)esp_vfs_fat_bdl_unmount(BASE_PATH, dev);
        ESP_LOGE(TAG, "failed to restore journaled I/O");
        return back;
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to mount the FAT volume");
    ESP_LOGI(TAG, "FAT volume mounted at %s", BASE_PATH);
    return ESP_OK;
}

/*
 * Mount FatFS on the journal handle.
 * A volume larger than the journal device, or a missing filesystem, is formatted
 * in direct I/O so FAT fits beside the journal store.
 */
static esp_err_t mount_fat(esp_blockdev_handle_t dev)
{
    if (filesystem_exceeds_device(dev)) {
        ESP_LOGW(TAG, "the FAT volume is larger than the journal device; formatting");
        return mount_fat_formatted(dev);
    }

    const esp_vfs_fat_mount_config_t plain = {
        .format_if_mount_failed = false,
        .max_files = 4,
    };
    if (esp_vfs_fat_bdl_mount(BASE_PATH, dev, &plain) == ESP_OK) {
        ESP_LOGI(TAG, "FAT volume mounted at %s", BASE_PATH);
        return ESP_OK;
    }
    return mount_fat_formatted(dev);
}

/* Release every handle top-down. Continue after a failure and return the first error. */
static esp_err_t bdl_stack_release_handles(bdl_stack_t *stack)
{
    esp_err_t ret = ESP_OK;

    if (stack->jrnl_dev != NULL) {
        esp_err_t err = stack->jrnl_dev->ops->release(stack->jrnl_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    if (stack->wl_dev != NULL) {
        esp_err_t err = stack->wl_dev->ops->release(stack->wl_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    if (stack->part_dev != NULL) {
        esp_err_t err = stack->part_dev->ops->release(stack->part_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    if (stack->flash_dev != NULL) {
        esp_err_t err = stack->flash_dev->ops->release(stack->flash_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    esp_err_t err = example_ext_flash_deinit(stack->chip);
    if (ret == ESP_OK) {
        ret = err;
    }
    *stack = (bdl_stack_t) {};
    return ret;
}

/* Create the stack bottom-up. On failure, release whatever was already created. */
static esp_err_t bdl_stack_create(bdl_stack_t *stack)
{
    esp_err_t ret = ESP_OK;
    *stack = (bdl_stack_t) {};

    ret = example_ext_flash_init(&stack->chip);
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to initialize the external flash");

    ret = esp_flash_get_blockdev(stack->chip, &stack->flash_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the flash BDL");
    log_geometry("Flash BDL", stack->flash_dev);

    ret = take_flash_slice(stack->flash_dev, &stack->part_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the generic-partition BDL");
    log_geometry("Generic-partition BDL", stack->part_dev);

    ret = wl_get_blockdev(stack->part_dev, &stack->wl_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the wear-levelling BDL");
    log_geometry("WL BDL", stack->wl_dev);

    /* The journal sits on wear levelling so the journal store itself is wear-levelled. */
    esp_jrnl_config_t jrnl_cfg = ESP_JRNL_DEFAULT_CONFIG();
    ret = esp_jrnl_get_blockdev(stack->wl_dev, &jrnl_cfg, &stack->jrnl_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the journal BDL");
    log_geometry("Journal BDL", stack->jrnl_dev);

    ret = mount_fat(stack->jrnl_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to mount the FAT volume");
    return ESP_OK;

unwind:
    (void)bdl_stack_release_handles(stack);
    return ret;
}

/* Unmount, then release the handles. Return the first error. */
static esp_err_t bdl_stack_destroy(bdl_stack_t *stack)
{
    esp_err_t ret = esp_vfs_fat_bdl_unmount(BASE_PATH, stack->jrnl_dev);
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

/* Cancel drops the logged writes. FatFS still holds the sector window, the free-cluster
 * count and the last allocated cluster for those writes. Unmount and mount again so
 * the next operation reads the disk instead of that stale state. */
static esp_err_t journal_cancel(esp_blockdev_handle_t jrnl, esp_err_t err)
{
    (void)jrnl->ops->ioctl(jrnl, ESP_JRNL_IOCTL_TRANS_CANCEL, NULL);
    if (esp_vfs_fat_bdl_unmount(BASE_PATH, jrnl) == ESP_OK) {
        const esp_vfs_fat_mount_config_t plain = {
            .format_if_mount_failed = false,
            .max_files = 4,
        };
        (void)esp_vfs_fat_bdl_mount(BASE_PATH, jrnl, &plain);
    }
    return err;
}

/* Write FILE_TEXT inside one journal transaction, then read it back. */
static esp_err_t file_write_journaled(esp_blockdev_handle_t jrnl)
{
    ESP_LOGI(TAG, "Starting a journal transaction");
    ESP_RETURN_ON_ERROR(jrnl->ops->ioctl(jrnl, ESP_JRNL_IOCTL_TRANS_START, NULL), TAG,
                        "failed to start the journal transaction");

    esp_err_t written = file_write();
    if (written != ESP_OK) {
        return journal_cancel(jrnl, written);
    }

    ESP_RETURN_ON_ERROR(jrnl->ops->ioctl(jrnl, ESP_JRNL_IOCTL_TRANS_COMMIT, NULL), TAG,
                        "failed to commit the journal transaction");
    ESP_LOGI(TAG, "Journal transaction committed");
    return file_verify();
}

void app_main(void)
{
    bdl_stack_t stack = {};

    ESP_ERROR_CHECK(bdl_stack_create(&stack));
    ESP_ERROR_CHECK(file_write_journaled(stack.jrnl_dev));
    ESP_ERROR_CHECK(bdl_stack_destroy(&stack));
}
