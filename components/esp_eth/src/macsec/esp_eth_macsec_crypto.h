/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_eth_macsec_crypto.h
 * @brief Internal MACsec crypto backend abstraction
 *
 * This header defines the crypto interface used by esp_eth_macsec.c.
 * Implementations are provided by either:
 *   - esp_eth_macsec_crypto_psa.c (PSA Crypto API)
 *   - esp_eth_macsec_crypto_mbedtls.c (mbedTLS GCM API)
 *
 * The backend is selected automatically from the pinned mbedTLS major
 * version: PSA Crypto for mbedTLS 4, legacy mbedTLS GCM for older versions.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opaque crypto key structure (backend-specific)
 */
typedef struct macsec_crypto_key_s macsec_crypto_key_t;

/**
 * @brief Import a key and create a crypto key handle
 *
 * Allocates and initializes a backend-specific key structure.
 *
 * @param[in]  sak      Secure Association Key (16 or 32 bytes)
 * @param[in]  sak_len  Length of SAK in bytes
 * @param[out] out_key  Pointer to store the created key handle
 *
 * @return
 *      - ESP_OK: success
 *      - ESP_ERR_INVALID_ARG: invalid arguments
 *      - ESP_ERR_NO_MEM: memory allocation failed
 *      - ESP_ERR_NOT_SUPPORTED: requested key size is unavailable
 *      - ESP_FAIL: crypto backend error
 */
esp_err_t macsec_crypto_key_import(const uint8_t *sak, size_t sak_len, macsec_crypto_key_t **out_key);


/**
 * @brief Free crypto key resources
 *
 * Securely clears key material and releases any backend resources.
 *
 * @param key Pointer to key structure
 */
void macsec_crypto_key_free(macsec_crypto_key_t *key);

/**
 * @brief Check if key is valid and ready for use
 *
 * @param key Pointer to key structure
 * @return true if key has been imported and is ready
 */
bool macsec_crypto_key_valid(const macsec_crypto_key_t *key);

/**
 * @brief GCM-AES encrypt with authentication tag
 *
 * Encrypts plaintext and generates authentication tag (ICV).
 * For MACsec Integrity-Only mode, input_len can be 0 (only AAD authenticated).
 *
 * @param key Pointer to valid key
 * @param iv Initialization vector (12 bytes for MACsec: SCI || PN)
 * @param iv_len IV length (must be 12 for MACsec)
 * @param aad Additional Authenticated Data (DA+SA+SecTAG)
 * @param aad_len AAD length
 * @param input Plaintext to encrypt (NULL allowed if input_len=0)
 * @param input_len Plaintext length
 * @param output Ciphertext output buffer (same size as input). Exact in-place
 *               operation is supported; backends may use bounded temporary
 *               storage when their native API forbids overlapping buffers.
 * @param tag Authentication tag output (16 bytes for MACsec ICV)
 * @param tag_len Tag length (must be 16 for MACsec)
 * @return ESP_OK on success, ESP_ERR_NO_MEM on staging allocation failure,
 *         ESP_ERR_INVALID_ARG for invalid arguments, or ESP_FAIL for a backend error
 */
esp_err_t macsec_crypto_gcm_encrypt(macsec_crypto_key_t *key,
                              const uint8_t *iv, size_t iv_len,
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *input, size_t input_len,
                              uint8_t *output, uint8_t *tag, size_t tag_len);

/**
 * @brief GCM-AES decrypt with authentication verification
 *
 * Verifies authentication tag and decrypts ciphertext.
 *
 * @param key Pointer to valid key
 * @param iv Initialization vector (12 bytes)
 * @param iv_len IV length
 * @param aad Additional Authenticated Data
 * @param aad_len AAD length
 * @param input Ciphertext to decrypt
 * @param input_len Ciphertext length (excludes tag)
 * @param tag Authentication tag to verify (16 bytes)
 * @param tag_len Tag length
 * @param output Plaintext output buffer. Exact in-place operation is
 *               supported; backends may use temporary storage when required
 *               by the native crypto API.
 * @return ESP_OK on success, ESP_ERR_INVALID_CRC for authentication failure,
 *         ESP_ERR_NO_MEM on staging allocation failure, ESP_ERR_INVALID_ARG
 *         for invalid arguments, or ESP_FAIL for another backend error
 */
esp_err_t macsec_crypto_gcm_decrypt(macsec_crypto_key_t *key,
                              const uint8_t *iv, size_t iv_len,
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *input, size_t input_len,
                              const uint8_t *tag, size_t tag_len,
                              uint8_t *output);

#ifdef __cplusplus
}
#endif
