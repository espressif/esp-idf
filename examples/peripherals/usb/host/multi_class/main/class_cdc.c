/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "usb/cdc_acm_host.h"
#include "usb/vcp_ftdi.h"
#include "usb/usb_helpers.h"
#include "usb/usb_host.h"
#include "class_driver_priv.h"

static const char *TAG = "multi_class";

app_slot_t s_cdc[APP_MAX_DEVICES];
static char s_cdc_line[APP_MAX_DEVICES][APP_CDC_LINE_MAX];
static uint8_t s_cdc_line_len[APP_MAX_DEVICES];

/**
 * @brief CDC device callback. Queue a disconnect.
 */
static void cdc_device_event_cb(const cdc_acm_host_dev_event_data_t *event, void *user_ctx)
{
    (void)user_ctx;

    /*
    * Ignore any event other than a disconnect.
    */
    if (event->type != CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        return;
    }

    /*
    * Queue the disconnect handle.
    */
    app_message_t msg = {
        .id = APP_CDC_DISCONNECT,
        .data.handle.cdc = event->data.cdc_hdl,
    };
    xQueueSend(s_queue, &msg, 0);
}

/**
 * @brief CDC RX callback
 */
static bool cdc_rx_cb(const uint8_t *data, size_t data_len, void *arg)
{
    /*
    * Append bytes until CR or LF, then queue that line. The command
    * runs later on the application task. ftdi_rx() passes this
    * callback the bytes after the first two when the transfer is
    * longer than 2 bytes.
    */
    int slot = (int)(intptr_t)arg;
    if (slot < 0 || slot >= APP_MAX_DEVICES) {
        return true;
    }

    for (size_t i = 0; i < data_len; i++) {
        char ch = (char)data[i];
        if (ch == '\r' || ch == '\n') {
            app_message_t msg = {
                .id = APP_CDC_LINE,
            };
            if (s_cdc_line_len[slot] == 0) {
                continue;
            }
            msg.data.line.slot = (uint8_t)slot;
            msg.data.line.length = s_cdc_line_len[slot];
            memcpy(msg.data.line.text, s_cdc_line[slot], s_cdc_line_len[slot]);
            msg.data.line.text[s_cdc_line_len[slot]] = '\0';
            s_cdc_line_len[slot] = 0;
            xQueueSend(s_queue, &msg, 0);
            continue;
        }
        if (s_cdc_line_len[slot] + 1 >= APP_CDC_LINE_MAX) {
            s_cdc_line_len[slot] = 0;
            ESP_LOGW(TAG, "CDC line too long");
            continue;
        }
        s_cdc_line[slot][s_cdc_line_len[slot]++] = ch;
    }
    /*
    * Return true. cdc_acm_data_callback_t defines that as processed
    * data, so the RX buffer can be flushed. handle_rx() in the CDC
    * example returns true.
    */
    return true;
}

/**
 * @brief Return whether this interface is CDC-compliant
 */
static bool cdc_interface_is_compliant(const usb_device_desc_t *device_desc,
                                       const usb_config_desc_t *config_desc,
                                       uint8_t interface_num)
{
    /*
    * A missing interface descriptor returns false before the
    * association is examined.
    */
    const usb_intf_desc_t *intf_desc = usb_parse_interface_descriptor(config_desc, interface_num, 0, NULL);
    if (intf_desc == NULL) {
        return false;
    }

    /*
    * Communications Class on a per-interface or Communications device,
    * or the first interface of a two-interface Communications
    * association. cdc_parse_is_cdc_compliant() uses these checks.
    */
    if ((device_desc->bDeviceClass == USB_CLASS_PER_INTERFACE ||
            device_desc->bDeviceClass == USB_CLASS_COMM) &&
            intf_desc->bInterfaceClass == USB_CLASS_COMM) {
        return true;
    }

    if (((device_desc->bDeviceClass == USB_CLASS_MISC) &&
            (device_desc->bDeviceSubClass == USB_SUBCLASS_COMMON) &&
            (device_desc->bDeviceProtocol == USB_DEVICE_PROTOCOL_IAD)) ||
            ((device_desc->bDeviceClass == USB_CLASS_PER_INTERFACE) &&
             (device_desc->bDeviceSubClass == USB_SUBCLASS_NULL) &&
             (device_desc->bDeviceProtocol == USB_PROTOCOL_NULL))) {
        int desc_offset = 0;
        const usb_standard_desc_t *desc = (const usb_standard_desc_t *)config_desc;
        while ((desc = usb_parse_next_descriptor_of_type(desc, config_desc->wTotalLength,
                                                         USB_B_DESCRIPTOR_TYPE_INTERFACE_ASSOCIATION,
                                                         &desc_offset)) != NULL) {
            const usb_iad_desc_t *iad_desc = (const usb_iad_desc_t *)desc;
            if ((iad_desc->bFirstInterface == interface_num) &&
                    (iad_desc->bInterfaceCount == 2) &&
                    (iad_desc->bFunctionClass == USB_CLASS_COMM)) {
                return true;
            }
        }
    }

    return false;
}

