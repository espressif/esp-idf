/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <assert.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_console.h"
#include "usb/cdc_acm_host.h"
#include "usb/hid_host.h"
#include "usb/msc_host.h"
#include "usb/usb_host.h"
#include "class_driver.h"
#include "class_driver_priv.h"

static const char *TAG = "multi_class";

QueueHandle_t s_queue;
static SemaphoreHandle_t s_class_done;
static volatile bool s_class_stop;

/**
 * @brief Return the index of the first free slot, or -1
 */
int take_free_slot(app_slot_t *slots, int count)
{
    /*
    * Return the first slot that is not in use, or -1.
    */
    for (int i = 0; i < count; i++) {
        if (!slots[i].in_use) {
            return i;
        }
    }
    return -1;
}

/**
 * @brief Return whether any HID, MSC, or CDC slot is still open
 */
static bool any_slot_in_use(void)
{
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        if (s_hid[i].in_use || s_msc[i].in_use || s_cdc[i].in_use) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Run one queued disconnect while tearing down
 */
static void handle_disconnect_event(const app_message_t *msg)
{
    switch (msg->id) {
    case APP_HID_DISCONNECT:
        close_hid(msg->data.handle.hid);
        break;
    case APP_MSC_DISCONNECT:
        close_msc(msg->data.handle.msc);
        break;
    case APP_CDC_DISCONNECT:
        close_cdc(msg->data.handle.cdc);
        break;
    default:
        break;
    }
}

/**
 * @brief Close open devices, power off the root port, and wait for disconnect
 */
static void close_all_devices(void)
{
    app_message_t msg;

    /*
    * Drain queued events so the queue has room for disconnect messages,
    * while still closing any device whose disconnect was already queued.
    */
    while (xQueueReceive(s_queue, &msg, 0) == pdTRUE) {
        handle_disconnect_event(&msg);
    }

    /*
    * Unmount MSC and close CDC while the root port is still powered.
    * HID has no public device-uninstall call; powering off the root
    * port triggers DEV_GONE, which removes every HID device and any
    * unclaimed interface, and queues APP_HID_DISCONNECT for the open
    * keyboard so close_hid() performs the second close.
    */
    for (int i = 0; i < APP_MAX_DEVICES; i++) {
        if (s_msc[i].in_use) {
            close_msc(s_msc[i].handle.msc);
        }
        if (s_cdc[i].in_use) {
            close_cdc(s_cdc[i].handle.cdc);
        }
    }

    /*
    * The host halts the HID endpoint while delivering DEV_GONE. The
    * disconnect path calls usb_host_endpoint_halt() again, and that
    * second call logs ESP_ERR_INVALID_STATE. The log is expected.
    */
    ESP_ERROR_CHECK(usb_host_lib_set_root_port_power(false));

    /*
    * Wait until every open slot has closed and the host library has
    * freed every USB device downstream of the root port.
    */
    while (true) {
        while (xQueueReceive(s_queue, &msg, 0) == pdTRUE) {
            handle_disconnect_event(&msg);
        }
        usb_host_lib_info_t lib_info;
        ESP_ERROR_CHECK(usb_host_lib_info(&lib_info));
        if (!any_slot_in_use() && lib_info.num_devices == 0) {
            break;
        }
        if (xQueueReceive(s_queue, &msg, pdMS_TO_TICKS(10)) == pdTRUE) {
            handle_disconnect_event(&msg);
        }
    }
}

/**
 * @brief Open, close, write a key, or run a terminal line
 */
static void handle_event(const app_message_t *msg)
{
    /*
    * Open, close, write a key, or run a terminal line.
    */
    switch (msg->id) {
    case APP_HID_CONNECT:
        open_hid(msg);
        break;
    case APP_HID_DISCONNECT:
        close_hid(msg->data.handle.hid);
        break;
    case APP_MSC_CONNECT:
        open_msc(msg);
        break;
    case APP_MSC_DISCONNECT:
        close_msc(msg->data.handle.msc);
        break;
    case APP_CDC_CONNECT:
        open_cdc(msg);
        break;
    case APP_CDC_DISCONNECT:
        close_cdc(msg->data.handle.cdc);
        break;
    case APP_CDC_LINE:
        run_cdc_line(msg);
        break;
    case APP_HID_REPORT:
        hid_host_keyboard_report_callback(msg->data.report.data, msg->data.report.length);
        break;
    default:
        break;
    }
}

/**
 * @brief Initialize the application queue, semaphore, and CDC console
 */
void class_driver_init(void)
{
    /*
    * Create the queue and the semaphore shared with the class task.
    */
    s_queue = xQueueCreate(APP_QUEUE_LEN, sizeof(app_message_t));
    s_class_done = xSemaphoreCreateBinary();
    assert(s_queue);
    assert(s_class_done);

    /*
    * Register the CDC terminal commands. esp_console_run() parses a
    * line later, on the application task. The REPL is not started.
    */
    esp_console_config_t console_config = ESP_CONSOLE_CONFIG_DEFAULT();
    console_config.max_cmdline_length = APP_CDC_LINE_MAX;
    console_config.max_cmdline_args = 8;
    ESP_ERROR_CHECK(esp_console_init(&console_config));
    register_cdc_commands();
}

/**
 * @brief Deinitialize the CDC console and delete the semaphore and queue
 */
void class_driver_deinit(void)
{
    ESP_ERROR_CHECK(esp_console_deinit());
    free_cdc_command_args();
    vSemaphoreDelete(s_class_done);
    vQueueDelete(s_queue);
    s_queue = NULL;
}

/**
 * @brief Post APP_QUIT from the BOOT button ISR
 */
void class_driver_quit_from_isr(void)
{
    /*
    * The queue does not exist yet.
    */
    if (s_queue == NULL) {
        return;
    }

    /*
    * Post APP_QUIT and yield when a task was woken.
    */
    app_message_t msg = {
        .id = APP_QUIT,
    };
    BaseType_t task_woken = pdFALSE;
    xQueueSendFromISR(s_queue, &msg, &task_woken);
    if (task_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

/**
 * @brief Install the HID, MSC, and CDC drivers and run the shared client loop
 *
 * HID and MSC are installed with their background tasks off.
 * CDC is installed with new_dev_cb.
 * usb_host_common_clients_handle_events() is declared under
 * CONFIG_USB_HOST_CLIENT_EVENT_HANDLING_ALL_CLIENTS.
 * sdkconfig.defaults sets that option. The loop ends when
 * class_driver_app_loop() sets s_class_stop. This task then uninstalls
 * HID, MSC, and CDC, in the same order as the install below.
 */
void class_driver_task(void *arg)
{
    (void)arg;

    /*
    * Install HID, MSC, and CDC on this task. HID and MSC keep their
    * own background task off. CDC reports a new device through new_dev_cb.
    */
    const hid_host_driver_config_t hid_config = {
        .create_background_task = false,
        .callback = hid_driver_event_cb,
    };
    const msc_host_driver_config_t msc_config = {
        .create_backround_task = false,
        .callback = msc_driver_event_cb,
    };
    const cdc_acm_host_driver_config_t cdc_config = {
        .new_dev_cb = cdc_new_dev_cb,
    };

    /*
    * Install on this task. The matching uninstall is below, after
    * close_all_devices() and after the event loop has stopped.
    */
    ESP_LOGI(TAG, "Installing HID driver");
    ESP_ERROR_CHECK(hid_host_install(&hid_config));
    ESP_LOGI(TAG, "Installing MSC driver");
    ESP_ERROR_CHECK(msc_host_install(&msc_config));
    ESP_LOGI(TAG, "Installing CDC driver");
    ESP_ERROR_CHECK(cdc_acm_host_install(&cdc_config));

    /*
    * One shared client loop. Callbacks post from inside the call.
    * CLASS_EVENT_POLL_MS lets this task notice s_class_stop.
    */
    ESP_LOGI(TAG, "Class drivers installed, entering shared client-event loop");
    bool handler_failed = false;
    while (!s_class_stop) {
        esp_err_t err = usb_host_common_clients_handle_events(pdMS_TO_TICKS(CLASS_EVENT_POLL_MS));
        if (!handler_failed && err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            ESP_LOGE(TAG, "usb_host_common_clients_handle_events failed: %s", esp_err_to_name(err));
            handler_failed = true;
        }
    }

    /*
    * close_all_devices() has closed MSC and CDC, powered off the root
    * port, and drained the disconnect events until no USB device or
    * open slot remains. Uninstall then runs in the same order as the
    * install above.
    */
    ESP_LOGI(TAG, "Uninstalling HID driver");
    ESP_ERROR_CHECK(hid_host_uninstall());
    ESP_LOGI(TAG, "Uninstalling MSC driver");
    ESP_ERROR_CHECK(msc_host_uninstall());
    ESP_LOGI(TAG, "Uninstalling CDC driver");
    ESP_ERROR_CHECK(cdc_acm_host_uninstall());

    /*
    * class_driver_app_loop() takes s_class_done after close_all_devices()
    * and after it sets s_class_stop. Give the semaphore now that the
    * drivers are uninstalled, so app_main() can go on to wait for the
    * host library task.
    */
    xSemaphoreGive(s_class_done);

    /*
    * This function is the task body. A FreeRTOS task must not return.
    * Nothing is left to run, so delete this task.
    */
    vTaskDelete(NULL);
}

/**
 * @brief Drain the application queue until BOOT
 */
void class_driver_app_loop(void)
{
    ESP_LOGI(TAG, "Press BOOT to close devices and uninstall the USB host");

    /*
    * Open, close, write a key, or run a terminal line from the queue.
    */
    while (true) {
        app_message_t msg;
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (msg.id == APP_QUIT) {
            ESP_LOGI(TAG, "BOOT pressed, tearing down");
            break;
        }
        handle_event(&msg);
    }

    /*
    * Close open devices and power off the root port, then wait while
    * the class task uninstalls the drivers.
    */
    close_all_devices();
    s_class_stop = true;
    xSemaphoreTake(s_class_done, portMAX_DELAY);
}
