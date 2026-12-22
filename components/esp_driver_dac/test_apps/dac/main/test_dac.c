/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"
#include "unity_test_utils.h"
#include "hal/dac_ll.h"
#include "driver/dac_oneshot.h"
#include "driver/dac_cosine.h"
#include "driver/dac_continuous.h"
#include "esp_err.h"
#include "dac_test_utils.h"

#if SOC_IS(ESP32)
#include "esp_private/i2s_platform.h"
#elif SOC_IS(ESP32S2)
#include "esp_private/spi_common_internal.h"
#endif

TEST_CASE("DAC_API_basic_logic_test", "[dac]")
{
    /* Constant API test */
    dac_oneshot_handle_t oneshot_chan0_handle;
    TEST_ESP_OK(dac_oneshot_new_channel(&(dac_oneshot_config_t) {
        .chan_id = DAC_CHAN_0
    }, &oneshot_chan0_handle));
    TEST_ESP_OK(dac_oneshot_output_code(oneshot_chan0_handle, 128));
    TEST_ESP_OK(dac_oneshot_del_channel(oneshot_chan0_handle));
    dac_oneshot_handle_t oneshot_chan1_handle;
    TEST_ESP_OK(dac_oneshot_new_channel(&(dac_oneshot_config_t) {
        .chan_id = DAC_CHAN_1
    }, &oneshot_chan1_handle));
    TEST_ESP_OK(dac_oneshot_output_code(oneshot_chan1_handle, 100));
    TEST_ASSERT(dac_oneshot_output_code(oneshot_chan1_handle, (1U << dac_oneshot_get_bitwidth(oneshot_chan1_handle))) == ESP_ERR_INVALID_ARG);
    TEST_ESP_OK(dac_oneshot_del_channel(oneshot_chan1_handle));

    /* Cosine wave API test */
    dac_cosine_handle_t cos_chan0_handle;
    dac_cosine_handle_t cos_chan1_handle;
    dac_cosine_config_t cos0_cfg = {
        .chan_id = DAC_CHAN_0,
        .freq_hz = 1000, // It will be covered by 8000 in the latter configuration
        .phase = DAC_COSINE_PHASE_0,
        .atten = DAC_COSINE_ATTEN_DEFAULT,
        .flags.force_set_freq = false,
    };
    dac_cosine_config_t cos1_cfg = {
        .chan_id = DAC_CHAN_1,
        .freq_hz = 8000,
        .phase = DAC_COSINE_PHASE_180,
        .atten = DAC_COSINE_ATTEN_DB_6,
        .flags.force_set_freq = false,
    };
    TEST_ESP_OK(dac_cosine_new_channel(&cos0_cfg, &cos_chan0_handle));
    /* Try to update the frequency without force set */
    TEST_ASSERT(dac_cosine_new_channel(&cos1_cfg, &cos_chan1_handle) == ESP_ERR_INVALID_STATE);
    /* Force update the frequnecy */
    cos1_cfg.flags.force_set_freq = true;
    TEST_ESP_OK(dac_cosine_new_channel(&cos1_cfg, &cos_chan1_handle));
    TEST_ASSERT(dac_cosine_stop(cos_chan0_handle) == ESP_ERR_INVALID_STATE);
    TEST_ESP_OK(dac_cosine_start(cos_chan0_handle));
    TEST_ESP_OK(dac_cosine_start(cos_chan1_handle));
    TEST_ASSERT(dac_cosine_del_channel(cos_chan0_handle) == ESP_ERR_INVALID_STATE);
    TEST_ESP_OK(dac_cosine_stop(cos_chan0_handle));
    TEST_ESP_OK(dac_cosine_stop(cos_chan1_handle));
    TEST_ESP_OK(dac_cosine_del_channel(cos_chan0_handle));
    TEST_ESP_OK(dac_cosine_del_channel(cos_chan1_handle));

    /* DMA API test */
    dac_continuous_handle_t cont_handle;
    dac_continuous_config_t cont_cfg = {
        .chan_mask = DAC_CHANNEL_MASK_ALL,
        .desc_num = 8,
        .buf_size = 2048,
        .freq_hz = 48000,
        .chan_mode = DAC_CHANNEL_MODE_SIMUL,
    };
    /* DMA peripheral availability test */
#if SOC_IS(ESP32)
    TEST_ESP_OK(i2s_platform_acquire_occupation(I2S_CTLR_HP, 0, "dac_test"));
    TEST_ASSERT(dac_continuous_new_channels(&cont_cfg, &cont_handle) == ESP_ERR_NOT_FOUND);
    TEST_ESP_OK(i2s_platform_release_occupation(I2S_CTLR_HP, 0));
#elif SOC_IS(ESP32S2)
    TEST_ASSERT(spicommon_periph_claim(SPI3_HOST, "dac_test"));
    TEST_ASSERT(dac_continuous_new_channels(&cont_cfg, &cont_handle) == ESP_ERR_NOT_FOUND);
    TEST_ASSERT(spicommon_periph_free(SPI3_HOST));
#endif

    TEST_ESP_OK(dac_continuous_new_channels(&cont_cfg, &cont_handle));
    dac_continuous_handle_t duplicate_handle;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, dac_continuous_new_channels(&cont_cfg, &duplicate_handle));
    TEST_ASSERT(dac_continuous_disable(cont_handle) == ESP_ERR_INVALID_STATE);
    TEST_ESP_OK(dac_continuous_enable(cont_handle));
    TEST_ASSERT(dac_continuous_del_channels(cont_handle) == ESP_ERR_INVALID_STATE);
    TEST_ESP_OK(dac_continuous_disable(cont_handle));
    TEST_ESP_OK(dac_continuous_del_channels(cont_handle));
}

