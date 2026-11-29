/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_rom_serial_output.h"
#include "esp_system.h"
#include "driver/sdio_slave.h"

/* 28 * 2048 B = 56 KiB stream ring; 2048 B fits every slave's DMA descriptor
 * limit (ESP32 max 4092 B, C5/C6/C61 max 16380 B) while allowing the host to
 * issue one 16 KiB multi-block CMD53 read in stream mode. */
#define SLAVE_BUF_SIZE            2048
#define SLAVE_BUF_NUM             28
#define SLAVE_PATTERN_BYTE        0x5a

static uint8_t *s_bufs[SLAVE_BUF_NUM];

static void event_cb(uint8_t event)
{
    (void)event;
}

void app_main(void)
{
    uint8_t discard = 0;
    while (esp_rom_output_rx_one_char(&discard) == 0) {
    }

    for (int i = 0; i < SLAVE_BUF_NUM; i++) {
        s_bufs[i] = heap_caps_aligned_alloc(64, SLAVE_BUF_SIZE,
                                            MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        ESP_ERROR_CHECK(s_bufs[i] != NULL ? ESP_OK : ESP_ERR_NO_MEM);
        memset(s_bufs[i], SLAVE_PATTERN_BYTE, SLAVE_BUF_SIZE);
    }

    sdio_slave_config_t config = {
        .sending_mode = SDIO_SLAVE_SEND_STREAM,
        .send_queue_size = SLAVE_BUF_NUM,
        .recv_buffer_size = 512,
        .event_cb = event_cb,
    };
    ESP_ERROR_CHECK(sdio_slave_initialize(&config));
    ESP_ERROR_CHECK(sdio_slave_start());
    for (int i = 0; i < SLAVE_BUF_NUM; i++) {
        ESP_ERROR_CHECK(sdio_slave_send_queue(s_bufs[i], SLAVE_BUF_SIZE, s_bufs[i], portMAX_DELAY));
    }

    printf("SLAVE_READY\n");
    fflush(stdout);

    for (;;) {
        uint8_t ch = 0;
        if (esp_rom_output_rx_one_char(&ch) == 0 && ch == 'R') {
            esp_restart();
        }
        void *finished = NULL;
        while (sdio_slave_send_get_finished(&finished, 0) == ESP_OK) {
            ESP_ERROR_CHECK(sdio_slave_send_queue(finished, SLAVE_BUF_SIZE, finished, 0));
        }
        vTaskDelay(1);
    }
}
