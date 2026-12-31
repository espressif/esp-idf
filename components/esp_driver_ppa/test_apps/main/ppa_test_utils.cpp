/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include "ppa_test_utils.h"

#if SOC_MIPI_DSI_SUPPORTED

#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"

static const char *TAG = "ppa_test_utils";

#define PPA_TEST_DPI_PIXEL_BYTES     3
#define PPA_TEST_DPI_PHY_LDO_CHAN    3
#define PPA_TEST_DPI_PHY_LDO_MV      2500

bool ppa_test_dpi_scanout_start(ppa_test_dpi_scanout_t *ctx)
{
    if (ctx == NULL) {
        return false;
    }
    memset(ctx, 0, sizeof(*ctx));

    esp_ldo_channel_handle_t ldo = NULL;
    esp_ldo_channel_config_t ldo_cfg = {};
    ldo_cfg.chan_id = PPA_TEST_DPI_PHY_LDO_CHAN;
    ldo_cfg.voltage_mv = PPA_TEST_DPI_PHY_LDO_MV;
    if (esp_ldo_acquire_channel(&ldo_cfg, &ldo) != ESP_OK) {
        ESP_LOGE(TAG, "failed to acquire DSI PHY LDO");
        return false;
    }

    esp_lcd_dsi_bus_handle_t dsi = NULL;
    esp_lcd_dsi_bus_config_t bus_cfg = {};
    bus_cfg.bus_id = 0;
    bus_cfg.num_data_lanes = 2;
    bus_cfg.lane_bit_rate_mbps = 1000;
    if (esp_lcd_new_dsi_bus(&bus_cfg, &dsi) != ESP_OK) {
        ESP_LOGE(TAG, "failed to create DSI bus");
        esp_ldo_release_channel(ldo);
        return false;
    }

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_dpi_panel_config_t dpi_cfg = {};
    dpi_cfg.virtual_channel = 0;
    dpi_cfg.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
    dpi_cfg.dpi_clock_freq_mhz = 60;
    dpi_cfg.in_color_format = LCD_COLOR_FMT_RGB888;
    dpi_cfg.out_color_format = LCD_COLOR_FMT_RGB888;
    dpi_cfg.num_fbs = 2;
    dpi_cfg.video_burst_type = MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES;
    dpi_cfg.video_timing.h_size = PPA_TEST_DPI_H_RES;
    dpi_cfg.video_timing.v_size = PPA_TEST_DPI_V_RES;
    dpi_cfg.video_timing.hsync_pulse_width = 20;
    dpi_cfg.video_timing.hsync_back_porch = 20;
    dpi_cfg.video_timing.hsync_front_porch = 40;
    dpi_cfg.video_timing.vsync_pulse_width = 4;
    dpi_cfg.video_timing.vsync_back_porch = 10;
    dpi_cfg.video_timing.vsync_front_porch = 24;
    if (esp_lcd_new_panel_dpi(dsi, &dpi_cfg, &panel) != ESP_OK) {
        ESP_LOGE(TAG, "failed to create DPI panel");
        esp_lcd_del_dsi_bus(dsi);
        esp_ldo_release_channel(ldo);
        return false;
    }

    void *fb0 = NULL;
    void *fb1 = NULL;
    if (esp_lcd_dpi_panel_get_frame_buffer(panel, 2, &fb0, &fb1) != ESP_OK ||
            esp_lcd_panel_init(panel) != ESP_OK) {
        ESP_LOGE(TAG, "failed to start DPI scanout");
        esp_lcd_panel_del(panel);
        esp_lcd_del_dsi_bus(dsi);
        esp_ldo_release_channel(ldo);
        return false;
    }

    ctx->ldo = ldo;
    ctx->dsi_bus = dsi;
    ctx->panel = panel;
    ctx->scanout_fb = fb0;
    ctx->draw_fb = fb1;
    ctx->fb_size = (size_t)PPA_TEST_DPI_H_RES * PPA_TEST_DPI_V_RES * PPA_TEST_DPI_PIXEL_BYTES;
    ESP_LOGI(TAG, "DPI scanout started, draw_fb=%p size=%u", ctx->draw_fb, (unsigned)ctx->fb_size);
    return true;
}

void ppa_test_dpi_scanout_stop(ppa_test_dpi_scanout_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    if (ctx->panel) {
        esp_lcd_panel_del((esp_lcd_panel_handle_t)ctx->panel);
    }
    if (ctx->dsi_bus) {
        esp_lcd_del_dsi_bus((esp_lcd_dsi_bus_handle_t)ctx->dsi_bus);
    }
    if (ctx->ldo) {
        esp_ldo_release_channel((esp_ldo_channel_handle_t)ctx->ldo);
    }
    memset(ctx, 0, sizeof(*ctx));
}

#endif // SOC_MIPI_DSI_SUPPORTED
