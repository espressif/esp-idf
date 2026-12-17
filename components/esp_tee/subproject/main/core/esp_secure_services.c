/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdarg.h>

#include "esp_err.h"
#include "esp_fault.h"
#include "soc/soc_caps.h"

#if SOC_AES_SUPPORTED
#include "aes/esp_aes.h"
#endif
#if SOC_SHA_SUPPORTED
#include "hal/sha_hal.h"
#include "sha/sha_core.h"
#endif
#if SOC_HMAC_SUPPORTED
#include "esp_hmac.h"
#endif
#if SOC_DIG_SIGN_SUPPORTED
#include "esp_ds.h"
#endif
#if SOC_ECC_SUPPORTED
#include "ecc_impl.h"
#endif
#include "psa/initial_attestation.h"
#include "esp_crypto_periph_clk.h"
#include "nvs.h"

#include "esp_tee.h"
#include "esp_tee_memory_utils.h"
#include "esp_tee_aes_intr.h"

#include "esp_tee_sec_storage.h"
#include "esp_tee_ota_ops.h"
#include "esp_attestation.h"

#include "sdkconfig.h"

static __attribute__((unused)) const char *TAG = "esp_tee_sec_srv";

void _ss_invalid_secure_service(void)
{
    assert(0);
}

/* ---------------------------------------------- AES ------------------------------------------------- */

#if SOC_AES_SUPPORTED
void _ss_esp_aes_intr_alloc(void)
{
    esp_tee_aes_intr_alloc();
}

int _ss_esp_aes_crypt_cbc(esp_aes_context *ctx,
                          int mode,
                          size_t length,
                          unsigned char iv[16],
                          const unsigned char *input,
                          unsigned char *output)
{
    bool valid_addr = (esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                       esp_tee_buf_in_ree(iv, 16) &&
                       esp_tee_buf_in_ree(input, length) &&
                       esp_tee_buf_in_ree(output, length));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_cbc(&ctx_local, mode, length, iv, input, output);
}

int _ss_esp_aes_crypt_cfb128(esp_aes_context *ctx,
                             int mode,
                             size_t length,
                             size_t *iv_off,
                             unsigned char iv[16],
                             const unsigned char *input,
                             unsigned char *output)
{
    bool valid_addr = (esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                       esp_tee_buf_in_ree(iv_off, sizeof(size_t)) &&
                       esp_tee_buf_in_ree(iv, 16) &&
                       esp_tee_buf_in_ree(input, length) &&
                       esp_tee_buf_in_ree(output, length));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_cfb128(&ctx_local, mode, length, iv_off, iv, input, output);
}

int _ss_esp_aes_crypt_cfb8(esp_aes_context *ctx,
                           int mode,
                           size_t length,
                           unsigned char iv[16],
                           const unsigned char *input,
                           unsigned char *output)
{
    bool valid_addr = (esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                       esp_tee_buf_in_ree(iv, 16) &&
                       esp_tee_buf_in_ree(input, length) &&
                       esp_tee_buf_in_ree(output, length));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_cfb8(&ctx_local, mode, length, iv, input, output);
}

int _ss_esp_aes_crypt_ctr(esp_aes_context *ctx,
                          size_t length,
                          size_t *nc_off,
                          unsigned char nonce_counter[16],
                          unsigned char stream_block[16],
                          const unsigned char *input,
                          unsigned char *output)
{
    bool valid_addr = (esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                       esp_tee_buf_in_ree(nc_off, sizeof(size_t)) &&
                       esp_tee_buf_in_ree(nonce_counter, 16) &&
                       esp_tee_buf_in_ree(stream_block, 16) &&
                       esp_tee_buf_in_ree(input, length) &&
                       esp_tee_buf_in_ree(output, length));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_ctr(&ctx_local, length, nc_off, nonce_counter, stream_block, input, output);
}

