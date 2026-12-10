/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * BDL provider (SDMMC) -> BDL consumer (VFS FatFS).
 * The card has its own wear levelling, so this stack has no WL layer.
 * bdl_stack_t records the handles this example owns.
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
#include "example_sdmmc.h"

static const char *TAG = "example";

#define BASE_PATH   "/sdcard"
#define FILE_PATH   BASE_PATH "/hello.txt"
#define FILE_TEXT   "Hello from FatFS over SD BDL!"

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
} bdl_stack_t;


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

    /* The card is not a BDL handle. sdmmc_get_blockdev() borrows it. */
    ret = example_sdmmc_init(&stack->card);
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to initialize the SD card");

    ret = sdmmc_get_blockdev(stack->card, &stack->sd_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the SDMMC BDL");
    log_geometry("SDMMC BDL", stack->sd_dev);

    ret = mount_fat(stack->sd_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to mount the FAT volume");
    return ESP_OK;

unwind:
    (void)bdl_stack_release_handles(stack);
    return ret;
}

/* Unmount, then release the handles. Return the first error. */
static esp_err_t bdl_stack_destroy(bdl_stack_t *stack)
{
    esp_err_t ret = esp_vfs_fat_bdl_unmount(BASE_PATH, stack->sd_dev);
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
