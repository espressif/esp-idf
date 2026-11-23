/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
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
#if CONFIG_ETH_802_1X_ENABLE
#include "esp_private/esp_eth_security_internal.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_802_1X_ENABLE

/**
 * @brief EAP-TTLS Phase 2 authentication methods
 */
typedef enum {
    ESP_ETH_EAP_TTLS_PHASE2_MSCHAPV2 = 0, /*!< MSCHAPv2 */
    ESP_ETH_EAP_TTLS_PHASE2_MSCHAP,   /*!< MSCHAP */
    ESP_ETH_EAP_TTLS_PHASE2_PAP,      /*!< PAP */
    ESP_ETH_EAP_TTLS_PHASE2_CHAP,     /*!< CHAP */
} esp_eth_eap_ttls_phase2_t;

typedef enum {
    ESP_ETH_EAP_METHOD_TLS  = 1U << 0,
    ESP_ETH_EAP_METHOD_PEAP = 1U << 1,
    ESP_ETH_EAP_METHOD_TTLS = 1U << 2,
    ESP_ETH_EAP_METHOD_ALL  = ESP_ETH_EAP_METHOD_TLS |
                              ESP_ETH_EAP_METHOD_PEAP |
                              ESP_ETH_EAP_METHOD_TTLS,
} esp_eth_eap_method_t;

/**
 * @brief Ethernet EAP client configuration
 */
typedef struct {
    esp_eth_handle_t eth_handle;          /*!< Ethernet driver handle */
    esp_eth_security_ctx_t *security_ctx;  /*!< Matching security implementation context */
    bool auto_start_on_connect;       /*!< Automatically start auth when link comes up */
    uint32_t auth_timeout_ms;         /*!< Authentication timeout in milliseconds (default: 30000) */
    uint32_t max_retries;             /*!< Maximum number of auth retries (default: 3) */
    uint32_t reauth_period_sec;       /*!< Re-authentication period in seconds (0 = disabled) */
    uint32_t allowed_methods;         /*!< ESP_ETH_EAP_METHOD_* mask; 0 = all supported methods */
} esp_eth_eap_config_t;

/**
 * @brief Default Ethernet EAP configuration
 */
#define ESP_ETH_EAP_DEFAULT_CONFIG() { \
    .eth_handle = NULL,               \
    .security_ctx = NULL,             \
    .auto_start_on_connect = true,    \
    .auth_timeout_ms = 30000,         \
    .max_retries = 3,                 \
    .reauth_period_sec = 0,           \
    .allowed_methods = ESP_ETH_EAP_METHOD_ALL, \
}

/**
 * @brief Initialize Ethernet EAP client
 *
 * This function initializes the 802.1X EAP client for the specified Ethernet interface.
 * It sets up the EAP state machine and registers for Ethernet events.
 *
 * @param[in] config Pointer to EAP configuration
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid configuration
 *      - ESP_ERR_NO_MEM: out of memory
 *      - ESP_ERR_INVALID_STATE: already initialized
 */
esp_err_t esp_eth_eap_init(const esp_eth_eap_config_t *config);

/**
 * @brief Deinitialize Ethernet EAP client
 *
 * Cleans up all resources associated with the EAP client for the specified Ethernet handle.
 *
 * @param[in] eth_handle Ethernet driver handle
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid handle
 *      - ESP_ERR_INVALID_STATE: not initialized
 */
esp_err_t esp_eth_eap_deinit(esp_eth_handle_t eth_handle);

/**
 * @brief Start 802.1X authentication
 *
 * Initiates the EAP authentication process by sending EAPOL-Start.
 * Authentication progress is reported through ETH_SECURITY_EVENT.
 *
 * @param[in] eth_handle Ethernet driver handle
 *
 * @return
 *      - ESP_OK: authentication started
 *      - ESP_ERR_INVALID_ARG: invalid handle
 *      - ESP_ERR_INVALID_STATE: not initialized or link is down
 */
esp_err_t esp_eth_eap_start(esp_eth_handle_t eth_handle);

/**
 * @brief Stop 802.1X authentication and send EAPOL-Logoff
 *
 * Terminates the current authentication session.
 *
 * @param[in] eth_handle Ethernet driver handle
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid handle
 */