int _ss_esp_aes_crypt_ecb(esp_aes_context *ctx,
                          int mode,
                          const unsigned char input[16],
                          unsigned char output[16])
{
    bool valid_addr = (esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                       esp_tee_buf_in_ree(input, 16) &&
                       esp_tee_buf_in_ree(output, 16));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_ecb(&ctx_local, mode, input, output);
}

int _ss_esp_aes_crypt_ofb(esp_aes_context *ctx,
                          size_t length,
                          size_t *iv_off,
                          unsigned char iv[16],
                          const unsigned char *input,
                          unsigned char *output)
{
    bool valid_addr = (esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                       esp_tee_buf_in_ree(iv_off, sizeof(size_t)) &&
                       esp_tee_buf_in_ree(iv, 16) &&
                       esp_tee_buf_in_ree(input, length) &&
                       esp_tee_buf_in_ree(output, length));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_ofb(&ctx_local, length, iv_off, iv, input, output);
}
#endif

/* ---------------------------------------------- SHA ------------------------------------------------- */

#if SOC_SHA_SUPPORTED
static size_t get_sha_digest_size(esp_sha_type sha_type)
{
    switch (sha_type) {
    case SHA1: return 20;
    case SHA2_224: return 28;
    case SHA2_256: return 32;
#if SOC_SHA_SUPPORT_SHA384
    case SHA2_384: return 48;
#endif
#if SOC_SHA_SUPPORT_SHA512
    case SHA2_512: return 64;
#endif
    default: return 0;
    }
}

static size_t get_sha_state_size(esp_sha_type sha_type)
{
    switch (sha_type) {
    case SHA1: return 20;
    case SHA2_224:
    case SHA2_256: return 32;
#if SOC_SHA_SUPPORT_SHA384
    case SHA2_384: return 64;
#endif
#if SOC_SHA_SUPPORT_SHA512
    case SHA2_512: return 64;
#endif
    default: return 0;
    }
}

static size_t get_sha_block_size(esp_sha_type sha_type)
{
    switch (sha_type) {
    case SHA1:
    case SHA2_224:
    case SHA2_256: return 64;
#if SOC_SHA_SUPPORT_SHA384
    case SHA2_384: return 128;
#endif
#if SOC_SHA_SUPPORT_SHA512
    case SHA2_512: return 128;
#endif
    default: return 0;
    }
}

