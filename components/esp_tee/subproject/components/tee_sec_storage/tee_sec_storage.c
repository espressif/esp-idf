/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdlib.h>
#include <sys/param.h>

#include "soc/soc_caps.h"
#include "esp_log.h"
#include "esp_fault.h"
#include "esp_efuse.h"
#include "esp_efuse_chip.h"
#include "spi_flash_mmap.h"
#if SOC_HMAC_SUPPORTED
#include "psa_crypto_driver_esp_hmac_opaque.h"
#else
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#endif

#include "esp_hmac_pbkdf2.h"
#include "psa/crypto.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/psa_util.h"

#include "esp_rom_sys.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "esp_tee.h"
#include "esp_tee_flash.h"
#include "esp_tee_sec_storage.h"
#include "secure_service_num.h"

#define AES256_KEY_LEN                      32
#define AES256_KEY_BITS                     (AES256_KEY_LEN * 8)
#define AES256_GCM_IV_LEN                   12
#define AES256_GCM_TAG_LEN_MIN              12   /* NIST SP800-38D general-use minimum (96-bit tag) */
#define AES256_GCM_TAG_LEN_MAX              16   /* full GCM tag (128-bit) */
#define ECDSA_SECP384R1_KEY_LEN             48
#define ECDSA_SECP256R1_KEY_LEN             32

#define SHA256_DIGEST_SZ                    32

#define EKEY_SEED 0xAEBE5A5A
#define TKEY_SEED 0xCEDEA5A5

#define PBKDF2_HMAC_ITER 2048

/* Structure to hold ECDSA SECP384R1 key pair */
typedef struct {
    uint8_t priv_key[ECDSA_SECP384R1_KEY_LEN];     /* Private key for ECDSA SECP384R1 */
    uint8_t pub_key[2 * ECDSA_SECP384R1_KEY_LEN];  /* Public key for ECDSA SECP384R1 (X and Y coordinates) */
} __attribute__((aligned(4))) __attribute__((__packed__)) sec_stg_ecdsa_secp384r1_t;

/* Structure to hold ECDSA SECP256R1 key pair */
typedef struct {
    uint8_t priv_key[ECDSA_SECP256R1_KEY_LEN];     /* Private key for ECDSA SECP256R1 */
    uint8_t pub_key[2 * ECDSA_SECP256R1_KEY_LEN];  /* Public key for ECDSA SECP256R1 (X and Y coordinates) */
} __attribute__((aligned(4))) __attribute__((__packed__)) sec_stg_ecdsa_secp256r1_t;

/* Structure to hold AES-256 key and IV */
typedef struct {
    uint8_t key[AES256_KEY_LEN];          /* Key for AES-256 */
} __attribute__((aligned(4))) __attribute__((__packed__)) sec_stg_aes256_t;

/* Structure to hold the cryptographic keys in NVS */
typedef struct {
    const esp_tee_sec_storage_type_t type;          /* Type of the key */
    uint32_t flags;                                 /* Flags associated with the key */
    union {
        sec_stg_ecdsa_secp384r1_t ecdsa_secp384r1;  /* ECDSA SECP384R1 key pair */
        sec_stg_ecdsa_secp256r1_t ecdsa_secp256r1;  /* ECDSA SECP256R1 key pair */
        sec_stg_aes256_t aes256;                    /* AES-256 key and IV */
    };
    uint32_t reserved[26];                          /* Reserved space for future use */
} __attribute__((aligned(4))) __attribute__((__packed__)) sec_stg_key_t;

_Static_assert(sizeof(sec_stg_key_t) == 256, "Incorrect sec_stg_key_t size");

static nvs_handle_t tee_nvs_hdl;

static const char *TAG = "secure_storage";

/* ---------------------------------------------- Helper APIs ------------------------------------------------- */
#if CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID < 0
#error "TEE Secure Storage: Configured eFuse block (CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID) out of range!"
#endif

#if SOC_HMAC_SUPPORTED
#if CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID == CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID
#error "TEE Secure Storage: Configured eFuse block for storage encryption keys (CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID) and PBKDF2 key derivation (CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID) cannot be the same!"
#endif
#endif

