/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PPA_TEST_DPI_H_RES  720
#define PPA_TEST_DPI_V_RES  1280

#if SOC_MIPI_DSI_SUPPORTED

typedef struct {
    void *ldo;
    void *dsi_bus;
    void *panel;
    void *scanout_fb;   /*!< Frame buffer kept under live DPI scanout */
    void *draw_fb;      /*!< Second frame buffer, used as the PPA destination */
    size_t fb_size;
} ppa_test_dpi_scanout_t;

/**
 * @brief Power the DSI PHY and start continuous DPI scanout of one frame buffer.
 *
 * @return true on success
 */
bool ppa_test_dpi_scanout_start(ppa_test_dpi_scanout_t *ctx);

void ppa_test_dpi_scanout_stop(ppa_test_dpi_scanout_t *ctx);

#endif // SOC_MIPI_DSI_SUPPORTED

#ifdef __cplusplus
}
#endif
