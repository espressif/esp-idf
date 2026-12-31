/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_eth_macsec_crypto_mbedtls.c
 * @brief MACsec crypto backend using mbedTLS GCM API
 *
 * This implementation uses mbedTLS for GCM-AES operations.
 * Fallback when PSA Crypto is not available.
 */

#include "esp_eth_macsec_crypto.h"
#include "esp_log.h"
#include "mbedtls/gcm.h"
#include "mbedtls/platform_util.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

static const char *TAG = "macsec_crypto_mbedtls";

/**
 * @brief Internal mbedTLS crypto key structure
 */
struct macsec_crypto_key_s {
    size_t sak_len;                          /* Key length in bytes */
    mbedtls_gcm_context gcm_ctx_tx;          /* GCM context for TX (encrypt) */
    mbedtls_gcm_context gcm_ctx_rx;          /* GCM context for RX (decrypt) */
    bool initialized;                        /* Contexts are initialized */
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

    /* Allocate internal context */
    struct macsec_crypto_key_s *ctx = calloc(1, sizeof(struct macsec_crypto_key_s));
    if (!ctx) {
        ESP_LOGE(TAG, "Failed to allocate mbedTLS key context");
        return ESP_ERR_NO_MEM;
    }

    /* Initialize GCM contexts */
    mbedtls_gcm_init(&ctx->gcm_ctx_tx);
    mbedtls_gcm_init(&ctx->gcm_ctx_rx);

    /* Set key for TX context */
    int ret = mbedtls_gcm_setkey(&ctx->gcm_ctx_tx, MBEDTLS_CIPHER_ID_AES,
                                  sak, sak_len * 8);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_gcm_setkey (TX) failed: -0x%04X", -ret);
        mbedtls_gcm_free(&ctx->gcm_ctx_tx);
        mbedtls_gcm_free(&ctx->gcm_ctx_rx);
        free(ctx);
        return ESP_FAIL;
    }

    /* Set key for RX context */
    ret = mbedtls_gcm_setkey(&ctx->gcm_ctx_rx, MBEDTLS_CIPHER_ID_AES,
                              sak, sak_len * 8);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_gcm_setkey (RX) failed: -0x%04X", -ret);
        mbedtls_gcm_free(&ctx->gcm_ctx_tx);
        mbedtls_gcm_free(&ctx->gcm_ctx_rx);
        free(ctx);
        return ESP_FAIL;
    }

    ctx->sak_len = sak_len;
    ctx->initialized = true;

    ESP_LOGD(TAG, "Key imported: len=%zu", sak_len);

    *out_key = ctx;
    return ESP_OK;
}

void macsec_crypto_key_free(macsec_crypto_key_t *key)
{
    if (!key) {
        return;
    }

    if (key->initialized) {
        mbedtls_gcm_free(&key->gcm_ctx_tx);
        mbedtls_gcm_free(&key->gcm_ctx_rx);
    }

    mbedtls_platform_zeroize(key, sizeof(*key));
    free(key);
}

bool macsec_crypto_key_valid(const macsec_crypto_key_t *key)
{
    return key && key->initialized && key->sak_len > 0;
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
           (output || input_len == 0);
}

esp_err_t macsec_crypto_gcm_encrypt(macsec_crypto_key_t *key,
                              const uint8_t *iv, size_t iv_len,
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *input, size_t input_len,
                              uint8_t *output, uint8_t *tag, size_t tag_len)
{
    if (!key || !key->initialized ||
        !valid_gcm_args(iv, iv_len, aad, aad_len, input, input_len, tag, tag_len, output)) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint8_t dummy_in = 0;
    uint8_t dummy_out = 0;
    const uint8_t *gcm_input = input_len ? input : &dummy_in;
    uint8_t *gcm_output = input_len ? output : &dummy_out;
    uint8_t *tmp = NULL;

    /* Exact in-place encryption is supported by the legacy GCM API. For any
     * other overlap, stage the ciphertext so backend behavior is deterministic. */
    if (input_len && input != output &&
        buffers_overlap(input, input_len, output, input_len)) {
        tmp = malloc(input_len);
        if (!tmp) {
            return ESP_ERR_NO_MEM;
        }
        gcm_output = tmp;
    }

    int ret = mbedtls_gcm_crypt_and_tag(&key->gcm_ctx_tx, MBEDTLS_GCM_ENCRYPT,
                                         input_len, iv, iv_len,
                                         aad, aad_len,
                                         gcm_input, gcm_output,
                                         tag_len, tag);
    if (ret == 0 && tmp) {
        memcpy(output, tmp, input_len);
    }
    if (tmp) {
        mbedtls_platform_zeroize(tmp, input_len);
        free(tmp);
    }
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_gcm_crypt_and_tag failed: -0x%04X", -ret);
        return ESP_FAIL;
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
    if (!key || !key->initialized ||
        !valid_gcm_args(iv, iv_len, aad, aad_len, input, input_len, tag, tag_len, output)) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint8_t dummy_in = 0;
    uint8_t dummy_out = 0;
    const uint8_t *gcm_input = input_len ? input : &dummy_in;
    uint8_t *gcm_output = input_len ? output : &dummy_out;
    uint8_t *tmp = NULL;

    /*
     * Older supported mbedTLS GCM APIs do not permit exact in-place
     * authenticated decryption. Stage plaintext whenever buffers overlap,
     * then copy only after authentication succeeds.
     */
    if (input_len && buffers_overlap(input, input_len, output, input_len)) {
        tmp = malloc(input_len);
        if (!tmp) {
            return ESP_ERR_NO_MEM;
        }
        gcm_output = tmp;
    }

    int ret = mbedtls_gcm_auth_decrypt(&key->gcm_ctx_rx, input_len,
                                        iv, iv_len,
                                        aad, aad_len,
                                        tag, tag_len,
                                        gcm_input, gcm_output);
    if (ret == 0 && tmp) {
        memcpy(output, tmp, input_len);
    }
    if (tmp) {
        mbedtls_platform_zeroize(tmp, input_len);
        free(tmp);
    }
    if (ret != 0) {
        ESP_LOGD(TAG, "mbedtls_gcm_auth_decrypt failed: -0x%04X", -ret);
        return ret == MBEDTLS_ERR_GCM_AUTH_FAILED ? ESP_ERR_INVALID_CRC : ESP_FAIL;
    }
    return ESP_OK;
}