static int buffer_hexdump(const char *label, const void *buffer, size_t length)
{
#if CONFIG_SECURE_TEE_LOG_LEVEL >= 4
    if (label == NULL || buffer == NULL || length == 0) {
        return -1;
    }

    const uint8_t *bytes = (const uint8_t *)buffer;
    const size_t max_bytes_per_line = 16;
    char hexbuf[max_bytes_per_line * 3 + 2];

    ESP_LOGD(TAG, "%s -", label);

    for (size_t i = 0; i < length; i += max_bytes_per_line) {
        size_t chunk_len = MIN(max_bytes_per_line, length - i);
        size_t hexbuf_idx = 0;

        for (size_t j = 0; j < chunk_len; j++) {
            uint8_t byte = bytes[i + j];
            hexbuf[hexbuf_idx++] = (byte >> 4) < 10 ? '0' + (byte >> 4) : 'a' + (byte >> 4) - 10;
            hexbuf[hexbuf_idx++] = (byte & 0x0F) < 10 ? '0' + (byte & 0x0F) : 'a' + (byte & 0x0F) - 10;

            hexbuf[hexbuf_idx++] = ' ';
            if ((j + 1) % 8 == 0 && j + 1 < chunk_len) {
                hexbuf[hexbuf_idx++] = ' ';
            }
        }
        hexbuf[hexbuf_idx] = '\0';
        esp_rom_printf("%s\n", hexbuf);
    }
#else
    (void) label;
    (void) buffer;
    (void) length;
#endif

    return 0;
}

#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
static esp_err_t compute_nvs_keys_with_hmac(esp_efuse_block_t key_blk, nvs_sec_cfg_t *cfg)
{
    const uint32_t ekey_seed[8] = {[0 ... 7] = EKEY_SEED};
    const uint32_t tkey_seed[8] = {[0 ... 7] = TKEY_SEED};
    psa_status_t status = PSA_ERROR_CORRUPTION_DETECTED;
    psa_key_id_t psa_key_id = 0;
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    memset(cfg, 0x00, sizeof(nvs_sec_cfg_t));

#if SOC_HMAC_SUPPORTED
    hmac_key_id_t hmac_key_id = (hmac_key_id_t)(key_blk - EFUSE_BLK_KEY0);
    if (hmac_key_id < 0 || hmac_key_id >= HMAC_KEY_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    // Setup key attributes for ESP-HMAC opaque driver
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attributes, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
    psa_set_key_bits(&attributes, 256);
    psa_set_key_lifetime(&attributes, PSA_KEY_LIFETIME_ESP_HMAC_VOLATILE);

    // Create opaque key reference
    esp_hmac_opaque_key_t opaque_key = {
#if SOC_KEY_MANAGER_SUPPORTED
        .key_recovery_info = NULL,
#endif /* SOC_KEY_MANAGER_SUPPORTED */
        .efuse_key_id = hmac_key_id,
    };

    // Import the opaque key
    status = psa_import_key(&attributes, (uint8_t *)&opaque_key,
                            sizeof(opaque_key), &psa_key_id);
    psa_reset_key_attributes(&attributes);

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "Failed to import HMAC opaque key: %d", status);
        return ESP_ERR_INVALID_ARG;
    }
#else
    uint8_t key_buf[SHA256_DIGEST_SZ] = {0};
    /* NOTE: The eFuse key for SoCs without HMAC support should NOT be
     * read-protected when burning in the eFuse
     */
    esp_err_t err = esp_efuse_read_block(key_blk, key_buf, 0, sizeof(key_buf) * 8);
    if (err != ESP_OK) {
        return err;
    }

    // Setup PSA key attributes for transparent HMAC driver
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attributes, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
    psa_set_key_bits(&attributes, 256);
    psa_set_key_lifetime(&attributes, PSA_KEY_LIFETIME_VOLATILE);

    // Import the HMAC key
    status = psa_import_key(&attributes, key_buf, sizeof(key_buf), &psa_key_id);
    psa_reset_key_attributes(&attributes);

    // Zero out the key buffer after import
    mbedtls_platform_zeroize(key_buf, sizeof(key_buf));

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "Failed to import HMAC key: %d", status);
        return ESP_ERR_INVALID_ARG;
    }
#endif

    // Compute HMAC for ekey
    size_t mac_length = 0;
    status = psa_mac_compute(psa_key_id, PSA_ALG_HMAC(PSA_ALG_SHA_256),
                             (const uint8_t *)ekey_seed, sizeof(ekey_seed),
                             (uint8_t *)cfg->eky, SHA256_DIGEST_SZ, &mac_length);
    if (status != PSA_SUCCESS) {
        psa_destroy_key(psa_key_id);
        mbedtls_platform_zeroize(cfg, sizeof(nvs_sec_cfg_t));
        return ESP_FAIL;
    }
    ESP_FAULT_ASSERT(status == PSA_SUCCESS);

    // Compute HMAC for tkey
    status = psa_mac_compute(psa_key_id, PSA_ALG_HMAC(PSA_ALG_SHA_256),
                             (const uint8_t *)tkey_seed, sizeof(tkey_seed),
                             (uint8_t *)cfg->tky, SHA256_DIGEST_SZ, &mac_length);

    psa_destroy_key(psa_key_id);

    if (status != PSA_SUCCESS) {
        mbedtls_platform_zeroize(cfg, sizeof(nvs_sec_cfg_t));
        return ESP_FAIL;
    }
    ESP_FAULT_ASSERT(status == PSA_SUCCESS);

    /* NOTE: If the XTS E-key and T-key are the same, we have a hash collision */
    ESP_FAULT_ASSERT(memcmp(cfg->eky, cfg->tky, NVS_KEY_SIZE) != 0);
    return ESP_OK;
}
#endif

