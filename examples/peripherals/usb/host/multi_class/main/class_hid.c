/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "usb/hid_host.h"
#include "usb/hid_usage_keyboard.h"
#include "class_driver_priv.h"

static const char *TAG = "multi_class";

app_slot_t s_hid[APP_MAX_DEVICES];

/**
 * @brief HID interface callback
 */
static void hid_interface_event_cb(hid_host_device_handle_t hid_device_handle,
                                   const hid_host_interface_event_t event,
                                   void *arg)
{
    (void)arg;

    /*
    * Queue a disconnect.
    */
    if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
        app_message_t msg = {
            .id = APP_HID_DISCONNECT,
            .data.handle.hid = hid_device_handle,
        };
        xQueueSend(s_queue, &msg, 0);
        /*
        * Copy the report and queue it. The HID example copies into a
        * 64-byte buffer. The driver submits that IN transfer again after
        * this callback returns.
        */
    } else if (event == HID_HOST_INTERFACE_EVENT_INPUT_REPORT) {
        app_message_t msg = {
            .id = APP_HID_REPORT,
        };
        size_t length = 0;
        esp_err_t err = hid_host_device_get_raw_input_report_data(hid_device_handle,
                                                                  msg.data.report.data,
                                                                  sizeof(msg.data.report.data),
                                                                  &length);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to copy HID report: %s", esp_err_to_name(err));
            return;
        }
        msg.data.report.length = (uint8_t)length;
        xQueueSend(s_queue, &msg, 0);
        /*
        * A transfer error is only logged.
        */
    } else if (event == HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR) {
        ESP_LOGW(TAG, "HID transfer error");
    }
}

/**
 * @brief HID driver callback
 *
 * Queue a connect. hid_host_device_open() runs later, on the application task.
 */
void hid_driver_event_cb(hid_host_device_handle_t hid_device_handle,
                         const hid_host_driver_event_t event,
                         void *arg)
{
    (void)arg;

    /*
    * Ignore any driver event other than a connect.
    */
    if (event != HID_HOST_DRIVER_EVENT_CONNECTED) {
        ESP_LOGW(TAG, "Unhandled HID driver event: %d", (int)event);
        return;
    }

    /*
    * Queue the connect. hid_host_device_open() runs later, on the
    * application task.
    */
    app_message_t msg = {
        .id = APP_HID_CONNECT,
        .data.handle.hid = hid_device_handle,
    };
    xQueueSend(s_queue, &msg, 0);
}

/**
 * @brief Open one HID interface and keep its handle
 */
void open_hid(const app_message_t *msg)
{
    /*
    * Read the interface before taking a slot. Only a boot keyboard is
    * opened. Any other HID interface stays unclaimed.
    */
    hid_host_dev_params_t params;
    esp_err_t err = hid_host_device_get_params(msg->data.handle.hid, &params);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to query HID device parameters: %s", esp_err_to_name(err));
        return;
    }
    if (params.sub_class != HID_SUBCLASS_BOOT_INTERFACE ||
            params.proto != HID_PROTOCOL_KEYBOARD) {
        ESP_LOGI(TAG, "HID skipped: addr=%u iface=%u proto=%u sub_class=%u",
                 params.addr, params.iface_num, params.proto, params.sub_class);
        return;
    }

    /*
    * Take a free slot and open the interface.
    */
    int slot = take_free_slot(s_hid, APP_MAX_DEVICES);
    if (slot < 0) {
        ESP_LOGI(TAG, "HID already open, skipping addr=%u iface=%u",
                 params.addr, params.iface_num);
        return;
    }

    const hid_host_device_config_t device_config = {
        .callback = hid_interface_event_cb,
    };
    err = hid_host_device_open(msg->data.handle.hid, &device_config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open HID device addr=%u iface=%u: %s",
                 params.addr, params.iface_num, esp_err_to_name(err));
        return;
    }

    s_hid[slot].in_use = true;
    s_hid[slot].handle.hid = msg->data.handle.hid;

    /*
    * Set the boot protocol, idle 0, then start.
    * hid_host_device_event() in the HID example makes those three
    * calls for a boot keyboard.
    */
    err = hid_class_request_set_protocol(msg->data.handle.hid, HID_REPORT_PROTOCOL_BOOT);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set HID boot protocol: %s", esp_err_to_name(err));
    }
    err = hid_class_request_set_idle(msg->data.handle.hid, 0, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set HID idle: %s", esp_err_to_name(err));
    }
    err = hid_host_device_start(msg->data.handle.hid);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to start HID device: %s", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "HID opened: addr=%u iface=%u proto=%u sub_class=%u",
             params.addr, params.iface_num, params.proto, params.sub_class);
}

/**
 * @brief Call hid_host_device_close() once and clear the slot
 */
