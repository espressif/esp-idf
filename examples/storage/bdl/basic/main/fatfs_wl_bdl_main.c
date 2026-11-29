/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * FatFS on a wear-levelled SPI flash partition, created from BDL handles:
 *
 *     FAT volume       esp_vfs_fat_bdl_mount()       BDL consumer, the top of the stack
 *         |
 *     WL BDL           wl_get_blockdev()             middleware BDL, required on NOR flash
 *         |
 *     partition BDL    esp_partition_get_blockdev()  BDL provider, the bottom of the stack
 *         |
 *     'storage' partition of the internal SPI flash
 *
 * Only bdl_stack_create() and bdl_stack_destroy() name the components, the
 * file operations in between are plain POSIX calls.
 *
 * A BDL instance can take part in several stacks, so a handle carries no link
 * to the layer below it. Modelling the stack you create is therefore the
 * recommended practice: keep its layers in your own type (bdl_stack_t here)
 * and pair the creation with a destruction that mirrors it in reverse.
 */

#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <sys/stat.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_blockdev.h"
#include "esp_partition.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"

static const char *TAG = "example";

#define BASE_PATH   "/spiflash"
#define FILE_PATH   BASE_PATH "/hello.txt"
#define FILE_TEXT   "Hello from FatFS over BDL!"

static void log_geometry(const char *component_name, esp_blockdev_handle_t dev)
{
    ESP_LOGI(TAG, "%s: disk_size=%" PRIu64 " B, read=%u B, write=%u B, erase=%u B", component_name,
             dev->geometry.disk_size, (unsigned)dev->geometry.read_size,
             (unsigned)dev->geometry.write_size, (unsigned)dev->geometry.erase_size);
}

/* Model of the BDL stack this example creates, one field per layer.
 * Keeping such a model is the recommended way of managing any BDL stack consistently.
 * FatFS, the topmost layer and the BDL consumer, is intentionally left out.
 */
typedef struct {
    esp_blockdev_handle_t partition_dev;    //bottom layer, the raw 'storage' partition (internal SPI NOR flash access)
    esp_blockdev_handle_t wl_dev;           //Wear-Levelling (middleware BDL)
} bdl_stack_t;

/* Release the BDL handles top-down and forget them, tolerating a partially created stack.
 * Returns the first release error and still attempts every remaining handle. */
static esp_err_t bdl_stack_release_handles(bdl_stack_t *stack)
{
    esp_err_t ret = ESP_OK;

    if (stack->wl_dev != NULL) {
        esp_err_t err = stack->wl_dev->ops->release(stack->wl_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    if (stack->partition_dev != NULL) {
        esp_err_t err = stack->partition_dev->ops->release(stack->partition_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    *stack = (bdl_stack_t) {};
    return ret;
}

/* Create the stack bottom-up, from the raw partition to the mounted FAT volume */
static esp_err_t bdl_stack_create(bdl_stack_t *stack)
{
    esp_err_t ret = ESP_OK;
    *stack = (bdl_stack_t) {};

    //1. the 'storage' partition in the SPI NOR flash address space
    ret = esp_partition_get_blockdev(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT,
                                     "storage", &stack->partition_dev);
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to get the partition BDL");
    log_geometry("Partition BDL", stack->partition_dev);

    //2. the wear-levelling layer (middleware BDL)
    ret = wl_get_blockdev(stack->partition_dev, &stack->wl_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the wear-levelling BDL");
    log_geometry("WL BDL", stack->wl_dev);

    //3. the FatFS instance (sector and cluster size are derived from the geometry of the BDL device below)
    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = 4,
    };
    ret = esp_vfs_fat_bdl_mount(BASE_PATH, stack->wl_dev, &mount_config);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to mount the FAT volume");
    ESP_LOGI(TAG, "FAT volume mounted at %s", BASE_PATH);

    //4. the stack is complete, the rest of the code follows the standard file API - VFS - FatFS path
    return ESP_OK;

    //the FAT volume is never mounted at this point, only the BDL handles need to go
unwind:
    (void)bdl_stack_release_handles(stack);

    return ret;
}

/* Destroy the stack top-down, mirroring bdl_stack_create().
 * Returns the first error. A failed unmount still releases the BDL handles. */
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

/* Read the file back and compare it with what was written */
static esp_err_t file_verify(void)
{
    struct stat st = {};
    ESP_RETURN_ON_FALSE(stat(FILE_PATH, &st) == 0, ESP_FAIL, TAG, "%s is missing", FILE_PATH);

    ESP_LOGI(TAG, "Reading %s (%ld B)", FILE_PATH, (long)st.st_size);
    FILE *f = fopen(FILE_PATH, "r");
    ESP_RETURN_ON_FALSE(f != NULL, ESP_FAIL, TAG, "failed to open the file for reading");

    char line[64] = {};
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