void _ss_esp_sha(esp_sha_type sha_type, const unsigned char *input, size_t ilen, unsigned char *output)
{
    size_t digest_size = get_sha_digest_size(sha_type);
    if (digest_size == 0) {
        return;
    }

    bool valid_addr = (esp_tee_buf_in_ree(input, ilen) &&
                       esp_tee_buf_in_ree(output, digest_size));

    if (!valid_addr) {
        return;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_sha(sha_type, input, ilen, output);
}

int _ss_esp_sha_dma(esp_sha_type sha_type, const void *input, uint32_t ilen,
                    const void *buf, uint32_t buf_len, bool is_first_block)
{
    bool valid_addr = esp_tee_buf_in_ree(input, ilen);
    if (buf_len) {
        valid_addr &= esp_tee_buf_in_ree(buf, buf_len);
    }

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_sha_dma(sha_type, input, ilen, buf, buf_len, is_first_block);
}

void _ss_esp_sha_read_digest_state(esp_sha_type sha_type, void *digest_state)
{
    size_t state_sz = get_sha_state_size(sha_type);
    if (state_sz == 0) {
        return;
    }

    bool valid_addr = esp_tee_buf_in_ree(digest_state, state_sz);

    if (!valid_addr) {
        return;
    }
    ESP_FAULT_ASSERT(valid_addr);

    sha_hal_read_digest(sha_type, digest_state);
}

void _ss_esp_sha_write_digest_state(esp_sha_type sha_type, void *digest_state)
{
    size_t state_sz = get_sha_state_size(sha_type);
    if (state_sz == 0) {
        return;
    }

    bool valid_addr = esp_tee_buf_in_ree(digest_state, state_sz);

    if (!valid_addr) {
        return;
    }
    ESP_FAULT_ASSERT(valid_addr);

    sha_hal_write_digest(sha_type, digest_state);
}

void _ss_esp_sha_block(esp_sha_type sha_type, const void *data_block, bool is_first_block)
{
    size_t block_sz = get_sha_block_size(sha_type);
    if (block_sz == 0) {
        return;
    }

    bool valid_addr = esp_tee_buf_in_ree(data_block, block_sz);

    if (!valid_addr) {
        return;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_sha_block(sha_type, data_block, is_first_block);
}

void _ss_esp_sha_set_mode(esp_sha_type sha_type)
{
    esp_sha_set_mode(sha_type);
}

void _ss_esp_crypto_sha_enable_periph_clk(bool enable)
{
    esp_crypto_sha_enable_periph_clk(enable);
}

#if SOC_SHA_SUPPORT_SHA512_T
int _ss_esp_sha_512_t_init_hash(uint16_t t)
{
    return esp_sha_512_t_init_hash(t);
}
#endif
#endif

/* ---------------------------------------------- HMAC ------------------------------------------------- */

#if SOC_HMAC_SUPPORTED
esp_err_t _ss_esp_hmac_calculate(hmac_key_id_t key_id, const void *message, size_t message_len, uint8_t *hmac)
{
    bool valid_addr = (esp_tee_buf_in_ree(message, message_len) &&
                       esp_tee_buf_in_ree(hmac, 32));

#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID);
#endif
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID);

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_hmac_calculate(key_id, message, message_len, hmac);
}

esp_err_t _ss_esp_hmac_jtag_enable(hmac_key_id_t key_id, const uint8_t *token)
{
    bool valid_addr = esp_tee_buf_in_ree((void *)token, 32);

#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID);
#endif
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID);

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_hmac_jtag_enable(key_id, token);
}

esp_err_t _ss_esp_hmac_jtag_disable(void)
{
    return esp_hmac_jtag_disable();
}
#endif

#if SOC_DIG_SIGN_SUPPORTED
static size_t get_ds_msg_sign_len(esp_digital_signature_length_t rsa_length)
{

    if (rsa_length != ESP_DS_RSA_1024 && rsa_length != ESP_DS_RSA_2048 && rsa_length != ESP_DS_RSA_3072
#if SOC_DS_SIGNATURE_MAX_BIT_LEN == 4096
            && rsa_length != ESP_DS_RSA_4096
#endif
       ) {
        return 0;
    }

    return (size_t)(rsa_length + 1) * 4;
}

esp_err_t _ss_esp_ds_sign(const void *message,
                          const esp_ds_data_t *data,
                          hmac_key_id_t key_id,
                          void *signature)
{
    bool valid_addr = esp_tee_buf_in_ree(data, sizeof(esp_ds_data_t));
    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }

    const size_t n_max = SOC_DS_SIGNATURE_MAX_BIT_LEN / 8;
    valid_addr &= (get_ds_msg_sign_len(data->rsa_length) > 0) &&
                  esp_tee_buf_in_ree(message, n_max) &&
                  esp_tee_buf_in_ree(signature, n_max);

#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID);
#endif
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID);

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_ds_sign(message, data, key_id, signature);
}

esp_err_t _ss_esp_ds_start_sign(const void *message,
                                const esp_ds_data_t *data,
                                hmac_key_id_t key_id,
                                esp_ds_context_t **esp_ds_ctx)
{
    if (!esp_tee_buf_in_ree(esp_ds_ctx, sizeof(esp_ds_context_t *))) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_ds_context_t *ds_ctx = *esp_ds_ctx;
    const size_t n_max = SOC_DS_SIGNATURE_MAX_BIT_LEN / 8;

    bool valid_addr = (esp_tee_buf_in_ree(ds_ctx, sizeof(esp_ds_context_t)) &&
                       esp_tee_buf_in_ree(data, sizeof(esp_ds_data_t)));
    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }

    valid_addr &= (get_ds_msg_sign_len(data->rsa_length) > 0) &&
                  esp_tee_buf_in_ree(message, n_max);