#if SOC_DAC_HS_RESOLUTION && SOC_DAC_SUPPORT_BUFFER_CFG
TEST_CASE("DAC_channel_configuration_test", "[dac]")
{
    const dac_channel_config_t configs[] = {
        {.output_mode = DAC_CHANNEL_OUTPUT_VOLTAGE, .buffer_mode = DAC_CHANNEL_BUFFER_FULL_SWING},
        {.output_mode = DAC_CHANNEL_OUTPUT_VOLTAGE, .buffer_mode = DAC_CHANNEL_BUFFER_REDUCED_SWING},
        {.output_mode = DAC_CHANNEL_OUTPUT_VOLTAGE, .buffer_mode = DAC_CHANNEL_BUFFER_BYPASS},
        {.output_mode = DAC_CHANNEL_OUTPUT_CURRENT},
    };
    for (size_t i = 0; i < sizeof(configs) / sizeof(configs[0]); i++) {
        dac_oneshot_config_t cfg = {.chan_id = DAC_CHAN_0, .chan_cfg = configs[i]};
        dac_oneshot_handle_t handle;
        TEST_ESP_OK(dac_oneshot_new_channel(&cfg, &handle));
        uint8_t bitwidth = configs[i].output_mode == DAC_CHANNEL_OUTPUT_CURRENT ? SOC_DAC_HS_RESOLUTION : SOC_DAC_RESOLUTION;
        TEST_ASSERT_EQUAL(bitwidth, dac_oneshot_get_bitwidth(handle));
        TEST_ESP_OK(dac_oneshot_output_code(handle, (1U << bitwidth) - 1));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, dac_oneshot_output_code(handle, 1U << bitwidth));
        TEST_ESP_OK(dac_oneshot_del_channel(handle));
    }
}
#endif // SOC_DAC_HS_RESOLUTION && SOC_DAC_SUPPORT_BUFFER_CFG

#if SOC_DAC_SUPPORT_SAMPLE_HOLD
static esp_err_t test_dac_sh_cfg(dac_channel_config_t ch_cfg)
{
    dac_oneshot_handle_t handle;
    esp_err_t ret = dac_oneshot_new_channel(&(dac_oneshot_config_t) {
        .chan_id = DAC_CHAN_0,
        .chan_cfg = ch_cfg,
    }, &handle);
    if (ret == ESP_OK) {
        TEST_ESP_OK(dac_oneshot_del_channel(handle));
    }
    return ret;
}