/**
 * @brief Find the first CDC-compliant interface in an enumerated device
 */
static int cdc_compliant_interface(usb_device_handle_t usb_dev, uint8_t *dev_addr)
{
    /*
    * Read the device info and both descriptors. Any failure returns -1.
    */
    usb_device_info_t info;
    const usb_device_desc_t *device_desc;
    const usb_config_desc_t *config_desc;
    if (usb_host_device_info(usb_dev, &info) != ESP_OK ||
            usb_host_get_device_descriptor(usb_dev, &device_desc) != ESP_OK ||
            usb_host_get_active_config_descriptor(usb_dev, &config_desc) != ESP_OK) {
        return -1;
    }

    /*
    * Walk alternate setting 0 and return the first interface that
    * cdc_interface_is_compliant() accepts.
    */
    int desc_offset = 0;
    const usb_standard_desc_t *desc = (const usb_standard_desc_t *)config_desc;
    while ((desc = usb_parse_next_descriptor_of_type(desc, config_desc->wTotalLength,
                                                     USB_B_DESCRIPTOR_TYPE_INTERFACE,
                                                     &desc_offset)) != NULL) {
        const usb_intf_desc_t *intf_desc = (const usb_intf_desc_t *)desc;
        if (intf_desc->bAlternateSetting != 0) {
            continue;
        }
        if (cdc_interface_is_compliant(device_desc, config_desc, intf_desc->bInterfaceNumber)) {
            *dev_addr = info.dev_addr;
            return intf_desc->bInterfaceNumber;
        }
    }
    return -1;
}

/**
 * @brief Log every interface class this example does not open
 *
 * HID, mass storage, and hub stay quiet. Each other class on the
 * device logs once. A device with no handled class and no other
 * interface logs its device class.
 */
static void log_unhandled_device(usb_device_handle_t usb_dev, const usb_device_desc_t *device_desc)
{
    const usb_config_desc_t *config_desc;
    if (usb_host_get_active_config_descriptor(usb_dev, &config_desc) != ESP_OK) {
        ESP_LOGW(TAG, "Unsupported USB class 0x%02x vid=0x%04x pid=0x%04x",
                 device_desc->bDeviceClass, device_desc->idVendor, device_desc->idProduct);
        return;
    }

    /*
    * Walk alternate setting 0. One warning per class that is not
    * HID, mass storage, hub, or CDC data.
    */
    uint8_t logged[8];
    int logged_count = 0;
    bool handled = false;
    int desc_offset = 0;
    const usb_standard_desc_t *desc = (const usb_standard_desc_t *)config_desc;
    while ((desc = usb_parse_next_descriptor_of_type(desc, config_desc->wTotalLength,
                                                     USB_B_DESCRIPTOR_TYPE_INTERFACE,
                                                     &desc_offset)) != NULL) {
        const usb_intf_desc_t *intf_desc = (const usb_intf_desc_t *)desc;
        uint8_t iface_class = intf_desc->bInterfaceClass;
        bool seen = false;
        if (intf_desc->bAlternateSetting != 0) {
            continue;
        }
        if (iface_class == USB_CLASS_HID ||
                iface_class == USB_CLASS_MASS_STORAGE ||
                iface_class == USB_CLASS_HUB) {
            handled = true;
            continue;
        }
        if (iface_class == USB_CLASS_CDC_DATA) {
            continue;
        }
        for (int i = 0; i < logged_count; i++) {
            if (logged[i] == iface_class) {
                seen = true;
                break;
            }
        }
        if (seen || logged_count >= (int)(sizeof(logged) / sizeof(logged[0]))) {
            continue;
        }
        logged[logged_count++] = iface_class;
        ESP_LOGW(TAG, "Unsupported USB class 0x%02x vid=0x%04x pid=0x%04x",
                 iface_class, device_desc->idVendor, device_desc->idProduct);
    }

    if (logged_count == 0 && !handled) {
        ESP_LOGW(TAG, "Unsupported USB class 0x%02x vid=0x%04x pid=0x%04x",
                 device_desc->bDeviceClass, device_desc->idVendor, device_desc->idProduct);
    }
}

/**
 * @brief CDC new-device callback
 */