#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID);
#endif
    valid_addr &= (key_id != (hmac_key_id_t)CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID);

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_addr);

    esp_err_t err = esp_ds_start_sign(message, data, key_id, &ds_ctx);
    if (err == ESP_OK) {
        *esp_ds_ctx = ds_ctx;
    }

    return err;
}

bool _ss_esp_ds_is_busy(void)
{
    return esp_ds_is_busy();
}

esp_err_t _ss_esp_ds_finish_sign(void *signature, esp_ds_context_t *esp_ds_ctx)
{
    const size_t n_max = SOC_DS_SIGNATURE_MAX_BIT_LEN / 8;
    bool valid_addr = (esp_tee_buf_in_ree(signature, n_max) &&
                       esp_tee_buf_in_ree(esp_ds_ctx, sizeof(esp_ds_context_t)));
    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }

    const esp_ds_context_t ctx_local = *esp_ds_ctx;

    const esp_ds_data_t *data = (const esp_ds_data_t *)ctx_local.data;
    valid_addr &= esp_tee_buf_in_ree(data, sizeof(esp_ds_data_t)) &&
                  (get_ds_msg_sign_len(data->rsa_length) > 0);

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_ds_finish_sign(signature, (esp_ds_context_t *)&ctx_local);
}

esp_err_t _ss_esp_ds_encrypt_params(esp_ds_data_t *data,
                                    const void *iv,
                                    const esp_ds_p_data_t *p_data,
                                    const void *key)
{
    bool valid_addr = (esp_tee_buf_in_ree(data, sizeof(esp_ds_data_t)) &&
                       esp_tee_buf_in_ree(iv, ESP_DS_IV_LEN) &&
                       esp_tee_buf_in_ree(p_data, sizeof(esp_ds_p_data_t)) &&
                       esp_tee_buf_in_ree(key, ESP_DS_DATA_KEY_SIZE));

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_ds_encrypt_params(data, iv, p_data, key);
}

esp_err_t _ss_esp_ds_encrypt_params_using_key_type(esp_ds_data_t *data,
                                                   const void *iv,
                                                   const esp_ds_p_data_t *p_data,
                                                   const void *key,
                                                   esp_ds_key_type_t key_type)
{
    bool valid_addr = (esp_tee_buf_in_ree(data, sizeof(esp_ds_data_t)) &&
                       esp_tee_buf_in_ree(iv, ESP_DS_IV_LEN) &&
                       esp_tee_buf_in_ree(p_data, sizeof(esp_ds_p_data_t)) &&
                       esp_tee_buf_in_ree(key, ESP_DS_DATA_KEY_SIZE));

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_ds_encrypt_params_using_key_type(data, iv, p_data, key, key_type);
}
#endif

/* ---------------------------------------------- MPI ------------------------------------------------- */

#if SOC_MPI_SUPPORTED
void _ss_esp_crypto_mpi_enable_periph_clk(bool enable)
{
    esp_crypto_mpi_enable_periph_clk(enable);
}
#endif

/* ---------------------------------------------- ECC/ECDSA ------------------------------------------------- */

#if SOC_ECC_SUPPORTED
int _ss_esp_ecc_point_multiply(const ecc_point_t *point, const uint8_t *scalar, ecc_point_t *result, bool verify_first)
{
    bool valid_addr = (esp_tee_buf_in_ree(point, sizeof(ecc_point_t)) &&
                       esp_tee_buf_in_ree(result, sizeof(ecc_point_t)));
    if (valid_addr) {
        valid_addr = esp_tee_buf_in_ree(scalar, MAX_SIZE);
    }

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_ecc_point_multiply(point, scalar, result, verify_first);
}

int _ss_esp_ecc_point_verify(const ecc_point_t *point)
{
    bool valid_addr = esp_tee_buf_in_ree(point, sizeof(ecc_point_t));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_ecc_point_verify(point);
}
#endif