TEST_CASE("DAC_sample_hold_configuration_test", "[dac]")
{
    const dac_channel_config_t basic_cfg = {
        .output_mode = DAC_CHANNEL_OUTPUT_VOLTAGE,
        .sample_hold = {
            .sample_time_us = 2200, // 2.2ms
            .hold_time_us = 4000,   // 4ms
            .refresh_time_us = 600, // 0.6ms
        }
    };
    TEST_ASSERT_EQUAL(ESP_OK, test_dac_sh_cfg(basic_cfg));

    dac_channel_config_t current_cfg = basic_cfg;
    current_cfg.output_mode = DAC_CHANNEL_OUTPUT_CURRENT;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, test_dac_sh_cfg(current_cfg));
    current_cfg.sample_hold = (dac_sample_hold_config_t) {
        0
    };
    TEST_ASSERT_EQUAL(ESP_OK, test_dac_sh_cfg(current_cfg));

    dac_channel_config_t time_cfg = basic_cfg;
    /**
     * LS clock frequency is approximately 50kHz
     * Expected limit: (2^16 - 1) * (1 / 50KHz) = 1.3107s
     */
    time_cfg.sample_hold.sample_time_us = 1'310'000;
    TEST_ASSERT_EQUAL(ESP_OK, test_dac_sh_cfg(time_cfg));
    time_cfg.sample_hold.sample_time_us = 1'312'000;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, test_dac_sh_cfg(time_cfg));
}
#endif

#if DAC_LL_DC_VIA_SINTX
TEST_CASE("DAC_SINTX_mode_conflict_test", "[dac]")
{
    const dac_oneshot_config_t oneshot_cfg = {.chan_id = DAC_CHAN_0};
    const dac_cosine_config_t cosine_cfg = {
        .chan_id = DAC_CHAN_1,
        .freq_hz = 1000,
        .phase = DAC_COSINE_PHASE_0,
    };
    dac_oneshot_handle_t oneshot;
    dac_cosine_handle_t cosine;

    // oneshot blocks cosine
    TEST_ESP_OK(dac_oneshot_new_channel(&oneshot_cfg, &oneshot));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, dac_cosine_new_channel(&cosine_cfg, &cosine));
    TEST_ESP_OK(dac_oneshot_del_channel(oneshot));

    // cosine blocks oneshot
    TEST_ESP_OK(dac_cosine_new_channel(&cosine_cfg, &cosine));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, dac_oneshot_new_channel(&oneshot_cfg, &oneshot));
    TEST_ESP_OK(dac_cosine_del_channel(cosine));
}
#endif // DAC_LL_DC_VIA_SINTX

#if DAC_LL_SHARED_HS_LS_CLK
TEST_CASE("DAC_clock_source_conflict_test", "[dac]")
{
    const dac_oneshot_clk_src_t sources[] = {DAC_ONESHOT_CLK_SRC_XTAL, DAC_ONESHOT_CLK_SRC_RTC_FAST};
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
        dac_oneshot_config_t cfg0 = {.chan_id = DAC_CHAN_0, .clk_src = sources[i]};
        dac_oneshot_config_t cfg1 = {.chan_id = DAC_CHAN_1, .clk_src = sources[1 - i]};
        dac_oneshot_handle_t handle0, handle1;
        TEST_ESP_OK(dac_oneshot_new_channel(&cfg0, &handle0));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, dac_oneshot_new_channel(&cfg1, &handle1));
        cfg1.clk_src = sources[i];
        TEST_ESP_OK(dac_oneshot_new_channel(&cfg1, &handle1));
        TEST_ESP_OK(dac_oneshot_del_channel(handle0));
        TEST_ESP_OK(dac_oneshot_del_channel(handle1));
    }
}
#endif // DAC_LL_SHARED_HS_LS_CLK

TEST_CASE("DAC_set_voltage_test", "[dac]")
{
    dac_oneshot_handle_t dac_ch0;
    TEST_ESP_OK(dac_oneshot_new_channel(& (dac_oneshot_config_t) {
        .chan_id = DAC_CHAN_0,
        .chan_cfg = {
            .output_mode = DAC_CHANNEL_OUTPUT_VOLTAGE,
        }
    }, &dac_ch0));

    adc_init();

    const uint16_t max_scale = 1U << dac_oneshot_get_bitwidth(dac_ch0);
    int last_adc = -1;
    for (uint16_t i = 0; i < max_scale; i += max_scale / 8) {
        TEST_ESP_OK(dac_oneshot_output_code(dac_ch0, i));
        vTaskDelay(pdMS_TO_TICKS(10));
        int curr_adc = adc_read();
        printf("DAC: %d - ADC: %d\n", i, curr_adc);
        TEST_ASSERT(last_adc < curr_adc);
        last_adc = curr_adc;
    }

    adc_deinit();

    TEST_ESP_OK(dac_oneshot_del_channel(dac_ch0));
}

