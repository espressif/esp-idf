/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>

/**
 * ESP-TEE size metrics app.
 *
 * The TEE image is built from the esp_tee subproject and depends only on the
 * sdkconfig, so this REE app stays minimal and source-frozen. Any size change
 * is attributable to SDK changes, not application code changes.
 */

void app_main(void)
{
    printf("esp_tee size_metrics app_main started\n");
}