esp_err_t esp_eth_eap_stop(esp_eth_handle_t eth_handle);

/**
 * @brief Get current authentication status
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[out] state Pointer to store current port authorization state
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 */
esp_err_t esp_eth_eap_get_status(esp_eth_handle_t eth_handle, esp_eth_port_auth_state_t *state);

/**
 * @brief Set re-authentication period
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] seconds Re-auth period in seconds (0 to disable)
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid handle
 */
esp_err_t esp_eth_eap_set_reauth_period(esp_eth_handle_t eth_handle, uint32_t seconds);

/* ============== Credential Configuration ============== */

/**
 * @brief Set EAP identity (anonymous identity for tunneled methods)
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] identity Identity string
 * @param[in] len Length of identity (or -1 if null-terminated)
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: out of memory
 */
esp_err_t esp_eth_eap_set_identity(esp_eth_handle_t eth_handle, const uint8_t *identity, int len);

/**
 * @brief Set EAP username (for PEAP/TTLS inner authentication)
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] username Username string
 * @param[in] len Length of username (or -1 if null-terminated)
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: out of memory
 */
esp_err_t esp_eth_eap_set_username(esp_eth_handle_t eth_handle, const uint8_t *username, int len);

/**
 * @brief Set EAP password (for PEAP/TTLS inner authentication)
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] password Password string
 * @param[in] len Length of password (or -1 if null-terminated)
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: out of memory
 */
esp_err_t esp_eth_eap_set_password(esp_eth_handle_t eth_handle, const uint8_t *password, int len);

/**
 * @brief Set CA certificate for server verification
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] ca_cert PEM-encoded CA certificate
 * @param[in] len Length of certificate excluding any terminator (or -1 if
 *                null-terminated). Embedded NUL bytes are rejected.
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: out of memory
 */
esp_err_t esp_eth_eap_set_ca_cert(esp_eth_handle_t eth_handle, const uint8_t *ca_cert, int len);

/**
 * @brief Set exact expected EAP server FQDN
 *
 * Ethernet EAP requires both a trusted CA and an expected server domain.
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] domain Exact expected FQDN
 * @param[in] len Length of domain excluding any terminator (or -1 if NUL-terminated).
 *                Embedded NUL bytes are rejected.
 *
 * @return ESP_OK on success or an esp_err_t failure code
 */
esp_err_t esp_eth_eap_set_server_domain(esp_eth_handle_t eth_handle,
                                        const char *domain, int len);

/**
 * @brief Set client certificate and private key (for EAP-TLS)
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] client_cert PEM-encoded client certificate
 * @param[in] cert_len Length of certificate excluding any terminator (or -1 if
 *                     null-terminated). Embedded NUL bytes are rejected.
 * @param[in] private_key PEM-encoded private key
 * @param[in] key_len Length of private key excluding any terminator (or -1 if
 *                    null-terminated). Embedded NUL bytes are rejected.
 * @param[in] key_password Password for encrypted private key (NULL if not encrypted)
 * @param[in] password_len Length of password excluding any terminator (or -1 if
 *                         null-terminated). Embedded NUL bytes are rejected.
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: out of memory
 */
esp_err_t esp_eth_eap_set_client_cert(esp_eth_handle_t eth_handle,
                                      const uint8_t *client_cert, int cert_len,
                                      const uint8_t *private_key, int key_len,
                                      const uint8_t *key_password, int password_len);

/**
 * @brief Set EAP-TTLS Phase 2 authentication method
 *
 * @param[in] eth_handle Ethernet driver handle
 * @param[in] phase2 Phase 2 method
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 */
esp_err_t esp_eth_eap_set_ttls_phase2(esp_eth_handle_t eth_handle, esp_eth_eap_ttls_phase2_t phase2);

/* ============== Clear Credentials ============== */
/* Note: Calling any set_* function with NULL/0 length will clear that credential. */

/**
 * @brief Clear all EAP credentials
 *
 * Clears identity, username, password, CA cert, and client cert.
 *
 * @param[in] eth_handle Ethernet driver handle
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid handle
 */
esp_err_t esp_eth_eap_clear_credentials(esp_eth_handle_t eth_handle);

#endif /* CONFIG_ETH_802_1X_ENABLE */

#ifdef __cplusplus
}
#endif
