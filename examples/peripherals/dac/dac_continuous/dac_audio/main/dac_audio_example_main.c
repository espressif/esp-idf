/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <inttypes.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/dac_continuous.h"
#include "esp_check.h"
#include "audio_example_file.h"  // This header file is automatically generated during the build process by tools/generate_audio_file.py

static const char *TAG = "dac_audio";

#define DAC_DMA_DESC_NUM 4

#if CONFIG_EXAMPLE_DAC_WRITE_ASYNC
#if SOC_DAC_RESOLUTION > 8
typedef uint16_t dac_example_sample_t;
#else
typedef uint8_t dac_example_sample_t;
#endif

static bool IRAM_ATTR example_on_convert_done_callback(dac_continuous_handle_t handle, const dac_event_data_t *event, void *user_data)
{
    QueueHandle_t que = (QueueHandle_t)user_data;
    BaseType_t need_awoke = pdFALSE;
    /* When the queue is full, drop the oldest item */
    if (xQueueIsQueueFullFromISR(que)) {
        dac_event_data_t dummy;
        xQueueReceiveFromISR(que, &dummy, &need_awoke);
    }
    /* Send the event from callback */
    xQueueSendFromISR(que, event, &need_awoke);
    return need_awoke;
}

static void example_write_data_asynchronously(dac_continuous_handle_t handle, QueueHandle_t que)
{
    size_t num_samples = sizeof(audio_table) / sizeof(audio_table[0]);
    ESP_LOGI(TAG, "Audio size 2 channels x %zu samples, played at %d Hz asynchronously", num_samples / 2, AUDIO_SAMPLE_RATE_HZ);
    uint32_t cnt = 1;
    while (1) {
        printf("Play count: %"PRIu32"\n", cnt++);
        dac_event_data_t evt_data;
        size_t samples_written = 0;
        /* Receive the event from callback and load the data into the DMA buffer until the whole audio loaded */
        while (samples_written < num_samples) {
            xQueueReceive(que, &evt_data, portMAX_DELAY);
            size_t samples_loaded = 0;
            ESP_ERROR_CHECK(dac_continuous_write_asynchronously(handle, evt_data.buf, evt_data.buf_size,
                                                                audio_table + samples_written, num_samples - samples_written, &samples_loaded));
            samples_written += samples_loaded;
        }
        /* Clear the legacy data in DMA, clear times equal to the 'dac_continuous_config_t::desc_num' */
        for (int i = 0; i < DAC_DMA_DESC_NUM; i++) {
            xQueueReceive(que, &evt_data, portMAX_DELAY);
            /**
             * NOTE: Directly manipulating the buffer is allowed but discouraged.
             *       Please pay attention to the actual layout of DAC samples.
             */
            dac_example_sample_t *buf = evt_data.buf;
            for (size_t j = 0; j < evt_data.buf_size / sizeof(*buf); j++) {
                buf[j] = 1U << (SOC_DAC_RESOLUTION - 1);  // Fill the buffer with the mid-scale value
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
        xQueueReset(que);
    }
}
#else
static void example_write_data_synchronously(dac_continuous_handle_t handle)
{
    size_t num_samples = sizeof(audio_table) / sizeof(audio_table[0]);
    ESP_LOGI(TAG, "Audio size 2 channels x %zu samples, played at %d Hz synchronously", num_samples / 2, AUDIO_SAMPLE_RATE_HZ);
    uint32_t cnt = 1;
    while (1) {
        printf("Play count: %"PRIu32"\n", cnt++);
        ESP_ERROR_CHECK(dac_continuous_write(handle, audio_table, num_samples, NULL, -1));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
#endif

void app_main(void)
{
    ESP_LOGI(TAG, "DAC audio example start");
    ESP_LOGI(TAG, "--------------------------------------");

    /* Allocate continuous channels */
    dac_continuous_handle_t dac_handle;
    dac_continuous_config_t cont_cfg = {
        .chan_mask = DAC_CHANNEL_MASK_ALL,
        .chan_cfg = {
            .output_mode = DAC_CHANNEL_OUTPUT_VOLTAGE,
        },
        .desc_num = DAC_DMA_DESC_NUM,
        .buf_size = 2048,
        .freq_hz = AUDIO_SAMPLE_RATE_HZ,  // Defined in audio_example_file.h
        /* Assume the data in buffer is 'A B C D E F'
         * DAC_CHANNEL_MODE_SIMUL:
         *      - channel 0: A B C D E F
         *      - channel 1: A B C D E F
         * DAC_CHANNEL_MODE_ALTER:
         *      - channel 0: A C E
         *      - channel 1: B D F
         */
        .chan_mode = DAC_CHANNEL_MODE_ALTER,
    };
    ESP_ERROR_CHECK(dac_continuous_new_channels(&cont_cfg, &dac_handle));

#if CONFIG_EXAMPLE_DAC_WRITE_ASYNC
    /* Create a queue to transport the interrupt event data */
    QueueHandle_t que = xQueueCreate(DAC_DMA_DESC_NUM, sizeof(dac_event_data_t));
    assert(que);
    dac_event_callbacks_t cbs = {
        .on_convert_done = example_on_convert_done_callback,
        .on_stop = NULL,
    };
    /* Must register the callback if using asynchronous writing */
    ESP_ERROR_CHECK(dac_continuous_register_event_callback(dac_handle, &cbs, que));
#endif

    /* Enable the continuous channels */
    ESP_ERROR_CHECK(dac_continuous_enable(dac_handle));
    ESP_LOGI(TAG, "DAC initialized success, DAC DMA is ready");

#if CONFIG_EXAMPLE_DAC_WRITE_ASYNC
    ESP_ERROR_CHECK(dac_continuous_start_async_writing(dac_handle));
    example_write_data_asynchronously(dac_handle, que);
#else
    example_write_data_synchronously(dac_handle);
#endif
}
