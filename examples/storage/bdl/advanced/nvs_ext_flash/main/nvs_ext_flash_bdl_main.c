/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * External NOR -> generic partition -> NVS.
 * No wear levelling and no journal: NVS needs write_size == 1,
 * and it wear-levels the slice itself.
 */

#include <stdio.h>
#include <inttypes.h>
#include <stdbool.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_blockdev.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_flash.h"
#include "esp_blockdev/generic_partition.h"
#include "example_ext_flash.h"

static const char *TAG = "example";

#define NVS_LABEL   "nvs_ext"

static void log_geometry(const char *component_name, esp_blockdev_handle_t dev)
{
    ESP_LOGI(TAG, "%s: disk_size=%" PRIu64 " B, read=%u B, write=%u B, erase=%u B", component_name,
             dev->geometry.disk_size, (unsigned)dev->geometry.read_size,
             (unsigned)dev->geometry.write_size, (unsigned)dev->geometry.erase_size);
}

/* Handles this example owns. The BDL consumer is NVS, not a block-device handle. */
typedef struct {
    esp_flash_t *chip;                 /* SPI NOR chip; not a BDL handle */
    esp_blockdev_handle_t flash_dev;   /* BDL provider: the whole chip */
    esp_blockdev_handle_t part_dev;    /* BDL middleware: the NVS slice */
} bdl_stack_t;


#define NVS_SLICE_SIZE  0x6000

/* A small erase-aligned slice. NVS needs read_size and write_size of 1. */
static esp_err_t take_nvs_slice(esp_blockdev_handle_t disk, esp_blockdev_handle_t *out)
{
    uint64_t erase = disk->geometry.erase_size;
    ESP_RETURN_ON_FALSE(erase > 0 && (NVS_SLICE_SIZE % erase) == 0, ESP_ERR_INVALID_SIZE, TAG,
                        "the NVS slice is not erase-aligned");
    ESP_RETURN_ON_FALSE(NVS_SLICE_SIZE <= disk->geometry.disk_size, ESP_ERR_INVALID_SIZE, TAG,
                        "the external flash is smaller than the NVS slice");
    ESP_LOGI(TAG, "Generic-partition slice: offset=0 size=%u", NVS_SLICE_SIZE);
    return esp_blockdev_generic_partition_get(disk, 0, NVS_SLICE_SIZE, out);
}

static esp_err_t erase_nvs_bdl(esp_blockdev_handle_t dev)
{
    ESP_RETURN_ON_FALSE(dev->ops != NULL && dev->ops->erase != NULL, ESP_ERR_NOT_SUPPORTED, TAG,
                        "the block device cannot erase");
    return dev->ops->erase(dev, 0, (size_t)dev->geometry.disk_size);
}

static esp_err_t init_nvs(esp_blockdev_handle_t dev)
{
    esp_err_t err = nvs_flash_init_partition_bdl(NVS_LABEL, dev);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs an erase (%s)", esp_err_to_name(err));
        (void)nvs_flash_deinit_partition(NVS_LABEL);
        ESP_RETURN_ON_ERROR(erase_nvs_bdl(dev), TAG, "failed to erase the NVS block device");
        err = nvs_flash_init_partition_bdl(NVS_LABEL, dev);
    }
    ESP_RETURN_ON_ERROR(err, TAG, "failed to initialize NVS");
    ESP_LOGI(TAG, "NVS initialized");
    return ESP_OK;
}

static esp_err_t nvs_write_and_read(void)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open_from_partition(NVS_LABEL, "storage", NVS_READWRITE, &handle),
                        TAG, "nvs_open_from_partition failed");

    int32_t counter = 1;
    esp_err_t err = nvs_set_i32(handle, "restart_counter", counter);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    ESP_RETURN_ON_ERROR(err, TAG, "failed to write restart_counter");
    ESP_LOGI(TAG, "Wrote restart_counter=%" PRId32, counter);

    ESP_RETURN_ON_ERROR(nvs_open_from_partition(NVS_LABEL, "storage", NVS_READONLY, &handle),
                        TAG, "nvs_open_from_partition failed");
    int32_t read_back = 0;
    err = nvs_get_i32(handle, "restart_counter", &read_back);
    nvs_close(handle);
    ESP_RETURN_ON_ERROR(err, TAG, "failed to read restart_counter");
    ESP_LOGI(TAG, "Read restart_counter=%" PRId32, read_back);
    ESP_RETURN_ON_FALSE(read_back == counter, ESP_FAIL, TAG, "the NVS value does not match");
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

    ret = take_nvs_slice(stack->flash_dev, &stack->part_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to get the generic-partition BDL");
    log_geometry("Generic-partition BDL", stack->part_dev);

    ret = init_nvs(stack->part_dev);
    ESP_GOTO_ON_ERROR(ret, unwind, TAG, "failed to initialize NVS");
    return ESP_OK;

unwind:
    (void)bdl_stack_release_handles(stack);
    return ret;
}

/* Deinitialize NVS, then release the handles. Return the first error. */
static esp_err_t bdl_stack_destroy(bdl_stack_t *stack)
{
    esp_err_t ret = nvs_flash_deinit_partition(NVS_LABEL);
    esp_err_t rel = bdl_stack_release_handles(stack);
    if (ret == ESP_OK) {
        ret = rel;
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to destroy the BDL stack");
    ESP_LOGI(TAG, "BDL stack destroyed");
    return ESP_OK;
}

void app_main(void)
{
    bdl_stack_t stack = {};

    ESP_ERROR_CHECK(bdl_stack_create(&stack));
    ESP_ERROR_CHECK(nvs_write_and_read());

    ESP_ERROR_CHECK(bdl_stack_destroy(&stack));
}
