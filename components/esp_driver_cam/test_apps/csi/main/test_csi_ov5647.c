/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "unity.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_cam_ctlr_csi.h"
#include "esp_cam_ctlr.h"
#include "esp_ldo_regulator.h"
#include "driver/isp.h"
#include "example_sensor_init.h"
#include "esp_private/esp_cache_private.h"

#define TEST_USED_LDO_CHAN_ID               3
#define TEST_USED_LDO_VOLTAGE_MV            2500

#define TEST_RGB565_BITS_PER_PIXEL          16
#define TEST_MIPI_CSI_LANE_BITRATE_MBPS     200

#define TEST_MIPI_CSI_CAM_SCCB_SCL_IO       8
#define TEST_MIPI_CSI_CAM_SCCB_SDA_IO       7

#define TEST_MIPI_DSI_DISP_HRES             800
#define TEST_MIPI_DSI_DISP_VRES             1280
#define TEST_MIPI_CSI_DISP_HRES             800
#define TEST_MIPI_CSI_DISP_VRES             640

#define TEST_CAM_FORMAT                     "MIPI_2lane_24Minput_RAW8_800x640_50fps"
#define TEST_CACHE_WINDOW_SIZE              128

static int new_buffer_count = 0;
static int trans_finished_count = 0;

typedef struct {
    esp_cam_ctlr_trans_t trans;
    uint8_t delivered[TEST_CACHE_WINDOW_SIZE];
    SemaphoreHandle_t done;
} test_csi_cache_ctx_t;

typedef struct {
    SemaphoreHandle_t sem;
    uint32_t flags;
} test_csi_error_ctx_t;

static bool IRAM_ATTR camera_get_new_buffer(esp_cam_ctlr_handle_t handle, esp_cam_ctlr_trans_t *trans, void *user_data)
{
    esp_cam_ctlr_trans_t *new_trans = (esp_cam_ctlr_trans_t *)user_data;
    trans->buffer = new_trans->buffer;
    trans->buflen = new_trans->buflen;
    new_buffer_count++;
    return false;
}

static bool IRAM_ATTR camera_get_buffer_once(esp_cam_ctlr_handle_t handle, esp_cam_ctlr_trans_t *trans, void *user_data)
{
    test_csi_cache_ctx_t *ctx = user_data;
    *trans = ctx->trans;
    // Let subsequent frames use the backup buffer so DMA cannot overwrite the test frame.
    ctx->trans.buffer = NULL;
    return false;
}

static bool IRAM_ATTR camera_capture_tail(esp_cam_ctlr_handle_t handle, esp_cam_ctlr_trans_t *trans, void *user_data)
{
    test_csi_cache_ctx_t *ctx = user_data;
    const uint8_t *tail = (uint8_t *)trans->buffer + trans->buflen - TEST_CACHE_WINDOW_SIZE;
    memcpy(ctx->delivered, tail, sizeof(ctx->delivered));
    BaseType_t high_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(ctx->done, &high_task_woken);
    return high_task_woken == pdTRUE;
}

static bool IRAM_ATTR camera_trans_finished(esp_cam_ctlr_handle_t handle, esp_cam_ctlr_trans_t *trans, void *user_data)
{
    trans_finished_count++;
    return false;
}

static bool IRAM_ATTR camera_error_callback(esp_cam_ctlr_handle_t handle, const esp_cam_ctlr_error_event_data_t *edata, void *user_data)
{
    test_csi_error_ctx_t *ctx = (test_csi_error_ctx_t *)user_data;
    ctx->flags = edata->csi_host_err_evts;

    BaseType_t high_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(ctx->sem, &high_task_woken);
    return high_task_woken == pdTRUE;
}

