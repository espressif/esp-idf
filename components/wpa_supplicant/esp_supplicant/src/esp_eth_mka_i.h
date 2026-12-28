/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

/**
 * @file esp_eth_mka_i.h
 * @brief Internal MKA API (not for application use)
 *
 * These functions are used internally by the security handler, EAP client,
 * and L2 adapter. Applications should not use these directly.
 */

#include "esp_err.h"
#include "esp_eth_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_MACSEC_MKA_ENABLE

/**
 * @brief Start MKA with stored PSK on PHY link up
 *
 * Called by security handler when PHY link comes up.
 * Uses the PSK stored during esp_eth_mka_init().
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_STATE: MKA not initialized or no PSK configured
 */
esp_err_t esp_eth_mka_start(esp_eth_handle_t eth_handle);

/**
 * @brief Stop MKA session
 *
 * Called by security handler when PHY link goes down.
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_STATE: MKA not running
 */
esp_err_t esp_eth_mka_stop(esp_eth_handle_t eth_handle);

/**
 * @brief Return true when this MKA instance owns a configured PSK CAK/CKN
 */
bool esp_eth_mka_has_psk(esp_eth_handle_t eth_handle);

/**
 * @brief EAPoL RX handler for MKA/EAP dispatch
 *
 * Called by the unified Ethernet security EtherType dispatcher.
 * Dispatches to MKA or EAP based on EAPoL packet type.
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] frame EAPoL frame data (includes Ethernet header)
 * @param[in] len Frame length
 * @param[in] priv Private context (unused)
 */
void esp_eth_eapol_rx_handler(esp_eth_handle_t eth_handle,
                              const uint8_t *frame,
                              size_t len,
                              void *priv);

/**
 * @brief Notify MKA of successful EAP authentication
 *
 * Called by the EAP client when authentication succeeds.
 * Derives CAK/CKN from the MSK and creates the MKA participant.
 *
 * @param[in] msk Master Session Key from EAP
 * @param[in] msk_len MSK length (typically 64 bytes)
 * @param[in] peer_addr Authenticator MAC address
 * @param[in] session_id EAP session ID (required, non-empty)
 * @param[in] session_id_len Session ID length
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_INVALID_STATE: MKA not initialized
 */
esp_err_t esp_eth_mka_notify_eap_success(esp_eth_handle_t eth_handle,
                                         const uint8_t *msk, size_t msk_len,
                                         const uint8_t *peer_addr,
                                         const uint8_t *session_id, size_t session_id_len);

/**
 * @brief Close an EAP-derived MKA participant before EAP reauthentication
 *
 * This is a no-op for PSK-backed MKA. For EAP-derived MKA it destroys the old
 * KaY/CP participant and withdraws SC/SA readiness before the new EAP exchange.
 */
esp_err_t esp_eth_mka_notify_eap_reauth_start(esp_eth_handle_t eth_handle);

/**
 * @brief Resolve the Ethernet handle owned by an MKA context
 */
esp_eth_handle_t esp_mka_get_eth_handle_from_ctx(void *mka_ctx);

#endif /* CONFIG_ETH_MACSEC_MKA_ENABLE */

#ifdef __cplusplus
}
#endif
