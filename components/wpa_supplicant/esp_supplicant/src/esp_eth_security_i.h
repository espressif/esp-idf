/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/* Compatibility forwarding header for supplicant-internal users. The
 * cross-component declaration source lives under esp_private now that the
 * Ethernet security-session owner needs the handler lifecycle fence. */
#include "esp_private/esp_eth_security_handler.h"