void close_hid(hid_host_device_handle_t handle)
{
    /*
    * Close the matching interface once and clear that slot.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        if (!s_hid[i].in_use || s_hid[i].handle.hid != handle) {
            continue;
        }
        esp_err_t err = hid_host_device_close(handle);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to close HID device: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "HID closed");
        }
        s_hid[i].in_use = false;
        s_hid[i].handle.hid = NULL;
        return;
    }
}

/**
 * @brief Scancode to ascii table, copied from the HID example
 */
static const uint8_t keycode2ascii[57][2] = {
    {0, 0}, /* HID_KEY_NO_PRESS        */
    {0, 0}, /* HID_KEY_ROLLOVER        */
    {0, 0}, /* HID_KEY_POST_FAIL       */
    {0, 0}, /* HID_KEY_ERROR_UNDEFINED */
    {'a', 'A'}, /* HID_KEY_A               */
    {'b', 'B'}, /* HID_KEY_B               */
    {'c', 'C'}, /* HID_KEY_C               */
    {'d', 'D'}, /* HID_KEY_D               */
    {'e', 'E'}, /* HID_KEY_E               */
    {'f', 'F'}, /* HID_KEY_F               */
    {'g', 'G'}, /* HID_KEY_G               */
    {'h', 'H'}, /* HID_KEY_H               */
    {'i', 'I'}, /* HID_KEY_I               */
    {'j', 'J'}, /* HID_KEY_J               */
    {'k', 'K'}, /* HID_KEY_K               */
    {'l', 'L'}, /* HID_KEY_L               */
    {'m', 'M'}, /* HID_KEY_M               */
    {'n', 'N'}, /* HID_KEY_N               */
    {'o', 'O'}, /* HID_KEY_O               */
    {'p', 'P'}, /* HID_KEY_P               */
    {'q', 'Q'}, /* HID_KEY_Q               */
    {'r', 'R'}, /* HID_KEY_R               */
    {'s', 'S'}, /* HID_KEY_S               */
    {'t', 'T'}, /* HID_KEY_T               */
    {'u', 'U'}, /* HID_KEY_U               */
    {'v', 'V'}, /* HID_KEY_V               */
    {'w', 'W'}, /* HID_KEY_W               */
    {'x', 'X'}, /* HID_KEY_X               */
    {'y', 'Y'}, /* HID_KEY_Y               */
    {'z', 'Z'}, /* HID_KEY_Z               */
    {'1', '!'}, /* HID_KEY_1               */
    {'2', '@'}, /* HID_KEY_2               */
    {'3', '#'}, /* HID_KEY_3               */
    {'4', '$'}, /* HID_KEY_4               */
    {'5', '%'}, /* HID_KEY_5               */
    {'6', '^'}, /* HID_KEY_6               */
    {'7', '&'}, /* HID_KEY_7               */
    {'8', '*'}, /* HID_KEY_8               */
    {'9', '('}, /* HID_KEY_9               */
    {'0', ')'}, /* HID_KEY_0               */
    {'\r', '\r'}, /* HID_KEY_ENTER           */
    {0, 0}, /* HID_KEY_ESC             */
    {'\b', 0}, /* HID_KEY_DEL             */
    {0, 0}, /* HID_KEY_TAB             */
    {' ', ' '}, /* HID_KEY_SPACE           */
    {'-', '_'}, /* HID_KEY_MINUS           */
    {'=', '+'}, /* HID_KEY_EQUAL           */
    {'[', '{'}, /* HID_KEY_OPEN_BRACKET    */
    {']', '}'}, /* HID_KEY_CLOSE_BRACKET   */
    {'\\', '|'}, /* HID_KEY_BACK_SLASH      */
    {'\\', '|'}, /* HID_KEY_SHARP           */
    {';', ':'}, /* HID_KEY_COLON           */
    {'\'', '"'}, /* HID_KEY_QUOTE           */
    {'`', '~'}, /* HID_KEY_TILDE           */
    {',', '<'}, /* HID_KEY_LESS            */
    {'.', '>'}, /* HID_KEY_GREATER         */
    {'/', '?'} /* HID_KEY_SLASH           */
};

/**
 * @brief True when left or right shift is held
 */
static bool hid_keyboard_is_modifier_shift(uint8_t modifier)
{
    /*
    * True when the left or right shift bit is set.
    */
    if (((modifier & HID_LEFT_SHIFT) == HID_LEFT_SHIFT) ||
            ((modifier & HID_RIGHT_SHIFT) == HID_RIGHT_SHIFT)) {
        return true;
    }
    return false;
}

/**
 * @brief Convert one boot-keyboard scancode with keycode2ascii
 */
static bool hid_keyboard_get_char(uint8_t modifier, uint8_t key_code, unsigned char *key_char)
{
    /*
    * Map a key from HID_KEY_A through HID_KEY_SLASH. Shift selects
    * the second column.
    */
    uint8_t mod = hid_keyboard_is_modifier_shift(modifier) ? 1 : 0;

    if ((key_code >= HID_KEY_A) && (key_code <= HID_KEY_SLASH)) {
        *key_char = keycode2ascii[key_code][mod];
        return true;
    }
    return false;
}

/**
 * @brief True when key is one of the slots in src
 */
static bool key_found(const uint8_t *src, uint8_t key, unsigned int length)
{
    /*
    * True when key is already in src.
    */
    for (unsigned int i = 0; i < length; i++) {
        if (src[i] == key) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Decode one copied boot-keyboard report
 */
void hid_host_keyboard_report_callback(const uint8_t *data, int length)
{
    const hid_keyboard_input_report_boot_t *kb_report = (const hid_keyboard_input_report_boot_t *)data;
    static uint8_t prev_keys[HID_KEYBOARD_KEY_MAX] = {0};

    /*
    * Ignore a report shorter than a boot keyboard report.
    */
    if (length < (int)sizeof(hid_keyboard_input_report_boot_t)) {
        return;
    }

    /*
    * A key is new when it is in this report and was absent from the
    * previous one, as hid_host_keyboard_report_callback() does in the
    * HID example. The character is written here.
    */
    for (int i = 0; i < HID_KEYBOARD_KEY_MAX; i++) {
        if (kb_report->key[i] > HID_KEY_ERROR_UNDEFINED &&
                !key_found(prev_keys, kb_report->key[i], HID_KEYBOARD_KEY_MAX)) {
            unsigned char key_char = 0;
            if (hid_keyboard_get_char(kb_report->modifier.val, kb_report->key[i], &key_char)) {
                write_key_char(key_char);
            }
        }
    }

    /*
    * Keep this report for the next comparison.
    */
    memcpy(prev_keys, kb_report->key, HID_KEYBOARD_KEY_MAX);
}