void cdc_new_dev_cb(usb_device_handle_t usb_dev)
{
    /*
    * Read VID and PID, as new_dev_cb() does in the CDC example.
    * The host closes this device handle when the callback returns.
    */
    const usb_device_desc_t *device_desc;
    if (usb_host_get_device_descriptor(usb_dev, &device_desc) != ESP_OK) {
        ESP_LOGW(TAG, "usb_host_get_device_descriptor failed");
        return;
    }

    /*
    * Look for a CDC-compliant interface. When that search returns -1,
    * FTDI_VID uses interface 0. Any other VID logs each interface
    * class this example does not open.
    */
    uint8_t dev_addr = 0;
    int interface_num = cdc_compliant_interface(usb_dev, &dev_addr);
    if (interface_num < 0) {
        if (device_desc->idVendor != FTDI_VID) {
            log_unhandled_device(usb_dev, device_desc);
            return;
        }
        usb_device_info_t info;
        if (usb_host_device_info(usb_dev, &info) != ESP_OK) {
            return;
        }
        dev_addr = info.dev_addr;
        interface_num = 0;
    }

    /*
    * Queue the address, interface, VID, and PID.
    */
    app_message_t msg = {
        .id = APP_CDC_CONNECT,
        .data.connect = {
            .addr = dev_addr,
            .iface_num = (uint8_t)interface_num,
            .vid = device_desc->idVendor,
            .pid = device_desc->idProduct,
        },
    };
    xQueueSend(s_queue, &msg, 0);
}

/**
 * @brief Open one CDC-ACM interface, or FTDI_VID through ftdi_vcp_open()
 */
void open_cdc(const app_message_t *msg)
{
    /*
    * Take a free slot.
    */
    int slot = take_free_slot(s_cdc, APP_MAX_DEVICES);
    if (slot < 0) {
        ESP_LOGI(TAG, "CDC already open, skipping addr=%u", msg->data.connect.addr);
        return;
    }

    cdc_acm_dev_hdl_t handle = NULL;
    esp_err_t err;
    /*
    * FTDI_VID uses ftdi_vcp_open() with in_buffer_size 0, as
    * example_cdc_open() does. Any other VID uses cdc_acm_host_open().
    */
    if (msg->data.connect.vid == FTDI_VID) {
        const cdc_acm_host_device_config_t dev_config = {
            .connection_timeout_ms = 0,
            .out_buffer_size = 512,
            .in_buffer_size = 0,
            .event_cb = cdc_device_event_cb,
            .data_cb = cdc_rx_cb,
            .user_arg = (void *)(intptr_t)slot,
        };
        err = ftdi_vcp_open(msg->data.connect.pid, 0, &dev_config, &handle);
    } else {
        const cdc_acm_host_open_config_t open_config = {
            .vid = CDC_HOST_ANY_VID,
            .pid = CDC_HOST_ANY_PID,
            .interface_idx = msg->data.connect.iface_num,
            .dev_addr = msg->data.connect.addr,
            .connection_timeout_ms = 1000,
            .out_buffer_size = 512,
            .in_buffer_size = 512,
            .event_cb = cdc_device_event_cb,
            .data_cb = cdc_rx_cb,
            .user_arg = (void *)(intptr_t)slot,
        };
        err = cdc_acm_host_open(&open_config, &handle);
    }
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGD(TAG, "Address %u is not a CDC-ACM device", msg->data.connect.addr);
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open CDC device addr=%u: %s",
                 msg->data.connect.addr, esp_err_to_name(err));
        return;
    }

    /*
    * Keep the handle and send the terminal banner.
    */
    s_cdc_line_len[slot] = 0;
    s_cdc[slot].in_use = true;
    s_cdc[slot].handle.cdc = handle;
    ESP_LOGI(TAG, "CDC opened: addr=%u vid=0x%04x", msg->data.connect.addr, msg->data.connect.vid);
    cdc_tx(handle, "multi_class example connected. Type help.\n");
}

/**
 * @brief Call cdc_acm_host_close() once and clear the slot
 */
void close_cdc(cdc_acm_dev_hdl_t handle)
{
    /*
    * Close the matching handle once and clear that slot.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        if (!s_cdc[i].in_use || s_cdc[i].handle.cdc != handle) {
            continue;
        }
        esp_err_t err = cdc_acm_host_close(handle);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to close CDC device: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "CDC closed");
        }
        s_cdc[i].in_use = false;
        s_cdc[i].handle.cdc = NULL;
        s_cdc_line_len[i] = 0;
        return;
    }
}

/**
 * @brief Send one line on an open CDC handle
 */
void cdc_tx(cdc_acm_dev_hdl_t handle, const char *text)
{
    /*
    * Send the text and log a failed transfer.
    */
    esp_err_t err = cdc_acm_host_data_tx_blocking(handle, (const uint8_t *)text, strlen(text),
                                                  APP_CDC_TX_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to send CDC line: %s", esp_err_to_name(err));
    }
}

/**
 * @brief Send one sentence to the first open CDC handle
 */
void cdc_tx_first(const char *line)
{
    /*
    * Send the sentence, with a newline, on the first open CDC handle.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        char tx[80];
        if (!s_cdc[i].in_use) {
            continue;
        }
        snprintf(tx, sizeof(tx), "%s\n", line);
        cdc_tx(s_cdc[i].handle.cdc, tx);
        return;
    }
}