static esp_err_t read_security_cfg_hmac(nvs_sec_cfg_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
    esp_efuse_block_t hmac_key_blk = (esp_efuse_block_t)(EFUSE_BLK_KEY0 + (esp_efuse_block_t)CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID);
    esp_efuse_purpose_t purpose = esp_efuse_get_key_purpose(hmac_key_blk);
#if SOC_HMAC_SUPPORTED
    if (purpose != ESP_EFUSE_KEY_PURPOSE_HMAC_UP) {
#else
    if (purpose != ESP_EFUSE_KEY_PURPOSE_USER) {
#endif
        ESP_LOGE(TAG, "Key is not burnt in eFuse block with expected purpose");
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = compute_nvs_keys_with_hmac(hmac_key_blk, cfg);
    if (err != ESP_OK) {
        return err;
    }
#else
    memset(&cfg->eky, 0x33, sizeof(cfg->eky));
    memset(&cfg->tky, 0xCC, sizeof(cfg->tky));
#endif

    return ESP_OK;
}

static esp_err_t secure_storage_find_key(const char *key_id)
{
    nvs_type_t out_type;
    return nvs_find_key(tee_nvs_hdl, key_id, &out_type);
}

static esp_err_t secure_storage_write(const char *key_id, const void *data, size_t len)
{
    esp_err_t err = nvs_set_blob(tee_nvs_hdl, key_id, data, len);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_commit(tee_nvs_hdl);
    return err;
}

static esp_err_t secure_storage_read(const char *key_id, void *data, size_t *len)
{
    return nvs_get_blob(tee_nvs_hdl, key_id, data, len);
}

bool esp_tee_sec_storage_is_key_tee_owned(const char *key_id)
{
    if (key_id == NULL) {
        return true;
    }

#if CONFIG_SECURE_TEE_ATTESTATION
    if (strncmp(key_id, CONFIG_SECURE_TEE_ATT_KEY_STR_ID, NVS_KEY_NAME_MAX_SIZE) == 0) {
        return true;
    }
    ESP_FAULT_ASSERT(strncmp(key_id, CONFIG_SECURE_TEE_ATT_KEY_STR_ID, NVS_KEY_NAME_MAX_SIZE) != 0);
#endif

    sec_stg_key_t keyctx = {};
    size_t keyctx_len = sizeof(keyctx);
    volatile bool tee_owned = true;

    esp_err_t err = secure_storage_read(key_id, (void *)&keyctx, &keyctx_len);
    if (err == ESP_OK) {
        tee_owned = ((keyctx.flags & SEC_STORAGE_FLAG_TEE_ONLY) != 0);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        tee_owned = false;
    }
    ESP_FAULT_ASSERT(tee_owned || err == ESP_ERR_NVS_NOT_FOUND ||
                     (err == ESP_OK && (keyctx.flags & SEC_STORAGE_FLAG_TEE_ONLY) == 0));
    mbedtls_platform_zeroize(&keyctx, sizeof(keyctx));

    return tee_owned;
}

/* ---------------------------------------------- Interface APIs ------------------------------------------------- */

esp_err_t esp_tee_sec_storage_init(void)
{
    /* Explicitly seeds the CTR-DRBG before any PSA operations */
    uint8_t random;
    psa_status_t ret = psa_generate_random(&random, sizeof(random));
    if (ret != PSA_SUCCESS) {
        return ESP_FAIL;
    }

    nvs_sec_cfg_t cfg = {};
    esp_err_t err = read_security_cfg_hmac(&cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_flash_secure_init_partition(ESP_TEE_SEC_STG_PART_LABEL, &cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_open_from_partition(ESP_TEE_SEC_STG_PART_LABEL, ESP_TEE_SEC_STG_NVS_NAMESPACE, NVS_READWRITE, &tee_nvs_hdl);
    if (err != ESP_OK) {
        return err;
    }

#if CONFIG_SECURE_TEE_SEC_STG_MODE_DEVELOPMENT
    ESP_LOGW(TAG, "TEE Secure Storage enabled in insecure DEVELOPMENT mode");
#endif

    return ESP_OK;
}

esp_err_t esp_tee_sec_storage_clear_key(const char *key_id)
{
    if (secure_storage_find_key(key_id) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }

    sec_stg_key_t keyctx;
    size_t keyctx_len = sizeof(keyctx);

    esp_err_t err = secure_storage_read(key_id, (void *)&keyctx, &keyctx_len);
    if (err != ESP_OK) {
        goto cleanup;
    }

    if (keyctx.flags & SEC_STORAGE_FLAG_WRITE_ONCE) {
        ESP_LOGE(TAG, "Key is write-once only and cannot be cleared!");
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    err = nvs_erase_key(tee_nvs_hdl, key_id);
    if (err != ESP_OK) {
        goto cleanup;
    }

    err = nvs_commit(tee_nvs_hdl);

cleanup:
    mbedtls_platform_zeroize(&keyctx, sizeof(keyctx));
    return err;
}

static esp_err_t get_ecdsa_curve_info(esp_tee_sec_storage_type_t type, sec_stg_key_t *ctx,
                                      uint8_t **priv_key, size_t *priv_key_len, uint8_t **pub_key, size_t *pub_key_len)
{
    if (!ctx || !priv_key || !priv_key_len || !pub_key || !pub_key_len) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = ESP_FAIL;

    switch (type) {
    case ESP_SEC_STG_KEY_ECDSA_SECP256R1:
        *priv_key_len = ECDSA_SECP256R1_KEY_LEN;
        *priv_key = ctx->ecdsa_secp256r1.priv_key;
        *pub_key_len = sizeof(ctx->ecdsa_secp256r1.pub_key);
        *pub_key  = ctx->ecdsa_secp256r1.pub_key;
        err = ESP_OK;
        break;
#if CONFIG_SECURE_TEE_SEC_STG_SUPPORT_SECP384R1_SIGN
    case ESP_SEC_STG_KEY_ECDSA_SECP384R1:
        *priv_key_len = ECDSA_SECP384R1_KEY_LEN;
        *priv_key = ctx->ecdsa_secp384r1.priv_key;
        *pub_key_len = sizeof(ctx->ecdsa_secp384r1.pub_key);
        *pub_key  = ctx->ecdsa_secp384r1.pub_key;
        err = ESP_OK;
        break;
#endif
    default:
        ESP_LOGE(TAG, "Unsupported ECDSA curve type");
        err = ESP_ERR_INVALID_ARG;
        break;
    }

    return err;
}

static int generate_ecdsa_key(sec_stg_key_t *keyctx, esp_tee_sec_storage_type_t key_type)
{
    if (keyctx == NULL) {
        return -1;
    }

    psa_key_id_t key_id = 0;
    psa_key_attributes_t key_attributes = PSA_KEY_ATTRIBUTES_INIT;
    uint8_t *priv_key_buf = NULL;
    size_t priv_key_buf_size = 0;
    uint8_t *pub_key_buf = NULL;
    size_t pub_key_buf_size = 0;
    esp_err_t err = get_ecdsa_curve_info(key_type, keyctx, &priv_key_buf, &priv_key_buf_size, &pub_key_buf, &pub_key_buf_size);
    if (err != ESP_OK) {
        return -1;
    }
    psa_set_key_bits(&key_attributes, priv_key_buf_size * 8);
    psa_set_key_type(&key_attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_usage_flags(&key_attributes, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT | PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&key_attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));

    psa_status_t status = psa_generate_key(&key_attributes, &key_id);
    if (status != PSA_SUCCESS) {
        goto exit;
    }

    size_t priv_key_len = 0;
    size_t pub_key_len = 0;

    status = psa_export_key(key_id, priv_key_buf, priv_key_buf_size, &priv_key_len);
    if (status != PSA_SUCCESS) {
        goto exit;
    }

    /* PSA exports public key with 0x04 prefix (65 bytes for secp256r1)
     * We need to strip the prefix and store only X and Y coordinates (64 bytes for secp256r1)
     * Use fixed-size array to avoid VLA issues with goto statements
     */
    uint8_t pub_key_with_prefix[(2 * ECDSA_SECP384R1_KEY_LEN) + 1];  /* Max size: 65 bytes for secp256r1 */
    size_t pub_key_len_with_prefix = 0;
    size_t expected_pub_key_len_with_prefix = pub_key_buf_size + 1;

    status = psa_export_public_key(key_id, pub_key_with_prefix, sizeof(pub_key_with_prefix), &pub_key_len_with_prefix);
    if (status != PSA_SUCCESS) {
        goto exit;
    }

    /* Strip the 0x04 prefix if present */
    if (pub_key_len_with_prefix == expected_pub_key_len_with_prefix && pub_key_with_prefix[0] == 0x04) {
        memcpy(pub_key_buf, pub_key_with_prefix + 1, pub_key_buf_size);
        pub_key_len = pub_key_buf_size;
    } else {
        /* Fallback: copy directly if format is unexpected (should not happen with PSA) */
        ESP_LOGD(TAG, "Unexpected public key format, copying directly");
        size_t copy_len = (pub_key_len_with_prefix < pub_key_buf_size) ? pub_key_len_with_prefix : pub_key_buf_size;
        memcpy(pub_key_buf, pub_key_with_prefix, copy_len);
        pub_key_len = copy_len;
    }

    buffer_hexdump("Private key", priv_key_buf, priv_key_len);
    buffer_hexdump("Public key", pub_key_buf, pub_key_len);

exit:
    psa_destroy_key(key_id);
    psa_reset_key_attributes(&key_attributes);
    return status == PSA_SUCCESS ? 0 : -1;
}

static int generate_aes256_key(sec_stg_key_t *keyctx)
{
    if (keyctx == NULL) {
        return -1;
    }

    ESP_LOGD(TAG, "Generating AES-256 key...");
    psa_status_t status = psa_generate_random(keyctx->aes256.key, AES256_KEY_LEN);

    return (status == PSA_SUCCESS) ? 0 : -1;
}

esp_err_t esp_tee_sec_storage_gen_key(const esp_tee_sec_storage_key_cfg_t *cfg)
{
    if (cfg == NULL || cfg->id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (secure_storage_find_key(cfg->id) == ESP_OK) {
        ESP_LOGE(TAG, "Key ID already exists");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err;
    sec_stg_key_t keyctx = {
        .type = cfg->type,
        .flags = cfg->flags,
    };

    switch (cfg->type) {
    case ESP_SEC_STG_KEY_ECDSA_SECP256R1:
#if CONFIG_SECURE_TEE_SEC_STG_SUPPORT_SECP384R1_SIGN
    case ESP_SEC_STG_KEY_ECDSA_SECP384R1:
#endif
        if (generate_ecdsa_key(&keyctx, cfg->type) != 0) {
            ESP_LOGE(TAG, "Failed to generate ECDSA keypair");
            err = ESP_FAIL;
            goto cleanup;
        }
        break;
    case ESP_SEC_STG_KEY_AES256:
        if (generate_aes256_key(&keyctx) != 0) {
            ESP_LOGE(TAG, "Failed to generate AES key");
            err = ESP_FAIL;
            goto cleanup;
        }
        break;
    default:
        ESP_LOGE(TAG, "Unsupported key-type!");
        err = ESP_ERR_NOT_SUPPORTED;
        goto cleanup;
    }

    err = secure_storage_write(cfg->id, (void *)&keyctx, sizeof(keyctx));

cleanup:
    mbedtls_platform_zeroize(&keyctx, sizeof(keyctx));
    return err;
}

esp_err_t esp_tee_sec_storage_ecdsa_sign(const esp_tee_sec_storage_key_cfg_t *cfg, const uint8_t *hash, size_t hlen, esp_tee_sec_storage_ecdsa_sign_t *out_sign)
{
    if (cfg == NULL || cfg->id == NULL || hash == NULL || out_sign == NULL || hlen == 0) {
        return ESP_ERR_INVALID_ARG;
    }

#if SOC_ECC_SUPPORT_CURVE_P384 && !CONFIG_SECURE_TEE_SEC_STG_SUPPORT_SECP384R1_SIGN
    if (cfg->type == ESP_SEC_STG_KEY_ECDSA_SECP384R1) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif

    esp_err_t err = secure_storage_find_key(cfg->id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Key ID not found");
        return err;
    }

    sec_stg_key_t keyctx;
    size_t keyctx_len = sizeof(keyctx);
    psa_key_id_t key_id = 0;
    psa_key_attributes_t key_attributes = PSA_KEY_ATTRIBUTES_INIT;

    err = secure_storage_read(cfg->id, (void *)&keyctx, &keyctx_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to fetch key from storage");
        goto exit;
    }

    if (keyctx.type != cfg->type) {
        ESP_LOGE(TAG, "Key type mismatch");
        err = ESP_ERR_INVALID_STATE;
        goto exit;
    }

    psa_set_key_type(&key_attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_usage_flags(&key_attributes, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT | PSA_KEY_USAGE_VERIFY_HASH);

    /* ECDSA signatures over TEE secure-storage keys are compulsorily non-deterministic */
    psa_algorithm_t ecdsa_alg = PSA_ALG_ECDSA(PSA_ALG_SHA_256);

    psa_set_key_algorithm(&key_attributes, ecdsa_alg);

    uint8_t *priv_key = NULL;
    size_t priv_key_len = 0;
    if (cfg->type == ESP_SEC_STG_KEY_ECDSA_SECP256R1) {
        psa_set_key_bits(&key_attributes, ECDSA_SECP256R1_KEY_LEN * 8);
        priv_key = keyctx.ecdsa_secp256r1.priv_key;
        priv_key_len = sizeof(keyctx.ecdsa_secp256r1.priv_key);
#if CONFIG_SECURE_TEE_SEC_STG_SUPPORT_SECP384R1_SIGN
    } else if (cfg->type == ESP_SEC_STG_KEY_ECDSA_SECP384R1) {
        psa_set_key_bits(&key_attributes, ECDSA_SECP384R1_KEY_LEN * 8);
        priv_key = keyctx.ecdsa_secp384r1.priv_key;
        priv_key_len = sizeof(keyctx.ecdsa_secp384r1.priv_key);
#endif
    }

    psa_status_t status = psa_import_key(&key_attributes, priv_key, priv_key_len, &key_id);
    if (status != PSA_SUCCESS) {
        err = ESP_ERR_INVALID_ARG;
        goto exit;
    }

    ESP_LOGD(TAG, "Generating ECDSA signature...");
    size_t signature_len = 0;
    status = psa_sign_hash(key_id, ecdsa_alg, hash, hlen, out_sign->signature, sizeof(out_sign->signature), &signature_len);
    if (status != PSA_SUCCESS) {
        err = ESP_FAIL;
        ESP_LOGE(TAG, "Failed to generate ECDSA signature: %ld", status);
        goto exit;
    }

    err = ESP_OK;

exit:
    psa_destroy_key(key_id);
    psa_reset_key_attributes(&key_attributes);
    mbedtls_platform_zeroize(&keyctx, sizeof(keyctx));

    return err;
}

esp_err_t esp_tee_sec_storage_ecdsa_get_pubkey(const esp_tee_sec_storage_key_cfg_t *cfg, esp_tee_sec_storage_ecdsa_pubkey_t *out_pubkey)
{
    if (cfg == NULL || cfg->id == NULL || out_pubkey == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = secure_storage_find_key(cfg->id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Key ID not found");
        return err;
    }

    sec_stg_key_t keyctx;
    size_t keyctx_len = sizeof(keyctx);

    /* Read key from storage first before accessing its fields */
    err = secure_storage_read(cfg->id, (void *)&keyctx, &keyctx_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read key from secure storage");
        goto cleanup;
    }

    if (keyctx.type != cfg->type) {
        ESP_LOGE(TAG, "Key type mismatch");
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    /* Now determine the public key source and length based on key type */
    uint8_t *pub_key_src = NULL;
    size_t pub_key_len = 0;

    switch (cfg->type) {
    case ESP_SEC_STG_KEY_ECDSA_SECP256R1:
        pub_key_src = keyctx.ecdsa_secp256r1.pub_key;
        pub_key_len = ECDSA_SECP256R1_KEY_LEN;
        break;
#if CONFIG_SECURE_TEE_SEC_STG_SUPPORT_SECP384R1_SIGN
    case ESP_SEC_STG_KEY_ECDSA_SECP384R1:
        pub_key_src = keyctx.ecdsa_secp384r1.pub_key;
        pub_key_len = ECDSA_SECP384R1_KEY_LEN;
        break;
#endif
    default:
        ESP_LOGE(TAG, "Unsupported key-type");
        err = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    memcpy(out_pubkey->pub_x, pub_key_src, pub_key_len);
    memcpy(out_pubkey->pub_y, pub_key_src + pub_key_len, pub_key_len);
    err = ESP_OK;

cleanup:
    mbedtls_platform_zeroize(&keyctx, sizeof(keyctx));
    return err;
}

#define AEAD_CHUNK_LEN  (1024)

static psa_status_t aead_update_ad_chunked(psa_aead_operation_t *op, const uint8_t *aad, size_t aad_len)
{
    psa_status_t status = PSA_SUCCESS;

    for (size_t offset = 0; offset < aad_len; offset += AEAD_CHUNK_LEN) {
        status = psa_aead_update_ad(op, aad + offset, MIN(AEAD_CHUNK_LEN, aad_len - offset));
        if (status != PSA_SUCCESS) {
            break;
        }
    }

    return status;
}

static psa_status_t aead_update_chunked(psa_aead_operation_t *op, psa_algorithm_t alg,
                                        const uint8_t *input, size_t len,
                                        uint8_t *out, size_t out_size, size_t *out_len)
{
    psa_status_t status = PSA_SUCCESS;
    size_t total = 0;

    for (size_t offset = 0; offset < len; offset += AEAD_CHUNK_LEN) {
        const size_t chunk = MIN(AEAD_CHUNK_LEN, len - offset);
        /* NOTE: tight osize keeps PSA's internal output copy chunk-sized (it allocates the declared size) */
        const size_t update_osize = PSA_AEAD_UPDATE_OUTPUT_SIZE(PSA_KEY_TYPE_AES, alg, chunk);
        const size_t osize = MIN(out_size - total, update_osize);
        size_t olen = 0;

        status = psa_aead_update(op, input + offset, chunk, out + total, osize, &olen);
        if (status != PSA_SUCCESS) {
            break;
        }
        total += olen;
    }

    *out_len = total;
    return status;
}

static esp_err_t tee_sec_storage_crypt_common(const char *key_id, const uint8_t *input, size_t len, const uint8_t *aad,
                                              size_t aad_len, uint8_t *iv, size_t iv_len, uint8_t *tag, size_t tag_len,
                                              uint8_t *output, bool is_encrypt)
{
    if (key_id == NULL || input == NULL || output == NULL || tag == NULL || iv == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* NOTE: Cap applies to both directions so encryption never produces a blob decryption cannot stage */
    if (len == 0 || len > MAX_AEAD_INPUT_LEN) {
        ESP_LOGE(TAG, "Invalid input length (max %u)", (unsigned)MAX_AEAD_INPUT_LEN);
        return ESP_ERR_INVALID_SIZE;
    }

    /* Enforce standard AES-GCM parameters */
    if (iv_len != AES256_GCM_IV_LEN ||
            tag_len < AES256_GCM_TAG_LEN_MIN || tag_len > AES256_GCM_TAG_LEN_MAX) {
        ESP_LOGE(TAG, "Non-standard GCM iv_len/tag_len rejected");
        return ESP_ERR_INVALID_SIZE;
    }

    psa_key_id_t psa_key_id = 0;
    psa_aead_operation_t aead_op = PSA_AEAD_OPERATION_INIT;
    uint8_t *plaintext = NULL;

    sec_stg_key_t keyctx;
    size_t keyctx_len = sizeof(keyctx);
    esp_err_t err = secure_storage_read(key_id, (void *)&keyctx, &keyctx_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s", (err == ESP_ERR_NVS_NOT_FOUND) ?
                 "Key ID not found" : "Failed to fetch key from storage");
        goto cleanup;
    }

    if (keyctx.type != ESP_SEC_STG_KEY_AES256) {
        ESP_LOGE(TAG, "Key type mismatch");
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    const psa_algorithm_t alg = PSA_ALG_AEAD_WITH_SHORTENED_TAG(PSA_ALG_GCM, tag_len);

    // Setup PSA key attributes
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attributes, is_encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attributes, alg);
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attributes, AES256_KEY_BITS);
    psa_set_key_lifetime(&attributes, PSA_KEY_LIFETIME_VOLATILE);

    // Import the AES key
    psa_status_t status = psa_import_key(&attributes, keyctx.aes256.key, AES256_KEY_LEN, &psa_key_id);
    psa_reset_key_attributes(&attributes);

    if (status != PSA_SUCCESS) {
        err = ESP_FAIL;
        goto cleanup;
    }

    uint8_t iv_local[AES256_GCM_IV_LEN];
    uint8_t tag_local[AES256_GCM_TAG_LEN_MAX];

    size_t out_len = 0, fin_len = 0, tag_out_len = tag_len;

    uint8_t *out_buf = output;

    if (is_encrypt) {
        status = psa_aead_encrypt_setup(&aead_op, psa_key_id, alg);
        if (status == PSA_SUCCESS) {
            status = psa_generate_random(iv_local, iv_len);
        }
    } else {
        memcpy(iv_local, iv, iv_len);
        memcpy(tag_local, tag, tag_len);

        /* NOTE: TEE-resident staging - no plaintext reaches the REE until the tag verifies */
        plaintext = malloc(len);
        if (!plaintext) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        out_buf = plaintext;

        status = psa_aead_decrypt_setup(&aead_op, psa_key_id, alg);
    }

    /* Shared spine: nonce, then AAD, then the payload in bounded chunks. */
    if (status == PSA_SUCCESS) {
        status = psa_aead_set_nonce(&aead_op, iv_local, iv_len);
    }
    if (status == PSA_SUCCESS) {
        status = aead_update_ad_chunked(&aead_op, aad, aad_len);
    }
    if (status == PSA_SUCCESS) {
        status = aead_update_chunked(&aead_op, alg, input, len, out_buf, len, &out_len);
    }
    if (status == PSA_SUCCESS) {
        const size_t osize_fv = PSA_AEAD_FINISH_OUTPUT_SIZE(PSA_KEY_TYPE_AES, alg);
        const size_t osize = MIN(len - out_len, osize_fv);
        if (is_encrypt) {
            status = psa_aead_finish(&aead_op, out_buf + out_len, osize, &fin_len,
                                     tag_local, tag_len, &tag_out_len);
        } else {
            status = psa_aead_verify(&aead_op, out_buf + out_len, osize, &fin_len,
                                     tag_local, tag_len);
        }
    }

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "Error in %scrypting data: %d", is_encrypt ? "en" : "de", status);
        err = ESP_FAIL;
        goto cleanup;
    }
    ESP_FAULT_ASSERT(status == PSA_SUCCESS);

    if (is_encrypt) {
        memcpy(iv, iv_local, iv_len);
        memcpy(tag, tag_local, tag_out_len);
    } else {
        memcpy(output, plaintext, out_len + fin_len);
    }

    err = ESP_OK;

cleanup:
    psa_aead_abort(&aead_op);
    if (plaintext) {
        mbedtls_platform_zeroize(plaintext, len);
        free(plaintext);
    }
    if (psa_key_id != 0) {
        psa_destroy_key(psa_key_id);
    }
    mbedtls_platform_zeroize(&keyctx, sizeof(keyctx));
    return err;
}

esp_err_t esp_tee_sec_storage_aead_encrypt(const esp_tee_sec_storage_aead_ctx_t *ctx, uint8_t *iv, size_t iv_len, uint8_t *tag, size_t tag_len, uint8_t *output)
{
    return tee_sec_storage_crypt_common(ctx->key_id, ctx->input, ctx->input_len, ctx->aad, ctx->aad_len, iv, iv_len, tag, tag_len, output, true);
}

esp_err_t esp_tee_sec_storage_aead_decrypt(const esp_tee_sec_storage_aead_ctx_t *ctx, const uint8_t *iv, size_t iv_len, const uint8_t *tag, size_t tag_len, uint8_t *output)
{
    return tee_sec_storage_crypt_common(ctx->key_id, ctx->input, ctx->input_len, ctx->aad, ctx->aad_len, (uint8_t *)iv, iv_len, (uint8_t *)tag, tag_len, output, false);
}

#if SOC_HMAC_SUPPORTED
esp_err_t esp_tee_sec_storage_ecdsa_sign_pbkdf2(const esp_tee_sec_storage_pbkdf2_ctx_t *ctx,
                                                const uint8_t *hash, size_t hlen,
                                                esp_tee_sec_storage_ecdsa_sign_t *out_sign,
                                                esp_tee_sec_storage_ecdsa_pubkey_t *out_pubkey)
{
    if (!ctx || !hash || !out_sign || !out_pubkey || !ctx->salt || ctx->salt_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (hlen != SHA256_DIGEST_SZ) {
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = ESP_FAIL;
    size_t key_len;

    switch (ctx->key_type) {
    case ESP_SEC_STG_KEY_ECDSA_SECP256R1:
        key_len = ECDSA_SECP256R1_KEY_LEN;
        break;
    default:
        ESP_LOGE(TAG, "Unsupported key type");
        return ESP_ERR_INVALID_ARG;
    }

    int cfg_key_id = (int)CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID;
    /* Split the checks to keep Coverity happy */
    if (cfg_key_id < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg_key_id >= HMAC_KEY_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    hmac_key_id_t key_id = (hmac_key_id_t)cfg_key_id;
    esp_efuse_block_t blk = (esp_efuse_block_t)(EFUSE_BLK_KEY0 + key_id);
    if (esp_efuse_get_key_purpose(blk) != ESP_EFUSE_KEY_PURPOSE_HMAC_UP) {
        ESP_LOGE(TAG, "HMAC key is not burnt in the specified eFuse block ID");
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t *derived_key = calloc(1, key_len);
    if (!derived_key) {
        return ESP_ERR_NO_MEM;
    }

    psa_key_id_t psa_key_id = 0;
    err = esp_hmac_derive_pbkdf2_key(key_id, ctx->salt, ctx->salt_len, PBKDF2_HMAC_ITER, key_len, derived_key);
    if (err != ESP_OK) {
        goto exit;
    }

    psa_status_t status;

    // Setup PSA key attributes for ECC private key
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attributes, 256);
    psa_set_key_lifetime(&attributes, PSA_KEY_LIFETIME_VOLATILE);

    // Import the private key
    status = psa_import_key(&attributes, derived_key, key_len, &psa_key_id);
    psa_reset_key_attributes(&attributes);

    if (status != PSA_SUCCESS) {
        err = ESP_FAIL;
        goto exit;
    }

    // Sign the hash
    size_t signature_length = 0;
    status = psa_sign_hash(psa_key_id, PSA_ALG_ECDSA(PSA_ALG_SHA_256),
                           hash, hlen,
                           out_sign->signature, sizeof(out_sign->signature), &signature_length);
    if (status != PSA_SUCCESS) {
        err = ESP_FAIL;
        goto exit;
    }

    // Export public key
    uint8_t public_key[PSA_EXPORT_PUBLIC_KEY_MAX_SIZE];
    size_t public_key_length = 0;
    status = psa_export_public_key(psa_key_id, public_key, sizeof(public_key), &public_key_length);
    if (status != PSA_SUCCESS) {
        err = ESP_FAIL;
        goto exit;
    }

    // PSA exports public key in uncompressed format: 0x04 || X || Y
    // Skip the first byte (0x04) and copy X and Y coordinates
    if (public_key_length != (1 + 2 * key_len) || public_key[0] != 0x04) {
        err = ESP_FAIL;
        goto exit;
    }

    memcpy(out_pubkey->pub_x, public_key + 1, key_len);
    memcpy(out_pubkey->pub_y, public_key + 1 + key_len, key_len);

    err = ESP_OK;

exit:
    if (psa_key_id != 0) {
        psa_destroy_key(psa_key_id);
    }
    if (derived_key) {
        mbedtls_platform_zeroize(derived_key, key_len);
        free(derived_key);
    }
    return err;
}
#endif