TEST_CASE("DAC_dma_write_test", "[dac]")
{
    dac_continuous_handle_t cont_handle;
    dac_continuous_config_t cont_cfg = {
        .chan_mask = DAC_CHANNEL_MASK_ALL,
        .desc_num = 8,
        .buf_size = 1024,
        .freq_hz = 48000,
        .chan_mode = DAC_CHANNEL_MODE_SIMUL,
    };
    size_t len = 520; // To test if the driver can work correctly with uncommon length
    dac_test_sample_t buf[len];
    for (int i = 0; i < len; i++) {
        buf[i] = i % 104;
    }

    TEST_ESP_OK(dac_continuous_new_channels(&cont_cfg, &cont_handle));
    TEST_ESP_OK(dac_continuous_enable(cont_handle));
    for (int i = 0; i < 4; i++) {
        TEST_ESP_OK(dac_continuous_write_cyclically(cont_handle, buf, len, NULL));
        vTaskDelay(pdMS_TO_TICKS(200));
        for (int j = 0; j < 10; j++) {
            TEST_ESP_OK(dac_continuous_write(cont_handle, buf, len, NULL, 1000));
        }
    }
    TEST_ESP_OK(dac_continuous_disable(cont_handle));
    TEST_ESP_OK(dac_continuous_del_channels(cont_handle));
}

/* This test targets the synchronous writing "resume after the DMA has fully stopped" path.
 * With small DMA buffers and a deliberate long delay between writes, the DMA drains all of
 * its descriptors and stops (raises TEOF) before the next write happens. Every write except
 * the first one therefore has to re-link a descriptor and resume the transfer through
 * dac_priv_dma_trans_append(). If that resume path is broken, the descriptors are never
 * recycled, so dac_continuous_write() will return ESP_ERR_TIMEOUT, and dac_continuous_disable()
 * (which waits for the ongoing synchronous transfer to stop) will block forever. */
