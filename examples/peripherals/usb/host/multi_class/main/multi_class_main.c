/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <assert.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "soc/soc_caps.h"
#include "usb/usb_host.h"
#include "class_driver.h"

static const char *TAG = "multi_class";

#define HOST_LIB_TASK_PRIORITY      2
#define HOST_LIB_TASK_STACK_SIZE    4096
#define CLASS_TASK_PRIORITY         3
#define CLASS_TASK_STACK_SIZE       6144
#define APP_QUIT_PIN                CONFIG_APP_QUIT_PIN

/**
 * @brief USB controller bitmap passed to usb_host_install()
 *
 * BIT0 is the high-speed controller when the chip has more than one USB
 * peripheral. Zero selects the only controller. The host treats zero as BIT0.
 */
#if SOC_USB_OTG_PERIPH_NUM > 1
#define EXAMPLE_USB_PERIPHERAL_MAP  BIT0
#else
#define EXAMPLE_USB_PERIPHERAL_MAP  0
#endif

static SemaphoreHandle_t s_lib_done;

/**
 * @brief BOOT button ISR. class_driver_quit_from_isr() posts APP_QUIT.
 */
static void gpio_cb(void *arg)
{
    (void)arg;
    class_driver_quit_from_isr();
}

/**
 * @brief USB Host Library task
 */
static void usb_lib_task(void *arg)
{
    TaskHandle_t app_main_task = (TaskHandle_t)arg;

    /*
    * Install the USB Host Library and tell app_main() it is ready.
    * fsls_only keeps a high-speed host at full/low speed: the host
    * does not answer a high-speed chirp. A full-speed host ignores it.
    */
    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LOWMED,
        .peripheral_map = EXAMPLE_USB_PERIPHERAL_MAP,
        .fsls_only = true,
    };
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    ESP_LOGI(TAG, "USB Host Library installed with peripheral map 0x%x fsls_only=%d",
             host_config.peripheral_map, host_config.fsls_only);
    xTaskNotifyGive(app_main_task);

    /*
    * Handle library events until no client remains and the devices
    * are free.
    */
    bool has_clients = true;
    while (true) {
        uint32_t event_flags = 0;
        ESP_ERROR_CHECK(usb_host_lib_handle_events(portMAX_DELAY, &event_flags));

        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            has_clients = false;
            ESP_LOGW(TAG, "All USB host clients deregistered");
            if (usb_host_device_free_all() == ESP_OK) {
                break;
            }
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE && !has_clients) {
            ESP_LOGI(TAG, "All USB devices freed");
            break;
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_AUTO_SUSPEND) {
            ESP_LOGI(TAG, "USB root port auto-suspended");
        }
    }

    /*
    * Uninstall the USB Host Library and let app_main() continue.
    */
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_ERROR_CHECK(usb_host_uninstall());
    ESP_LOGI(TAG, "USB Host Library uninstalled");
    xSemaphoreGive(s_lib_done);
    vTaskDelete(NULL);
}

/**
 * @brief Example main task
 */
void app_main(void)
{
    /*
    * Start the host task and wait until the USB Host Library is
    * installed, then start the class task and arm the BOOT button.
    * The host task is pinned to the core xPortGetCoreID() returns.
    */
    ESP_LOGI(TAG, "USB multi_class example");
    class_driver_init();
    s_lib_done = xSemaphoreCreateBinary();
    assert(s_lib_done);

    BaseType_t host_lib_core = xPortGetCoreID();
    BaseType_t task_created = xTaskCreatePinnedToCore(usb_lib_task,
                                                      "usb_host_lib",
                                                      HOST_LIB_TASK_STACK_SIZE,
                                                      xTaskGetCurrentTaskHandle(),
                                                      HOST_LIB_TASK_PRIORITY,
                                                      NULL,
                                                      host_lib_core);
    assert(task_created == pdTRUE);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    task_created = xTaskCreatePinnedToCore(class_driver_task,
                                           "usb_multi_class",
                                           CLASS_TASK_STACK_SIZE,
                                           NULL,
                                           CLASS_TASK_PRIORITY,
                                           NULL,
                                           tskNO_AFFINITY);
    assert(task_created == pdTRUE);

    const gpio_config_t boot_pin = {
        .pin_bit_mask = BIT64(APP_QUIT_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&boot_pin));
    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_LOWMED));
    ESP_ERROR_CHECK(gpio_isr_handler_add(APP_QUIT_PIN, gpio_cb, NULL));

    /*
    * Run until BOOT, then wait until the host task has uninstalled
    * the library.
    */
    class_driver_app_loop();
    xSemaphoreTake(s_lib_done, portMAX_DELAY);

    /*
    * Remove the BOOT button interrupt before deleting the queue it posts to.
    */
    gpio_isr_handler_remove(APP_QUIT_PIN);
    gpio_uninstall_isr_service();
    class_driver_deinit();
    vSemaphoreDelete(s_lib_done);
    ESP_LOGI(TAG, "Example finished");
}
