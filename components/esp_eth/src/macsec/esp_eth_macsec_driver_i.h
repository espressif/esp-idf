/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_eth_macsec_driver_i.h
 * @brief Internal MACsec software-driver contract
 *
 * This header keeps the low-level operations factored behind one internal
 * table, but this PR intentionally supports the built-in software SecY only.
 * A future hardware-offload implementation must first define a genuinely
 * opaque context ABI rather than reusing software-context storage.
 */

#pragma once

#include "esp_err.h"
#include "esp_private/esp_eth_macsec_internal.h"  /* For esp_eth_macsec_stats_t */

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ETH_MACSEC_ENABLE

/**
 * @brief MACsec driver type
 */
typedef enum {
    ESP_ETH_MACSEC_DRIVER_SW = 0,  /*!< Software SecY driver */
} esp_eth_macsec_driver_type_t;

/* Forward declaration */
typedef struct esp_eth_macsec_driver_ctx esp_eth_macsec_driver_ctx_t;

/**
 * @brief MACsec software-driver operations
 *
 * Kept as an internal operation table so the software SecY is structurally
 * separated from the public API. It is not a hardware-offload ABI.
 */
/**
 * @brief MACsec direction for SA configuration
 */
typedef enum {
    ESP_ETH_MACSEC_DIR_TX = 1,    /*!< Transmit direction */
    ESP_ETH_MACSEC_DIR_RX = 2,    /*!< Receive direction */
} esp_eth_macsec_direction_t;

typedef struct esp_eth_macsec_driver_ops {
    /**
     * @brief Initialize MACsec driver
     *
     * @param[in] cipher Cipher suite to use
     * @param[out] out_ctx Driver context (allocated by driver)
     * @return ESP_OK on success
     */
    esp_err_t (*init)(esp_eth_macsec_cipher_t cipher, esp_eth_macsec_driver_ctx_t **out_ctx);

    /**
     * @brief Deinitialize MACsec driver
     *
     * @param[in] ctx Driver context
     * @return ESP_OK on success
     */
    esp_err_t (*deinit)(esp_eth_macsec_driver_ctx_t *ctx);

    /**
     * @brief Configure Secure Association (SA)
     *
     * Sets SAK, SCI, AN, and other parameters for the specified direction(s).
     *
     * @param[in] ctx       Driver context
     * @param[in] sa        Secure Association parameters
     * @param[in] dir       Direction to configure (TX, RX, or BOTH)
     * @return ESP_OK on success
     */
    esp_err_t (*config_sa)(esp_eth_macsec_driver_ctx_t *ctx, const esp_eth_macsec_sa_t *sa, esp_eth_macsec_direction_t dir);

    /**
     * @brief Enable or disable a previously created SA without deleting it
     */
    esp_err_t (*set_sa_enabled)(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                                esp_eth_macsec_direction_t dir, bool enabled);

    /**
     * @brief Delete a disabled SA and retire its resources after in-flight users drain
     */
    esp_err_t (*delete_sa)(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                           esp_eth_macsec_direction_t dir);

    /**
     * @brief Read/write the per-SA packet-number state
     */
    esp_err_t (*get_sa_pn)(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                           esp_eth_macsec_direction_t dir, uint32_t *pn);
    esp_err_t (*set_sa_pn)(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                           esp_eth_macsec_direction_t dir, uint32_t pn);

    /**
     * @brief Enable/disable replay protection
     *
     * @param[in] ctx Driver context
     * @param[in] enable Enable replay protection
     * @param[in] window Replay window size
     * @return ESP_OK on success
     */
    esp_err_t (*set_replay_protect)(esp_eth_macsec_driver_ctx_t *ctx, bool enable, uint32_t window);

    /**
     * @brief Encrypt frame (in-place)
     *
     * @param[in] ctx Driver context
     * @param[in,out] frame Frame buffer (must have 32-byte headroom)
     * @param[in] input_len Original frame length
     * @param[out] out_len Encrypted frame length
     * @return ESP_OK on success
     */
    esp_err_t (*encrypt)(esp_eth_macsec_driver_ctx_t *ctx,
                         uint8_t *frame, size_t input_len,
                         size_t *out_len);

    /**
     * @brief Decrypt frame (in-place)
     *
     * @param[in] ctx Driver context
     * @param[in,out] frame MACsec frame to decrypt
     * @param[in] input_len Frame length
     * @param[out] out_len Decrypted frame length
     * @return ESP_OK on success, ESP_ERR_INVALID_CRC on auth failure
     */
    esp_err_t (*decrypt)(esp_eth_macsec_driver_ctx_t *ctx,
                         uint8_t *frame, size_t input_len,
                         size_t *out_len);

    /**
     * @brief Encrypt a frame to separate buffer (TX path)
     *
     * @param[in] ctx Driver context
     * @param[in] frame Original Ethernet frame
     * @param[in] frame_len Frame length
     * @param[out] out_frame Output buffer for MACsec frame
     * @param[out] out_len Output frame length
     * @return ESP_OK on success
     */
    esp_err_t (*encrypt_copy)(esp_eth_macsec_driver_ctx_t *ctx,
                              const uint8_t *frame, size_t frame_len,
                              uint8_t *out_frame, size_t *out_len);

    /**
     * @brief Decrypt a frame to separate buffer (RX path)
     *
     * @param[in] ctx Driver context
     * @param[in] frame MACsec frame
     * @param[in] frame_len Frame length
     * @param[out] out_frame Output buffer for decrypted frame
     * @param[out] out_len Output frame length
     * @return ESP_OK on success, ESP_ERR_INVALID_CRC on auth failure
     */
    esp_err_t (*decrypt_copy)(esp_eth_macsec_driver_ctx_t *ctx,
                              const uint8_t *frame, size_t frame_len,
                              uint8_t *out_frame, size_t *out_len);

    /**
     * @brief Get statistics
     *
     * @param[in] ctx Driver context
     * @param[out] stats Statistics structure
     * @return ESP_OK on success
     */
    esp_err_t (*get_stats)(esp_eth_macsec_driver_ctx_t *ctx, esp_eth_macsec_stats_t *stats);
} esp_eth_macsec_driver_ops_t;

/**
 * @brief MACsec driver descriptor
 */
typedef struct {
    esp_eth_macsec_driver_type_t type;  /*!< Driver type */
    const char *name;                    /*!< Driver name for logging */
    esp_eth_macsec_driver_ops_t ops;    /*!< Driver operations */
} esp_eth_macsec_driver_t;

/**
 * @brief Get the built-in software MACsec driver
 */
const esp_eth_macsec_driver_t *esp_eth_macsec_get_sw_driver(void);

#endif /* CONFIG_ETH_MACSEC_ENABLE */

#ifdef __cplusplus
}
#endif
