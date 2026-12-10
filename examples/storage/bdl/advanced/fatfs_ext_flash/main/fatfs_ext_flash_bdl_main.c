/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * BDL provider (external NOR) -> generic partition -> wear levelling -> VFS FatFS.
 * The slice is 1 MiB, or the whole chip when the chip is smaller.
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
#include "example_ext_flash.h"

static const char *TAG = "example";

#define BASE_PATH   "/extflash"
#define FILE_PATH   BASE_PATH "/hello.txt"
#define FILE_TEXT   "Hello from FatFS over extra flash BDL!"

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
    ESP_RETURN_ON_FALSE(size >= (128ULL * 1024), ESP_ERR_INVALID_SIZE, TAG, "the external flash is too small");
    ESP_LOGI(TAG, "Generic-partition slice: offset=0 size=%" PRIu64, size);
    return esp_blockdev_generic_partition_get(disk, 0, size, out);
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

    /* NOR needs wear levelling: FAT rewrites the same metadata sectors. */
    ret = wl_get_blockdev(stack->part_dev, &stack->wl_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the wear-levelling BDL");
    log_geometry("WL BDL", stack->wl_dev);

    ret = mount_fat(stack->wl_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to mount the FAT volume");
    return ESP_OK;

unwind:
    (void)bdl_stack_release_handles(stack);
    return ret;
}

/* Unmount, then release the handles. Return the first error. */
static esp_err_t bdl_stack_destroy(bdl_stack_t *stack)
{
    esp_err_t ret = esp_vfs_fat_bdl_unmount(BASE_PATH, stack->wl_dev);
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

    ESP_ERROR_CHECK(bdl_stack_create(&stack));
    ESP_ERROR_CHECK(file_write());
    ESP_ERROR_CHECK(file_verify());

    ESP_ERROR_CHECK(bdl_stack_destroy(&stack));
}
