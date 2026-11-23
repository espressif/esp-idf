/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_private/esp_eth_security_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE

esp_err_t esp_eth_security_handler_init(esp_eth_security_ctx_t *security_ctx,
                                        bool enable_eap, bool eap_auto_start,
                                        bool enable_mka);
esp_err_t esp_eth_security_handler_quiesce(esp_eth_security_ctx_t *security_ctx);
esp_err_t esp_eth_security_handler_deinit(esp_eth_security_ctx_t *security_ctx);
bool esp_eth_security_handler_is_active(esp_eth_security_ctx_t *security_ctx);

/* Session teardown fence. These wrappers deliberately keep the supplicant
 * eloop implementation private to wpa_supplicant. */
void esp_eth_security_protocol_dispatch_acquire(void);
void esp_eth_security_protocol_dispatch_release(void);

#endif

#ifdef __cplusplus
}
#endif
