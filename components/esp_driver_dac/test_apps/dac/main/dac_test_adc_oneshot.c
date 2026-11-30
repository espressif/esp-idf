/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "dac_test_utils.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"
#include "soc/soc_caps.h"
#include "unity.h"

#if SOC_IS(ESP32)
#define ADC_TEST_CHANNEL_NUM   ADC_CHANNEL_8   // GPIO25, same as DAC channel 0
#elif SOC_IS(ESP32S2)
#define ADC_TEST_CHANNEL_NUM   ADC_CHANNEL_6   // GPIO17, same as DAC channel 0
#endif

static adc_oneshot_unit_handle_t adc_handle = NULL;

void adc_init(void)
{
    TEST_ASSERT(adc_handle == NULL);

    TEST_ESP_OK(adc_oneshot_new_unit(& (adc_oneshot_unit_init_cfg_t) {
        .unit_id = ADC_UNIT_2,
        .ulp_mode = false,
    }, &adc_handle));

    TEST_ESP_OK(adc_oneshot_config_channel(adc_handle, ADC_TEST_CHANNEL_NUM, & (adc_oneshot_chan_cfg_t) {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    }));
}

int adc_read(void)
{
    TEST_ASSERT(adc_handle != NULL);

    int value;
    TEST_ESP_OK(adc_oneshot_read(adc_handle, ADC_TEST_CHANNEL_NUM, &value));
    return value;
}

void adc_deinit(void)
{
    TEST_ASSERT(adc_handle != NULL);

    adc_oneshot_del_unit(adc_handle);
    adc_handle = NULL;
}