TEST_CASE("DAC_dma_sync_write_resume_test", "[dac]")
{
    dac_continuous_handle_t cont_handle;
    dac_continuous_config_t cont_cfg = {
        .chan_mask = DAC_CHANNEL_MASK_ALL,
        .desc_num = 4,
        .buf_size = 256,
        .freq_hz = 48000,
        .chan_mode = DAC_CHANNEL_MODE_SIMUL,
    };

    /* Queue five descriptors so the write must recycle descriptors. */
#if SOC_DAC_DMA_16BIT_ALIGN && CONFIG_DAC_DMA_AUTO_16BIT_ALIGN
    size_t len = cont_cfg.buf_size / 2 * 5;
#else
    size_t len = cont_cfg.buf_size / sizeof(dac_test_sample_t) * 5;
#endif
    dac_test_sample_t buf[len];
    for (int i = 0; i < len; i++) {
        buf[i] = i % 256;
    }

    TEST_ESP_OK(dac_continuous_new_channels(&cont_cfg, &cont_handle));
    TEST_ESP_OK(dac_continuous_enable(cont_handle));

    /* Waiting 100 ms between writes guarantees the DMA has fully drained and stopped,
     * forcing every subsequent write through the resume path. */
    for (int i = 0; i < 10; i++) {
        size_t loaded_cnt = 0;
        TEST_ESP_OK(dac_continuous_write(cont_handle, buf, len, &loaded_cnt, 1000));
        TEST_ASSERT_EQUAL(len, loaded_cnt);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    /* disable() internally waits for the ongoing synchronous transfer to stop; it must not hang. */
    TEST_ESP_OK(dac_continuous_disable(cont_handle));
    TEST_ESP_OK(dac_continuous_del_channels(cont_handle));
}

static void test_dac_dma_frequency_adc_readback(dac_continuous_digi_clk_src_t clk_src)
{
    enum : uint32_t {
        DAC_FREQ_HZ = 20000,
        WAVE_FREQ_HZ = 500,
        DAC_SAMPLES_PER_PERIOD = DAC_FREQ_HZ / WAVE_FREQ_HZ,
    };

    dac_continuous_handle_t handle;
    TEST_ESP_OK(dac_continuous_new_channels(& (dac_continuous_config_t) {
        .chan_mask = DAC_CHANNEL_MASK_CH0,
        .desc_num = 2,
        .buf_size = DAC_SAMPLES_PER_PERIOD * sizeof(dac_test_sample_t),
        .freq_hz = DAC_FREQ_HZ,
        .clk_src = clk_src,
        .chan_cfg = {.output_mode = DAC_CHANNEL_OUTPUT_VOLTAGE},
    }, &handle));

    // First half of the samples are 0, second half are max code. This produces a square wave.
    dac_test_sample_t samples[DAC_SAMPLES_PER_PERIOD];
    const dac_test_sample_t max_code = (1U << dac_continuous_get_bitwidth(handle)) - 1;
    for (int i = 0; i < DAC_SAMPLES_PER_PERIOD; i++) {
        samples[i] = i < DAC_SAMPLES_PER_PERIOD / 2 ? 0 : max_code;
    }

    TEST_ESP_OK(dac_continuous_enable(handle));
    adc_init();
    TEST_ESP_OK(dac_continuous_write_cyclically(handle, samples, DAC_SAMPLES_PER_PERIOD, NULL));
    vTaskDelay(pdMS_TO_TICKS(10));

    uint32_t measured_freq_hz = adc_freq_measure(WAVE_FREQ_HZ);

    TEST_ESP_OK(dac_continuous_stop_cyclically(handle));
    adc_deinit();
    TEST_ESP_OK(dac_continuous_disable(handle));
    TEST_ESP_OK(dac_continuous_del_channels(handle));

    TEST_ASSERT_TRUE_MESSAGE(measured_freq_hz > 0, "Frequency measurement failed");
    printf("wave frequency: %" PRIu32 " Hz (expected %" PRIu32 " Hz)\n", measured_freq_hz, WAVE_FREQ_HZ);
    TEST_ASSERT_UINT32_WITHIN(WAVE_FREQ_HZ / 100, WAVE_FREQ_HZ, measured_freq_hz);
}

TEST_CASE("DAC_dma_frequency_test", "[dac]")
{
    static const soc_module_clk_t clock_sources[] = SOC_DAC_DIGI_CLKS;
    for (size_t i = 0; i < sizeof(clock_sources) / sizeof(clock_sources[0]); i++) {
        printf("Testing DAC DMA frequency with clock source %d\n", (int)clock_sources[i]);
        test_dac_dma_frequency_adc_readback((dac_continuous_digi_clk_src_t)clock_sources[i]);
    }
}

TEST_CASE("DAC_cosine_wave_test", "[dac]")
{
    enum : uint32_t {
        COSINE_FREQ_HZ = 1000,
#if SOC_IS(ESP32) || SOC_IS(ESP32S2)
        TOLERANCE_PERCENT = 10, // Due to hardware limitations, the generated cosine wave frequency typically differs slightly from the requested frequency.
#elif SOC_IS(ESP32S31)
        TOLERANCE_PERCENT = 1,
#endif
    };

    dac_cosine_handle_t cos_chan0_handle;
    dac_cosine_handle_t cos_chan1_handle;
    dac_cosine_config_t cos0_cfg = {
        .chan_id = DAC_CHAN_0,
        .freq_hz = COSINE_FREQ_HZ,
        .phase = DAC_COSINE_PHASE_0,
        .atten = DAC_COSINE_ATTEN_DEFAULT,
        .flags.force_set_freq = false,
    };
    dac_cosine_config_t cos1_cfg = {
        .chan_id = DAC_CHAN_1,
        .freq_hz = COSINE_FREQ_HZ,
        .phase = DAC_COSINE_PHASE_180,
        .atten = DAC_COSINE_ATTEN_DB_6,
        .flags.force_set_freq = false,
    };
    TEST_ESP_OK(dac_cosine_new_channel(&cos0_cfg, &cos_chan0_handle));
    TEST_ESP_OK(dac_cosine_new_channel(&cos1_cfg, &cos_chan1_handle));

    TEST_ESP_OK(dac_cosine_start(cos_chan0_handle));
    TEST_ESP_OK(dac_cosine_start(cos_chan1_handle));

    adc_init();
    vTaskDelay(pdMS_TO_TICKS(10));
    uint32_t measured_freq_hz = adc_freq_measure(COSINE_FREQ_HZ);
    adc_deinit();

    TEST_ESP_OK(dac_cosine_stop(cos_chan0_handle));
    TEST_ESP_OK(dac_cosine_stop(cos_chan1_handle));
    TEST_ESP_OK(dac_cosine_del_channel(cos_chan0_handle));
    TEST_ESP_OK(dac_cosine_del_channel(cos_chan1_handle));

    TEST_ASSERT_TRUE_MESSAGE(measured_freq_hz > 0, "ADC frequency measurement failed");
    printf("Cosine CH0: %" PRIu32 " Hz (requested %" PRIu32 " Hz)\n", measured_freq_hz, COSINE_FREQ_HZ);
    TEST_ASSERT_UINT32_WITHIN(COSINE_FREQ_HZ * TOLERANCE_PERCENT / 100, COSINE_FREQ_HZ, measured_freq_hz);
}

typedef struct {
    dac_continuous_handle_t handle;
    volatile bool stop;
    TaskHandle_t notify_task;   /* Task to notify before self-deletion */
} dac_concurrency_test_ctx_t;

static void dac_cyclically_write_task(void *arg)
{
    dac_concurrency_test_ctx_t *ctx = arg;
    size_t len = 1000;
    dac_test_sample_t buf[len];
    uint8_t max_val = 50;
    while (!ctx->stop) {
        max_val += 50;
        for (int i = 0; i < len; i++) {
            buf[i] = i % max_val;
        }
        printf("Write cyclically\n");
        TEST_ESP_OK(dac_continuous_write_cyclically(ctx->handle, buf, len, NULL));
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    xTaskNotifyGive(ctx->notify_task);
    vTaskDelete(NULL);
}

static void dac_continuously_write_task(void *arg)
{
    dac_concurrency_test_ctx_t *ctx = arg;
    size_t len = 2048;
    dac_test_sample_t buf[len];
    for (int i = 0; i < len; i++) {
        buf[i] = i % 256;
    }
    while (!ctx->stop) {
        printf("Write continuously\n");
        TEST_ESP_OK(dac_continuous_write(ctx->handle, buf, len, NULL, 100));
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    xTaskNotifyGive(ctx->notify_task);
    vTaskDelete(NULL);
}

TEST_CASE("DAC_continuous_mode_concurrency_test", "[dac]")
{
    dac_continuous_handle_t cont_handle;
    dac_continuous_config_t cont_cfg = {
        .chan_mask = DAC_CHANNEL_MASK_ALL,
        .desc_num = 8,
        .buf_size = 1024,
        .freq_hz = 48000,
        .chan_mode = DAC_CHANNEL_MODE_SIMUL,
    };

    TEST_ESP_OK(dac_continuous_new_channels(&cont_cfg, &cont_handle));
    TEST_ESP_OK(dac_continuous_enable(cont_handle));

    dac_concurrency_test_ctx_t ctx = {
        .handle = cont_handle,
        .stop = false,
        .notify_task = xTaskGetCurrentTaskHandle(),
    };

    TaskHandle_t cyc_task;
    TaskHandle_t con_task;
    xTaskCreate(dac_cyclically_write_task, "dac_cyclically_write_task", 8192, &ctx, 5, &cyc_task);
    xTaskCreate(dac_continuously_write_task, "dac_continuously_write_task", 8192, &ctx, 5, &con_task);

    vTaskDelay(pdMS_TO_TICKS(5000));

    ctx.stop = true;

    TEST_ASSERT_NOT_EQUAL(0, ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(2000)));
    TEST_ASSERT_NOT_EQUAL(0, ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(2000)));

    /* vTaskDelete(NULL) defers freeing task TCB and stack to the idle task.
     * Yield here so idle task(s) can reclaim that memory before tearDown() checks for leaks. */
    vTaskDelay(pdMS_TO_TICKS(10));

    TEST_ESP_OK(dac_continuous_disable(cont_handle));
    TEST_ESP_OK(dac_continuous_del_channels(cont_handle));
}