TEST_CASE("TEST esp_cam on ov5647", "[csi][camera][ov5647]")
{
    new_buffer_count = 0;
    trans_finished_count = 0;

    size_t frame_buffer_size = TEST_MIPI_CSI_DISP_HRES *
                               TEST_MIPI_DSI_DISP_VRES *
                               TEST_RGB565_BITS_PER_PIXEL / 8;

    //mipi ldo
    esp_ldo_channel_handle_t ldo_mipi_phy = NULL;
    esp_ldo_channel_config_t ldo_config = {
        .chan_id   = TEST_USED_LDO_CHAN_ID,
        .voltage_mv = TEST_USED_LDO_VOLTAGE_MV,
    };
    TEST_ESP_OK(esp_ldo_acquire_channel(&ldo_config, &ldo_mipi_phy));

    size_t frame_buffer_alignment = 0;
    TEST_ESP_OK(esp_cache_get_alignment(0, &frame_buffer_alignment));
    void *frame_buffer = heap_caps_aligned_calloc(frame_buffer_alignment, 1, frame_buffer_size,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    esp_cam_ctlr_trans_t trans_data = {
        .buffer = frame_buffer,
        .buflen = frame_buffer_size,
    };

    //--------Camera Sensor and SCCB Init-----------//
    example_sensor_handle_t sensor_handle = {
        .sccb_handle = NULL,
        .i2c_bus_handle = NULL,
    };
    example_sensor_config_t sensor_config = {
        .i2c_port_num  = I2C_NUM_0,
        .i2c_sda_io_num = TEST_MIPI_CSI_CAM_SCCB_SDA_IO,
        .i2c_scl_io_num = TEST_MIPI_CSI_CAM_SCCB_SCL_IO,
        .reset_pin = -1,
        .pwdn_pin = -1,
        .xclk_pin = -1,
        .port          = ESP_CAM_SENSOR_MIPI_CSI,
        .format_name   = TEST_CAM_FORMAT,
    };
    example_sensor_init(&sensor_config, &sensor_handle);

    //---------------CSI Init------------------//
    esp_cam_ctlr_csi_config_t csi_config = {
        .ctlr_id                = 0,
        .h_res                  = TEST_MIPI_CSI_DISP_HRES,
        .v_res                  = TEST_MIPI_CSI_DISP_VRES,
        .lane_bit_rate_mbps     = TEST_MIPI_CSI_LANE_BITRATE_MBPS,
        .input_data_color_type  = CAM_CTLR_COLOR_RAW8,
        .output_data_color_type = CAM_CTLR_COLOR_RAW8,
        .data_lane_num          = 2,
        .byte_swap_en           = false,
        .queue_items            = 1,
    };
    esp_cam_ctlr_handle_t cam_handle = NULL;
    TEST_ESP_OK(esp_cam_new_csi_ctlr(&csi_config, &cam_handle));

    esp_cam_ctlr_evt_cbs_t cbs = {
        .on_get_new_trans   = camera_get_new_buffer,
        .on_trans_finished  = camera_trans_finished,
    };
    TEST_ESP_OK(esp_cam_ctlr_register_event_callbacks(cam_handle, &cbs, &trans_data));

    TEST_ESP_OK(esp_cam_ctlr_enable(cam_handle));

    //---------------ISP Init------------------//
    isp_proc_handle_t isp_proc = NULL;
    esp_isp_processor_cfg_t isp_config = {
        .clk_hz                = 80 * 1000 * 1000,
        .input_data_source     = ISP_INPUT_DATA_SOURCE_CSI,
        .input_data_color_type = ISP_COLOR_RAW8,
        .output_data_color_type = ISP_COLOR_RGB565,
        .has_line_start_packet = false,
        .has_line_end_packet   = false,
        .h_res                 = TEST_MIPI_CSI_DISP_HRES,
        .v_res                 = TEST_MIPI_CSI_DISP_VRES,
    };
    TEST_ESP_OK(esp_isp_new_processor(&isp_config, &isp_proc));

    TEST_ESP_OK(esp_isp_enable(isp_proc));
    TEST_ESP_OK(esp_cam_ctlr_start(cam_handle));
    TEST_ESP_OK(esp_cam_ctlr_receive(cam_handle, &trans_data, ESP_CAM_CTLR_MAX_DELAY));
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    TEST_ESP_OK(esp_cam_ctlr_stop(cam_handle));

    // At least 35 new buffers callback and 34 completed transfer callback are expected within 1 second when camera is 50fps.
    TEST_ASSERT_GREATER_OR_EQUAL(35, new_buffer_count);
    TEST_ASSERT_GREATER_OR_EQUAL(34, trans_finished_count);

    TEST_ESP_OK(esp_cam_ctlr_disable(cam_handle));
    TEST_ESP_OK(esp_cam_ctlr_del(cam_handle));

    TEST_ESP_OK(esp_isp_disable(isp_proc));
    TEST_ESP_OK(esp_isp_del_processor(isp_proc));

    example_sensor_deinit(sensor_handle);

    TEST_ESP_OK(esp_ldo_release_channel(ldo_mipi_phy));

    heap_caps_free(frame_buffer);
}

TEST_CASE("TEST CSI frame cache consistency on ov5647", "[csi][camera][ov5647]")
{
    esp_ldo_channel_handle_t ldo = NULL;
    esp_ldo_channel_config_t ldo_config = {
        .chan_id = TEST_USED_LDO_CHAN_ID,
        .voltage_mv = TEST_USED_LDO_VOLTAGE_MV,
    };
    TEST_ESP_OK(esp_ldo_acquire_channel(&ldo_config, &ldo));

    example_sensor_handle_t sensor = {};
    example_sensor_config_t sensor_config = {
        .i2c_port_num = I2C_NUM_0,
        .i2c_sda_io_num = TEST_MIPI_CSI_CAM_SCCB_SDA_IO,
        .i2c_scl_io_num = TEST_MIPI_CSI_CAM_SCCB_SCL_IO,
        .reset_pin = -1,
        .pwdn_pin = -1,
        .xclk_pin = -1,
        .port = ESP_CAM_SENSOR_MIPI_CSI,
        .format_name = TEST_CAM_FORMAT,
    };
    example_sensor_init(&sensor_config, &sensor);

    esp_cam_ctlr_handle_t cam = NULL;
    esp_cam_ctlr_csi_config_t csi_config = {
        .h_res = TEST_MIPI_CSI_DISP_HRES,
        .v_res = TEST_MIPI_CSI_DISP_VRES,
        .lane_bit_rate_mbps = TEST_MIPI_CSI_LANE_BITRATE_MBPS,
        .input_data_color_type = CAM_CTLR_COLOR_RAW8,
        .output_data_color_type = CAM_CTLR_COLOR_RAW8,
        .data_lane_num = 2,
        .queue_items = 1,
    };
    TEST_ESP_OK(esp_cam_new_csi_ctlr(&csi_config, &cam));

    test_csi_cache_ctx_t ctx = {};
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA;
    size_t alignment = 0;
    TEST_ESP_OK(esp_cache_get_alignment(caps, &alignment));
    TEST_ESP_OK(esp_cam_ctlr_get_frame_buffer_len(cam, &ctx.trans.buflen));
    TEST_ASSERT_GREATER_OR_EQUAL(TEST_CACHE_WINDOW_SIZE, ctx.trans.buflen);
    uint8_t *buffer = heap_caps_aligned_alloc(alignment, ctx.trans.buflen, caps);
    TEST_ASSERT_NOT_NULL(buffer);
    uint8_t *tail = buffer + ctx.trans.buflen - TEST_CACHE_WINDOW_SIZE;
    memset(tail, 0x5a, TEST_CACHE_WINDOW_SIZE);
    TEST_ESP_OK(esp_cache_msync(tail, TEST_CACHE_WINDOW_SIZE, ESP_CACHE_MSYNC_FLAG_DIR_C2M));

    ctx.trans.buffer = buffer;
    ctx.done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(ctx.done);
    esp_cam_ctlr_evt_cbs_t cbs = {
        .on_get_new_trans = camera_get_buffer_once,
        .on_trans_finished = camera_capture_tail,
    };
    TEST_ESP_OK(esp_cam_ctlr_register_event_callbacks(cam, &cbs, &ctx));
    TEST_ESP_OK(esp_cam_ctlr_enable(cam));

    isp_proc_handle_t isp = NULL;
    esp_isp_processor_cfg_t isp_config = {
        .clk_hz = 80 * 1000 * 1000,
        .input_data_source = ISP_INPUT_DATA_SOURCE_CSI,
        .input_data_color_type = ISP_COLOR_RAW8,
        .output_data_color_type = ISP_COLOR_RAW8,
        .h_res = TEST_MIPI_CSI_DISP_HRES,
        .v_res = TEST_MIPI_CSI_DISP_VRES,
    };
    TEST_ESP_OK(esp_isp_new_processor(&isp_config, &isp));
    TEST_ESP_OK(esp_isp_enable(isp));
    TEST_ESP_OK(esp_cam_ctlr_start(cam));

    // Cache the old contents after DMA starts but before it reaches the end of the frame.
    uint8_t primed[TEST_CACHE_WINDOW_SIZE];
    memcpy(primed, tail, sizeof(primed));
    bool finished = xSemaphoreTake(ctx.done, pdMS_TO_TICKS(1000)) == pdTRUE;
    TEST_ESP_OK(esp_cam_ctlr_stop(cam));
    TEST_ESP_OK(esp_cam_ctlr_disable(cam));
    TEST_ESP_OK(esp_cam_ctlr_del(cam));
    TEST_ESP_OK(esp_isp_disable(isp));
    TEST_ESP_OK(esp_isp_del_processor(isp));
    example_sensor_deinit(sensor);
    TEST_ESP_OK(esp_ldo_release_channel(ldo));
    vSemaphoreDelete(ctx.done);

    TEST_ESP_OK(esp_cache_msync(tail, TEST_CACHE_WINDOW_SIZE, ESP_CACHE_MSYNC_FLAG_DIR_M2C));
    bool written = memcmp(primed, tail, sizeof(primed)) != 0;
    bool stale = memcmp(ctx.delivered, tail, sizeof(ctx.delivered)) != 0;
    heap_caps_free(buffer);

    TEST_ASSERT_TRUE(finished);
    TEST_ASSERT_TRUE_MESSAGE(written, "DMA did not update the frame tail");
    TEST_ASSERT_FALSE_MESSAGE(stale, "Delivered frame differs after cache invalidation");
}

TEST_CASE("TEST CSI error callback on lane mismatch", "[csi][camera][ov5647]")
{
    size_t frame_buffer_size = TEST_MIPI_CSI_DISP_HRES *
                               TEST_MIPI_CSI_DISP_VRES *
                               TEST_RGB565_BITS_PER_PIXEL / 8;

    esp_ldo_channel_handle_t ldo_mipi_phy = NULL;
    esp_ldo_channel_config_t ldo_config = {
        .chan_id   = TEST_USED_LDO_CHAN_ID,
        .voltage_mv = TEST_USED_LDO_VOLTAGE_MV,
    };
    TEST_ESP_OK(esp_ldo_acquire_channel(&ldo_config, &ldo_mipi_phy));

    size_t frame_buffer_alignment = 0;
    TEST_ESP_OK(esp_cache_get_alignment(0, &frame_buffer_alignment));
    void *frame_buffer = heap_caps_aligned_calloc(frame_buffer_alignment, 1, frame_buffer_size,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(frame_buffer);

    esp_cam_ctlr_trans_t trans_data = {
        .buffer = frame_buffer,
        .buflen = frame_buffer_size,
    };

    example_sensor_handle_t sensor_handle = {
        .sccb_handle = NULL,
        .i2c_bus_handle = NULL,
    };
    example_sensor_config_t sensor_config = {
        .i2c_port_num  = I2C_NUM_0,
        .i2c_sda_io_num = TEST_MIPI_CSI_CAM_SCCB_SDA_IO,
        .i2c_scl_io_num = TEST_MIPI_CSI_CAM_SCCB_SCL_IO,
        .reset_pin = -1,
        .pwdn_pin = -1,
        .xclk_pin = -1,
        .port          = ESP_CAM_SENSOR_MIPI_CSI,
        .format_name   = TEST_CAM_FORMAT,
    };

    esp_cam_ctlr_csi_config_t csi_config = {
        .ctlr_id                = 0,
        .h_res                  = TEST_MIPI_CSI_DISP_HRES,
        .v_res                  = TEST_MIPI_CSI_DISP_VRES,
        .lane_bit_rate_mbps     = TEST_MIPI_CSI_LANE_BITRATE_MBPS,
        .input_data_color_type  = CAM_CTLR_COLOR_RAW8,
        .output_data_color_type = CAM_CTLR_COLOR_RAW8,
        .data_lane_num          = 1,
        .byte_swap_en           = false,
        .queue_items            = 1,
    };
    esp_cam_ctlr_handle_t cam_handle = NULL;
    TEST_ESP_OK(esp_cam_new_csi_ctlr(&csi_config, &cam_handle));

    test_csi_error_ctx_t error_ctx = {};
    error_ctx.sem = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(error_ctx.sem);

    esp_cam_ctlr_evt_cbs_t cbs = {
        .on_trans_finished  = camera_trans_finished,
        .on_error           = camera_error_callback,
    };
    TEST_ESP_OK(esp_cam_ctlr_register_event_callbacks(cam_handle, &cbs, &error_ctx));

    bool unexpected_error_reported = xSemaphoreTake(error_ctx.sem, pdMS_TO_TICKS(100)) == pdTRUE;

    example_sensor_init(&sensor_config, &sensor_handle);

    TEST_ESP_OK(esp_cam_ctlr_enable(cam_handle));
    TEST_ESP_OK(esp_cam_ctlr_start(cam_handle));
    TEST_ESP_OK(esp_cam_ctlr_receive(cam_handle, &trans_data, ESP_CAM_CTLR_MAX_DELAY));

    bool error_reported = xSemaphoreTake(error_ctx.sem, pdMS_TO_TICKS(1000)) == pdTRUE;
    uint32_t err_flags = error_ctx.flags;

    TEST_ESP_OK(esp_cam_ctlr_stop(cam_handle));
    TEST_ESP_OK(esp_cam_ctlr_disable(cam_handle));
    TEST_ESP_OK(esp_cam_ctlr_del(cam_handle));

    vSemaphoreDelete(error_ctx.sem);
    example_sensor_deinit(sensor_handle);
    TEST_ESP_OK(esp_ldo_release_channel(ldo_mipi_phy));
    heap_caps_free(frame_buffer);

    TEST_ASSERT_FALSE(unexpected_error_reported);
    TEST_ASSERT_TRUE(error_reported);
    TEST_ASSERT_NOT_EQUAL(0, err_flags);
}
