/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "app";

void app_main(void)
{
    for (int i = 0;; i++) {
        ESP_LOGI(TAG, "Hello from an application built with another build system (%d)", i);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
