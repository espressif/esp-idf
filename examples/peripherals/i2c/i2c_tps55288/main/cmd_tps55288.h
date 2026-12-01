/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include <stdint.h>
#include "tps55288.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Register status, vout, ilimit, output, and reg. */
/* The handle may be NULL when the converter did not ACK. */
/* The sense resistor comes from menuconfig. */
void tps55288_register_console_cmd(tps55288_handle_t handle);

/* Print STATUS with the same fields as the status command. */
void tps55288_log_status(uint8_t status);

#ifdef __cplusplus
}
#endif
