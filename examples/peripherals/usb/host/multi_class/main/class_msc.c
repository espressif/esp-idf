/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"
#include "class_driver_priv.h"

static const char *TAG = "multi_class";

app_slot_t s_msc[APP_MAX_DEVICES];
msc_host_vfs_handle_t s_msc_vfs[APP_MAX_DEVICES];

/**
 * @brief MSC driver callback
 *
 * Queue connect by address and disconnect by handle.
 * msc_host_install_device() runs later, on the application task.
 * It waits for control transfers and for SCSI transfers, so it
 * must not run in this callback.
 */
void msc_driver_event_cb(const msc_host_event_t *event, void *arg)
{
    (void)arg;

    app_message_t msg = {0};
    /*
    * Queue a connect by address. msc_host_install_device() runs later,
    * on the application task.
    */
    if (event->event == MSC_DEVICE_CONNECTED) {
        msg.id = APP_MSC_CONNECT;
        msg.data.connect.addr = event->device.address;
        xQueueSend(s_queue, &msg, 0);
        /*
        * Queue a disconnect by handle.
        */
    } else if (event->event == MSC_DEVICE_DISCONNECTED) {
        msg.id = APP_MSC_DISCONNECT;
        msg.data.handle.msc = event->device.handle;
        xQueueSend(s_queue, &msg, 0);
    }
}

/**
 * @brief Open an MSC device from the application task and mount FAT
 */
void open_msc(const app_message_t *msg)
{
    /*
    * Install the MSC device on this task. msc_host_install_device()
    * waits for control transfers and for SCSI transfers.
    */
    int slot = take_free_slot(s_msc, APP_MAX_DEVICES);
    if (slot < 0) {
        ESP_LOGI(TAG, "MSC already mounted, skipping addr=%u", msg->data.connect.addr);
        return;
    }

    msc_host_device_handle_t handle = NULL;
    esp_err_t err = msc_host_install_device(msg->data.connect.addr, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open MSC device addr=%u: %s",
                 msg->data.connect.addr, esp_err_to_name(err));
        return;
    }

    /*
    * Mount FAT. The MSC example uses this config, and a failed mount
    * is not formatted.
    */
    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 3,
        .allocation_unit_size = 8192,
    };
    char mount_path[16];
    snprintf(mount_path, sizeof(mount_path), APP_MSC_MNT_PATH "%d", slot);

    msc_host_vfs_handle_t vfs_handle = NULL;
    err = msc_host_vfs_register(handle, mount_path, &mount_config, &vfs_handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to mount MSC device addr=%u: %s",
                 msg->data.connect.addr, esp_err_to_name(err));
        esp_err_t close_err = msc_host_uninstall_device(handle);
        if (close_err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to close MSC device after mount failure: %s",
                     esp_err_to_name(close_err));
        }
        return;
    }

    s_msc[slot].in_use = true;
    s_msc[slot].handle.msc = handle;
    s_msc_vfs[slot] = vfs_handle;
    ESP_LOGI(TAG, "MSC mounted: addr=%u path=%s", msg->data.connect.addr, mount_path);
}

/**
 * @brief Unmount one MSC device, uninstall it, and clear the slot
 */
void close_msc(msc_host_device_handle_t handle)
{
    /*
    * Unmount the matching drive, uninstall the device, and clear that slot.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        if (!s_msc[i].in_use || s_msc[i].handle.msc != handle) {
            continue;
        }
        esp_err_t err = msc_host_vfs_unregister(s_msc_vfs[i]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to unmount MSC device: %s", esp_err_to_name(err));
        }
        s_msc_vfs[i] = NULL;
        err = msc_host_uninstall_device(handle);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to close MSC device: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "MSC closed");
        }
        s_msc[i].in_use = false;
        s_msc[i].handle.msc = NULL;
        return;
    }
}