#if SOC_ECC_SUPPORTED && SOC_ECDSA_SUPPORTED
void _ss_esp_crypto_ecc_enable_periph_clk(bool enable)
{
    esp_crypto_ecc_enable_periph_clk(enable);
}

void _ss_esp_crypto_ecdsa_enable_periph_clk(bool enable)
{
    esp_crypto_ecdsa_enable_periph_clk(enable);
}
#endif

/* ---------------------------------------------- OTA ------------------------------------------------- */

int _ss_esp_tee_ota_begin(void)
{
    return esp_tee_ota_begin();
}

int _ss_esp_tee_ota_write(uint32_t rel_offset, void *data, size_t size)
{
    bool valid_addr = esp_tee_buf_in_ree(data, size);

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_tee_ota_write(rel_offset, data, size);
}

int _ss_esp_tee_ota_end(void)
{
    return esp_tee_ota_end();
}

/* ---------------------------------------------- Secure Storage ------------------------------------------------- */

esp_err_t _ss_esp_tee_sec_storage_clear_key(const char *key_id)
{
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    tee_snapshot_ree_str(&key_id, id_buf, sizeof(id_buf));

    bool valid_arg = (key_id != NULL && !esp_tee_sec_storage_is_key_tee_owned(key_id));
    if (!valid_arg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_arg);

    return esp_tee_sec_storage_clear_key(key_id);
}

esp_err_t _ss_esp_tee_sec_storage_gen_key(const esp_tee_sec_storage_key_cfg_t *cfg)
{
    if (!esp_tee_buf_in_ree(cfg, sizeof(esp_tee_sec_storage_key_cfg_t))) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_tee_sec_storage_key_cfg_t cfg_local = *cfg;
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    tee_snapshot_ree_str(&cfg_local.id, id_buf, sizeof(id_buf));

    bool valid_arg = !(cfg_local.flags & SEC_STORAGE_FLAG_TEE_ONLY) &&
                     !esp_tee_sec_storage_is_key_tee_owned(cfg_local.id);
    if (!valid_arg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(valid_arg);

    return esp_tee_sec_storage_gen_key(&cfg_local);
}

/* ---------------------------------------------- PSA Attestation ------------------------------------------------- */

__attribute__((unused)) static psa_status_t esp_err_to_psa_status(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
        return PSA_SUCCESS;
    case ESP_ERR_INVALID_ARG:
        return PSA_ERROR_INVALID_ARGUMENT;
    case ESP_ERR_INVALID_SIZE:
        return PSA_ERROR_BUFFER_TOO_SMALL;
    default:
        return PSA_ERROR_GENERIC_ERROR;
    }
}

psa_status_t _ss_psa_initial_attest_get_token(const uint8_t *auth_challenge, size_t challenge_size,
                                              uint8_t *token_buf, size_t token_buf_size, size_t *token_size)
{
#if CONFIG_SECURE_TEE_ATTESTATION
    bool valid_addr = (esp_tee_buf_in_ree(auth_challenge, challenge_size) &&
                       esp_tee_buf_in_ree(token_buf, token_buf_size) &&
                       esp_tee_buf_in_ree(token_size, sizeof(size_t)));

    if (!valid_addr) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_err_to_psa_status(esp_att_generate_token(auth_challenge, challenge_size, token_buf, token_buf_size, token_size));
#else
    return PSA_ERROR_NOT_SUPPORTED;
#endif
}

psa_status_t _ss_psa_initial_attest_get_token_size(size_t challenge_size, size_t *token_size)
{
#if CONFIG_SECURE_TEE_ATTESTATION
    bool valid_addr = esp_tee_buf_in_ree(token_size, sizeof(size_t));

    if (!valid_addr) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    ESP_FAULT_ASSERT(valid_addr);

    return esp_err_to_psa_status(esp_att_get_token_size(challenge_size, token_size));
#else
    return PSA_ERROR_NOT_SUPPORTED;
#endif
}
