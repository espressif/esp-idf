/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "esp_eth_driver.h"
#include "esp_eth_security.h"
#include "esp_private/esp_eth_security_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE

/**
 * @brief Initialize unified Ethernet security event handler
 *
 * This initializes the handler that manages deferred EAPOL dispatch to
 * EAP and MKA via eloop. It registers for link events and handles
 * auto-start of security protocols on link up.
 *
 * @param security_ctx Security context from esp_eth_security_init()
 * @param enable_eap Enable 802.1X EAP authentication
 * @param eap_auto_start Auto-start EAP on link up (only if enable_eap is true)
 * @param enable_mka Enable MKA
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: out of memory
 */
esp_err_t esp_eth_security_handler_init(esp_eth_security_ctx_t *security_ctx,
                                        bool enable_eap, bool eap_auto_start,
                                        bool enable_mka);

/**
 * @brief Deinitialize the unified handler for one security context
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_STATE: not initialized
 */
esp_err_t esp_eth_security_handler_quiesce(esp_eth_security_ctx_t *security_ctx);
esp_err_t esp_eth_security_handler_deinit(esp_eth_security_ctx_t *security_ctx);

/**
 * @brief Check if the Ethernet security handler is active for a context
 *
 * @return true if security handler is initialized and active
 */
bool esp_eth_security_handler_is_active(esp_eth_security_ctx_t *security_ctx);

#endif /* CONFIG_ETH_802_1X_ENABLE || CONFIG_ETH_MACSEC_MKA_ENABLE */

#ifdef __cplusplus
}
#endif
