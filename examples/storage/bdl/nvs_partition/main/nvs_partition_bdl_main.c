/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

/*
 * BDL provider (partition) -> BDL consumer (NVS).
 * NVS already wear-levels. A journal would raise write_size above 1 byte,
 * which nvs_flash_init_partition_bdl() rejects.
 */

#include <stdio.h>
#include <inttypes.h>
#include <stdbool.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_blockdev.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_partition.h"

static const char *TAG = "example";

#define NVS_LABEL   "nvs"

static void log_geometry(const char *component_name, esp_blockdev_handle_t dev)
{
    ESP_LOGI(TAG, "%s: disk_size=%" PRIu64 " B, read=%u B, write=%u B, erase=%u B", component_name,
             dev->geometry.disk_size, (unsigned)dev->geometry.read_size,
             (unsigned)dev->geometry.write_size, (unsigned)dev->geometry.erase_size);
}

/* Handles this example owns. The BDL consumer is NVS, not a block-device handle. */
typedef struct {
    esp_blockdev_handle_t partition_dev; /* BDL provider: the 'nvs' partition */
} bdl_stack_t;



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

    if (stack->partition_dev != NULL) {
        esp_err_t err = stack->partition_dev->ops->release(stack->partition_dev);
        if (ret == ESP_OK) {
            ret = err;
        }
    }
    *stack = (bdl_stack_t) {};
    return ret;
}

/* Create the stack bottom-up. On failure, release whatever was already created. */
static esp_err_t bdl_stack_create(bdl_stack_t *stack)
{
    esp_err_t ret = ESP_OK;
    *stack = (bdl_stack_t) {};

    ret = esp_partition_get_blockdev(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS,
                                     NVS_LABEL, &stack->partition_dev);
    ESP_RETURN_ON_ERROR(ret, TAG, "failed to get the partition BDL");
    log_geometry("Partition BDL", stack->partition_dev);

    ret = init_nvs(stack->partition_dev);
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
