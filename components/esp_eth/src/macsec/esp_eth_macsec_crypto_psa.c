/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_eth_macsec_crypto_psa.c
 * @brief MACsec crypto backend using PSA Crypto API
 *
 * This implementation uses PSA Crypto for GCM-AES operations.
 * PSA provides better security isolation and is recommended when available.
 */

#include "esp_eth_macsec_crypto.h"
#include "esp_log.h"
#include "mbedtls/platform_util.h"
#include "psa/crypto.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

static const char *TAG = "macsec_crypto_psa";

/**
 * @brief Internal PSA Crypto key structure
 */
struct macsec_crypto_key_s {
    psa_key_id_t key_id;    /* PSA key handle */
    size_t key_len;         /* Key length in bytes */
    bool valid;             /* Key is imported and ready */
};

esp_err_t macsec_crypto_key_import(const uint8_t *sak, size_t sak_len, macsec_crypto_key_t **out_key)
{
    if (!out_key) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_key = NULL;
    if (!sak) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sak_len != 16 && sak_len != 32) {
        ESP_LOGE(TAG, "Invalid SAK length: %zu (must be 16 or 32)", sak_len);
        return ESP_ERR_INVALID_ARG;
    }

    /*
     * PSA Crypto has an explicit process-wide initialization contract.
     * Do not rely on an unrelated TLS user to initialize it: MACsec-only
     * configurations can reach this backend without creating any TLS object.
     * psa_crypto_init() is idempotent and may safely be called by each user.
     */
    psa_status_t status = psa_crypto_init();
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_crypto_init failed: %d", (int)status);
        return ESP_FAIL;
    }

    /* Allocate internal context */
    struct macsec_crypto_key_s *ctx = calloc(1, sizeof(struct macsec_crypto_key_s));
    if (!ctx) {
        ESP_LOGE(TAG, "Failed to allocate PSA key context");
        return ESP_ERR_NO_MEM;
    }

    /* Configure key attributes */
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_GCM);
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, sak_len * 8);

    /* Import key */
    status = psa_import_key(&attr, sak, sak_len, &ctx->key_id);
    psa_reset_key_attributes(&attr);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_import_key failed: %d", (int)status);
        free(ctx);
        if (status == PSA_ERROR_INSUFFICIENT_MEMORY) {
            return ESP_ERR_NO_MEM;
        }
        if (status == PSA_ERROR_NOT_SUPPORTED) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        return ESP_FAIL;
    }

    ctx->key_len = sak_len;
    ctx->valid = true;
    ESP_LOGD(TAG, "Key imported: id=%lu, len=%zu", (unsigned long)ctx->key_id, sak_len);

    *out_key = ctx;
    return ESP_OK;
}

void macsec_crypto_key_free(macsec_crypto_key_t *key)
{
    if (!key) {
        return;
    }

    if (key->valid && key->key_id != 0) {
        psa_status_t status = psa_destroy_key(key->key_id);
        if (status != PSA_SUCCESS) {
            ESP_LOGW(TAG, "psa_destroy_key failed: %d", (int)status);
        }
    }

    mbedtls_platform_zeroize(key, sizeof(*key));
    free(key);
}

bool macsec_crypto_key_valid(const macsec_crypto_key_t *key)
{
    return key && key->valid && key->key_id != 0;
}

static bool buffers_overlap(const void *a, size_t a_len, const void *b, size_t b_len)
{
    if (!a || !b || a_len == 0 || b_len == 0) {
        return false;
    }
    uintptr_t a_start = (uintptr_t)a;
    uintptr_t b_start = (uintptr_t)b;
    return a_start <= b_start ? (b_start - a_start) < a_len :
                                (a_start - b_start) < b_len;
}

static bool valid_gcm_args(const uint8_t *iv, size_t iv_len,
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *input, size_t input_len,
                           const uint8_t *tag, size_t tag_len,
                           const uint8_t *output)
{
    return iv && iv_len == 12 && tag && tag_len == 16 &&
           (aad || aad_len == 0) && (input || input_len == 0) &&
           (output || input_len == 0) && input_len <= SIZE_MAX - tag_len;
}

