/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

/**
 * @note This header exposes implementation-level pieces used by the unified
 * Ethernet security session and low-level tests. Normal applications should
 * use esp_eth_security_session.h so one owner controls EAP/MKA/SecY lifetime.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_eth_driver.h"
#if CONFIG_ETH_MACSEC_MKA_ENABLE
#include "esp_private/esp_eth_security_internal.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_MACSEC_MKA_ENABLE

#define ESP_ETH_MKA_MAX_KEY_LEN 32

typedef struct {
    uint8_t cak[ESP_ETH_MKA_MAX_KEY_LEN];
    size_t cak_len;
    uint8_t ckn[ESP_ETH_MKA_MAX_KEY_LEN];
    size_t ckn_len;
} esp_eth_mka_psk_t;

/**
 * @brief MACsec policy setting
 */
typedef enum {
    /* Zero is intentionally invalid so a zero-initialized private config
     * cannot silently select a protection policy. */
    ESP_ETH_MACSEC_POLICY_SHOULD_SECURE = 1, /*!< Secure outgoing frames (integrity only) */
    ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT,    /*!< Secure outgoing frames with encryption */
} esp_eth_macsec_policy_t;

/**
 * @brief MKA configuration
 *
 * Create one configuration per Ethernet interface after esp_eth_security_init().
 */
typedef struct {
    esp_eth_handle_t eth_handle;         /*!< Ethernet driver handle */
    esp_eth_security_ctx_t *security_ctx; /*!< Security layer context */
    esp_eth_macsec_policy_t policy;      /*!< MACsec policy */
    uint8_t actor_priority;              /*!< KaY actor priority (lower = higher priority, default: 255) */
    uint16_t port;                       /*!< Port identifier (default: 1) */
    bool replay_protect;                 /*!< Enable replay protection (default: true) */
    uint32_t replay_window;              /*!< Replay window size (default: 0) */
    bool include_icv_indicator;          /*!< Include ICV indicator in MKPDUs (default: false) */
} esp_eth_mka_config_t;

/**
 * @brief Default MKA configuration
 */
#define ESP_ETH_MKA_DEFAULT_CONFIG() {                   \
    .eth_handle = NULL,                                  \
    .security_ctx = NULL,                                \
    .policy = ESP_ETH_MACSEC_POLICY_SHOULD_ENCRYPT,      \
    .actor_priority = 255,                               \
    .port = 1,                                           \
    .replay_protect = true,                              \
    .replay_window = 0,                                  \
    .include_icv_indicator = false,                      \
}

/**
 * @brief Initialize MKA (MACsec Key Agreement) for Ethernet
 *
 * This initializes the MKA protocol (IEEE 802.1X-2010 KaY) for the specified
 * Ethernet interface. MKA handles secure key distribution for MACsec.
 *
 * In PSK mode, the unified security handler starts MKA on link-up. In
 * EAP-derived mode, MKA starts after successful EAP key derivation.
 *
 * @param[in] config MKA configuration
 * @param[in] psk    Pre-shared key (CAK/CKN), NULL for EAP mode
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid configuration
 *      - ESP_ERR_NO_MEM: out of memory
 *      - ESP_ERR_INVALID_STATE: already initialized
 */
esp_err_t esp_eth_mka_init(const esp_eth_mka_config_t *config,
                           const esp_eth_mka_psk_t *psk);

/**
 * @brief Deinitialize MKA
 *
 * Stops MKA and cleans up all resources.
 *
 * @param[in] eth_handle Ethernet driver handle
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid handle
 *      - ESP_ERR_INVALID_STATE: not initialized
 */
esp_err_t esp_eth_mka_deinit(esp_eth_handle_t eth_handle);

/**
 * @brief Set PSK on already-initialized MKA
 *
 * Configure a PSK before the MKA participant is active.
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] psk Typed CAK/CKN configuration
 *
 * @return
 *      - ESP_OK: success, MKA will start if link is up
 *      - ESP_ERR_INVALID_ARG: invalid parameters
 *      - ESP_ERR_INVALID_STATE: MKA not initialized
 */
esp_err_t esp_eth_mka_set_psk(esp_eth_handle_t eth_handle,
                              const esp_eth_mka_psk_t *psk);

/**
 * @brief Set MACsec policy on already-initialized MKA
 *
 * Use this to configure the MACsec policy (integrity only vs encryption)
 * before starting MKA. Must be called before esp_eth_start().
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] policy MACsec policy to use
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid parameters
 *      - ESP_ERR_INVALID_STATE: MKA not initialized
 */
esp_err_t esp_eth_mka_set_policy(esp_eth_handle_t eth_handle, esp_eth_macsec_policy_t policy);

/**
 * @brief Check if MKA is initialized for an Ethernet interface
 *
 * @param[in] eth_handle Ethernet driver handle
 * @return true if MKA is initialized for @p eth_handle
 */
bool esp_eth_mka_is_initialized(esp_eth_handle_t eth_handle);

/**
 * @brief Non-secret runtime status used by diagnostics and qualification.
 *
 * This intentionally excludes CAK/CKN/SAK, MI, packet contents, and other
 * key-derived material.
 */
typedef struct {
    bool initialized;
    bool active;
    bool kay_active;
    bool authenticated;
    bool secured;
    bool failed;
    bool is_key_server;
    bool principal;
    bool elected;
    bool protect_frames;
    bool encrypt;
    uint8_t actor_priority;
    uint8_t key_server_priority;
    uint32_t received_keys;
    size_t live_peers;
    size_t potential_peers;
    bool rx_sc_created;
    bool tx_sc_created;
    uint8_t rx_sa_created_mask;
    uint8_t tx_sa_created_mask;
    uint8_t rx_sa_enabled_mask;
    uint8_t tx_sa_enabled_mask;
} esp_eth_mka_runtime_status_t;

/**
 * @brief Get a non-secret MKA/SecY runtime snapshot.
 */
esp_err_t esp_eth_mka_get_runtime_status(esp_eth_handle_t eth_handle,
                                         esp_eth_mka_runtime_status_t *status);

#endif /* CONFIG_ETH_MACSEC_MKA_ENABLE */

#ifdef __cplusplus
}
#endif
