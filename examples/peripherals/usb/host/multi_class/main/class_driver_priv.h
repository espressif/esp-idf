/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "usb/cdc_acm_host.h"
#include "usb/hid_host.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"
#include "usb/usb_host.h"

/**
 * @brief Queue depth and open-device slots
 *
 * The HID, MSC, and CDC examples queue a connect from the driver
 * callback and open the device on the task that reads that queue.
 * This file does the same. A keyboard report is copied into the
 * queued message. hid_host_interface_callback() in the HID example
 * copies a report into a 64-byte buffer. One keyboard, one drive,
 * and one CDC terminal stay open. A second device of that class
 * is left unopened.
 */
#define APP_QUEUE_LEN           16
#define APP_MAX_DEVICES         1
#define APP_HID_REPORT_MAX      64
#define APP_MSC_MNT_PATH        "/usb"
#define APP_KBD_FILE            "/keyboard.txt"
#define APP_CDC_TX_TIMEOUT_MS   1000
#define APP_CDC_LINE_MAX        32
#define APP_LOG_KEYBOARD_CHAR   1
#define CLASS_EVENT_POLL_MS     50
#define USB_SUBCLASS_NULL       0x00
#define USB_SUBCLASS_COMMON     0x02
#define USB_PROTOCOL_NULL       0x00
#define USB_DEVICE_PROTOCOL_IAD 0x01

/**
 * @brief Events the application task reads from the queue
 */
typedef enum {
    APP_QUIT = 0,           /**< BOOT button asked the example to quit */
    APP_HID_CONNECT,        /**< HID interface connected */
    APP_HID_DISCONNECT,     /**< HID interface disconnected */
    APP_MSC_CONNECT,        /**< MSC device connected */
    APP_MSC_DISCONNECT,     /**< MSC device disconnected */
    APP_CDC_CONNECT,        /**< CDC-compliant device or FTDI_VID connected */
    APP_CDC_DISCONNECT,     /**< CDC device disconnected */
    APP_CDC_LINE,           /**< One command line copied from the CDC RX callback */
    APP_HID_REPORT,         /**< Keyboard report copied in the HID callback */
} app_event_id_t;

/**
 * @brief One open handle. Each message or slot uses only one class at a time.
 */
typedef union {
    hid_host_device_handle_t hid;   /**< HID interface */
    msc_host_device_handle_t msc;   /**< MSC device */
    cdc_acm_dev_hdl_t cdc;          /**< CDC device */
} app_handle_t;

/**
 * @brief Connect-time data for a device that is not open yet
 */
typedef struct {
    uint8_t addr;       /**< USB device address */
    uint8_t iface_num;  /**< Interface number */
    uint16_t vid;       /**< Vendor ID. APP_MSC_CONNECT leaves this 0 */
    uint16_t pid;       /**< Product ID. APP_MSC_CONNECT leaves this 0 */
} app_connect_info_t;

/**
 * @brief One queued connect, disconnect, report, or quit
 *
 * APP_HID_CONNECT carries the HID driver handle. APP_MSC_CONNECT
 * carries the device address and leaves VID and PID at 0.
 * APP_CDC_CONNECT carries the address, interface, VID, and PID.
 * A disconnect carries the handle the callback received. A keyboard
 * report carries the bytes copied in the callback.
 * Store them in a union so queue items stay compact.
 */
typedef struct {
    app_event_id_t id;                          /**< Event kind */
    union {
        app_connect_info_t connect;             /**< APP_MSC_CONNECT and APP_CDC_CONNECT */
        app_handle_t handle;                    /**< APP_HID_CONNECT and a disconnect */
        struct {
            uint8_t data[APP_HID_REPORT_MAX];   /**< Copied report bytes */
            uint8_t length;                     /**< Number of copied bytes */
        } report;                               /**< Payload for APP_HID_REPORT */
        struct {
            uint8_t slot;                       /**< CDC slot that received the line */
            uint8_t length;                     /**< Number of characters, without the NUL */
            char text[APP_CDC_LINE_MAX];        /**< Command text, NUL terminated */
        } line;                                 /**< Payload for APP_CDC_LINE */
    } data;                                     /**< Payload selected by id */
} app_message_t;

/**
 * @brief One open-device slot
 *
 * Each class keeps its own array, but each slot stores only one handle,
 * so a shared union-backed layout is enough.
 */
typedef struct {
    bool in_use;            /**< Slot holds an open device */
    app_handle_t handle;    /**< Open device stored in this slot */
} app_slot_t;

extern QueueHandle_t s_queue;
extern app_slot_t s_hid[APP_MAX_DEVICES];
extern app_slot_t s_msc[APP_MAX_DEVICES];
extern msc_host_vfs_handle_t s_msc_vfs[APP_MAX_DEVICES];
extern app_slot_t s_cdc[APP_MAX_DEVICES];

int take_free_slot(app_slot_t *slots, int count);
void hid_driver_event_cb(hid_host_device_handle_t hid_device_handle,
                         const hid_host_driver_event_t event,
                         void *arg);
void msc_driver_event_cb(const msc_host_event_t *event, void *arg);
void cdc_new_dev_cb(usb_device_handle_t usb_dev);
void open_hid(const app_message_t *msg);
void close_hid(hid_host_device_handle_t handle);
void open_msc(const app_message_t *msg);
void close_msc(msc_host_device_handle_t handle);
void open_cdc(const app_message_t *msg);
void close_cdc(cdc_acm_dev_hdl_t handle);
void cdc_tx(cdc_acm_dev_hdl_t handle, const char *text);
void cdc_tx_first(const char *line);
void write_key_char(unsigned char key_char);
void hid_host_keyboard_report_callback(const uint8_t *data, int length);
void register_cdc_commands(void);
void free_cdc_command_args(void);
void run_cdc_line(const app_message_t *msg);