esp_err_t macsec_crypto_gcm_encrypt(macsec_crypto_key_t *key,
                              const uint8_t *iv, size_t iv_len,
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *input, size_t input_len,
                              uint8_t *output, uint8_t *tag, size_t tag_len)
{
    if (!key || !key->valid ||
        !valid_gcm_args(iv, iv_len, aad, aad_len, input, input_len, tag, tag_len, output)) {
        return ESP_ERR_INVALID_ARG;
    }

    /*
     * ESP-IDF enables MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS, so PSA calls must
     * not receive overlapping input/output buffers. The MACsec in-place path
     * necessarily aliases them. Use direct output only for the disjoint,
     * contiguous ciphertext||ICV layout; otherwise stage the PSA output and
     * copy it back after the operation succeeds.
     */
    const uint8_t dummy_in = 0;
    const uint8_t *psa_input = input_len ? input : &dummy_in;
    bool contiguous_output = input_len == 0 || tag == output + input_len;
    bool overlaps = input_len &&
                    buffers_overlap(input, input_len, output, input_len + tag_len);
    uint8_t *tmp = NULL;
    uint8_t *psa_output = input_len ? output : tag;

    if (!contiguous_output || overlaps) {
        tmp = malloc(input_len + tag_len);
        if (!tmp) {
            return ESP_ERR_NO_MEM;
        }
        psa_output = tmp;
    }

    size_t out_len = 0;
    psa_status_t status = psa_aead_encrypt(key->key_id, PSA_ALG_GCM,
                                            iv, iv_len,
                                            aad, aad_len,
                                            psa_input, input_len,
                                            psa_output, input_len + tag_len, &out_len);

    if (status == PSA_SUCCESS && out_len != input_len + tag_len) {
        ESP_LOGE(TAG, "psa_aead_encrypt returned unexpected length: %zu", out_len);
        status = PSA_ERROR_GENERIC_ERROR;
    }
    if (status == PSA_SUCCESS && tmp) {
        if (input_len) {
            memcpy(output, tmp, input_len);
        }
        memcpy(tag, tmp + input_len, tag_len);
    }
    if (tmp) {
        mbedtls_platform_zeroize(tmp, input_len + tag_len);
        free(tmp);
    }

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_aead_encrypt failed: %d", (int)status);
        return status == PSA_ERROR_INSUFFICIENT_MEMORY ? ESP_ERR_NO_MEM : ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t macsec_crypto_gcm_decrypt(macsec_crypto_key_t *key,
                              const uint8_t *iv, size_t iv_len,
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *input, size_t input_len,
                              const uint8_t *tag, size_t tag_len,
                              uint8_t *output)
{
    if (!key || !key->valid ||
        !valid_gcm_args(iv, iv_len, aad, aad_len, input, input_len, tag, tag_len, output)) {
        return ESP_ERR_INVALID_ARG;
    }

    /*
     * psa_aead_decrypt consumes ciphertext||tag as one buffer and, with
     * exclusive-buffer mode enabled by ESP-IDF, cannot write plaintext into
     * overlapping storage. Stage the authenticated input whenever either
     * condition is not met by the caller.
     */
    bool contiguous_input = input_len == 0 || tag == input + input_len;
    bool overlaps = input_len &&
                    buffers_overlap(input, input_len + tag_len, output, input_len);
    uint8_t *tmp = NULL;
    const uint8_t *psa_input = input_len ? input : tag;
    uint8_t dummy_out = 0;
    uint8_t *psa_output = input_len ? output : &dummy_out;

    if (!contiguous_input || overlaps) {
        tmp = malloc(input_len + tag_len);
        if (!tmp) {
            return ESP_ERR_NO_MEM;
        }
        if (input_len) {
            memcpy(tmp, input, input_len);
        }
        memcpy(tmp + input_len, tag, tag_len);
        psa_input = tmp;
    }

    size_t out_len = 0;
    psa_status_t status = psa_aead_decrypt(key->key_id, PSA_ALG_GCM,
                                            iv, iv_len,
                                            aad, aad_len,
                                            psa_input, input_len + tag_len,
                                            psa_output, input_len, &out_len);

    if (tmp) {
        mbedtls_platform_zeroize(tmp, input_len + tag_len);
        free(tmp);
    }

    if (status != PSA_SUCCESS) {
        ESP_LOGD(TAG, "psa_aead_decrypt failed: %d", (int)status);
        if (status == PSA_ERROR_INVALID_SIGNATURE) {
            return ESP_ERR_INVALID_CRC;
        }
        if (status == PSA_ERROR_INSUFFICIENT_MEMORY) {
            return ESP_ERR_NO_MEM;
        }
        return ESP_FAIL;
    }
    if (out_len != input_len) {
        ESP_LOGE(TAG, "psa_aead_decrypt returned unexpected length: %zu", out_len);
        return ESP_FAIL;
    }
    return ESP_OK;
}
