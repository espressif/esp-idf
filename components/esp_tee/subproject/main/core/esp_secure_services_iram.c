/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdarg.h>
#include <string.h>
#include <sys/param.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_macros.h"
#include "esp_fault.h"

#include "hal/mmu_types.h"
#include "hal/mmu_hal.h"
#include "hal/wdt_hal.h"
#include "rom/cache.h"

#include "riscv/rv_utils.h"
#include "soc/soc.h"

#include "esp_tee.h"
#include "esp_tee_memory_utils.h"
#include "esp_tee_intr.h"
#include "esp_tee_rv_utils.h"

#include "nvs.h"
#include "esp_tee_flash.h"
#include "esp_tee_sec_storage.h"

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
#include "hal/hmac_hal.h"
#endif
#if SOC_ECC_SUPPORTED
#include "ecc_impl.h"
#endif
#include "esp_efuse.h"
#include "psa/initial_attestation.h"
#include "esp_attestation.h"
#include "esp_tee_ota_ops.h"
#include "sdkconfig.h"

static __attribute__((unused)) const char *TAG = "esp_tee_sec_srv_iram";

/* ---------------------------------------------- Interrupts ------------------------------------------------- */

#if SOC_INT_CLIC_SUPPORTED
#define TEE_RESERVED_INTR_MASK   ((1U << TEE_SECURE_INUM) | (1U << TEE_PASS_INUM))
#else
#define TEE_RESERVED_INTR_MASK   ((1U << TEE_SECURE_INUM))
#endif

static inline bool is_intr_num_invalid(uint32_t intr_num)
{
    return (intr_num >= (uint32_t)SOC_CPU_INTR_NUM) ||
           (((1U << intr_num) & TEE_RESERVED_INTR_MASK) != 0U);
}

void _ss_esp_rom_route_intr_matrix(int cpu_no, uint32_t model_num, uint32_t intr_num)
{
    if (is_intr_num_invalid(intr_num)) {
        return;
    }
    return esp_tee_route_intr_matrix(cpu_no, model_num, intr_num);
}

void _ss_rv_utils_intr_enable(uint32_t intr_mask)
{
    rv_utils_tee_intr_enable(intr_mask & ~TEE_RESERVED_INTR_MASK);
}

void _ss_rv_utils_intr_disable(uint32_t intr_mask)
{
    rv_utils_tee_intr_disable(intr_mask & ~TEE_RESERVED_INTR_MASK);
}

void _ss_rv_utils_intr_set_priority(int rv_int_num, int priority)
{
    if (is_intr_num_invalid((uint32_t)rv_int_num)) {
        return;
    }
    rv_utils_tee_intr_set_priority(rv_int_num, priority);
}

void _ss_rv_utils_intr_set_type(int intr_num, enum intr_type type)
{
    if (is_intr_num_invalid((uint32_t)intr_num)) {
        return;
    }
    rv_utils_tee_intr_set_type(intr_num, type);
}

void _ss_rv_utils_intr_set_threshold(int priority_threshold)
{
    rv_utils_tee_intr_set_threshold(priority_threshold);
}

void _ss_rv_utils_intr_edge_ack(uint32_t intr_num)
{
    if (is_intr_num_invalid(intr_num)) {
        return;
    }
    rv_utils_intr_edge_ack(intr_num);
}

void _ss_rv_utils_intr_global_enable(void)
{
    rv_utils_tee_intr_global_enable();
}

uint32_t _ss_rv_utils_intr_get_enabled_mask(void)
{
    return rv_utils_intr_get_enabled_mask();
}

void _ss_rv_utils_set_cycle_count(uint32_t ccount)
{
    rv_utils_set_cycle_count(ccount);
}

#if SOC_BRANCH_PREDICTOR_SUPPORTED
void _ss_rv_utils_en_branch_predictor(void)
{
    rv_utils_en_branch_predictor();
}

void _ss_rv_utils_dis_branch_predictor(void)
{
    rv_utils_dis_branch_predictor();
}
#endif

#if SOC_CPU_SUPPORT_WFE
void _ss_rv_utils_wfe_mode_enable(bool en)
{
    rv_utils_wfe_mode_enable(en);
}
#endif

#if SOC_INT_CLIC_SUPPORTED
void _ss_esprv_int_set_vectored(int rv_int_num, bool vectored)
{
    if (is_intr_num_invalid((uint32_t)rv_int_num)) {
        return;
    }
    esprv_int_set_vectored(rv_int_num, vectored);
}
#endif

/* ---------------------------------------------- RTC_WDT ------------------------------------------------- */

static bool is_wdt_dev_valid(const void *dev)
{
    return (dev == (const void *)&TIMERG0)
#if TIMG_LL_GET(INST_NUM) >= 2
           || (dev == (const void *)&TIMERG1)
#endif
           || (dev == (const void *)RWDT_DEV_GET());
}

void _ss_wdt_hal_init(wdt_hal_context_t *hal, wdt_inst_t wdt_inst, uint32_t prescaler, bool enable_intr)
{
    bool valid_addr = esp_tee_buf_in_ree(hal, sizeof(wdt_hal_context_t));

    if (!valid_addr) {
        return;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(hal, sizeof(wdt_hal_context_t)));

    wdt_hal_context_t hal_local;
    wdt_hal_init(&hal_local, wdt_inst, prescaler, enable_intr);

    *hal = hal_local;
}

void _ss_wdt_hal_deinit(wdt_hal_context_t *hal)
{
    if (!esp_tee_buf_in_ree(hal, sizeof(wdt_hal_context_t))) {
        return;
    }

    wdt_hal_context_t hal_snap = *hal;

    bool valid_addr = is_wdt_dev_valid(hal_snap.mwdt_dev);
    if (!valid_addr) {
        return;
    }
    ESP_FAULT_ASSERT(is_wdt_dev_valid(hal_snap.mwdt_dev));

    wdt_hal_deinit(&hal_snap);
}

/* ---------------------------------------------- AES ------------------------------------------------- */

#if SOC_AES_SUPPORTED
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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                     esp_tee_buf_in_ree(iv, 16) &&
                     esp_tee_buf_in_ree(input, length) &&
                     esp_tee_buf_in_ree(output, length));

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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                     esp_tee_buf_in_ree(iv_off, sizeof(size_t)) &&
                     esp_tee_buf_in_ree(iv, 16) &&
                     esp_tee_buf_in_ree(input, length) &&
                     esp_tee_buf_in_ree(output, length));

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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                     esp_tee_buf_in_ree(iv, 16) &&
                     esp_tee_buf_in_ree(input, length) &&
                     esp_tee_buf_in_ree(output, length));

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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                     esp_tee_buf_in_ree(nc_off, sizeof(size_t)) &&
                     esp_tee_buf_in_ree(nonce_counter, 16) &&
                     esp_tee_buf_in_ree(stream_block, 16) &&
                     esp_tee_buf_in_ree(input, length) &&
                     esp_tee_buf_in_ree(output, length));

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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                     esp_tee_buf_in_ree(input, 16) &&
                     esp_tee_buf_in_ree(output, 16));

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_ecb(&ctx_local, mode, input, output);
}

int _ss_esp_aes_crypt_ecb_blocks(esp_aes_context *ctx,
                                 int mode,
                                 size_t length,
                                 const unsigned char *input,
                                 unsigned char *output)
{
    if ((length == 0) || (length % AES_BLOCK_BYTES)) {
        return ERR_ESP_AES_INVALID_INPUT_LENGTH;
    }

    bool valid_addr = (esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                       esp_tee_buf_in_ree(input, length) &&
                       esp_tee_buf_in_ree(output, length));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                     esp_tee_buf_in_ree(input, length) &&
                     esp_tee_buf_in_ree(output, length));

    esp_aes_context ctx_local = *ctx;
    return esp_aes_crypt_ecb_blocks(&ctx_local, mode, length, input, output);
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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx, sizeof(esp_aes_context)) &&
                     esp_tee_buf_in_ree(iv_off, sizeof(size_t)) &&
                     esp_tee_buf_in_ree(iv, 16) &&
                     esp_tee_buf_in_ree(input, length) &&
                     esp_tee_buf_in_ree(output, length));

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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(digest_state, state_sz));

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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(digest_state, state_sz));

    sha_hal_write_digest(sha_type, digest_state);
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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(input, ilen) &&
                     esp_tee_buf_in_ree(output, digest_size));

    esp_sha(sha_type, input, ilen, output);
}

int _ss_esp_sha_dma(esp_sha_type sha_type, const void *input, uint32_t ilen,
                    const void *buf, uint32_t buf_len, bool is_first_block)
{
    bool valid_addr = (esp_tee_buf_in_ree(input, ilen) &&
                       (buf_len == 0 || esp_tee_buf_in_ree(buf, buf_len)));
    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(input, ilen) &&
                     (buf_len == 0 || esp_tee_buf_in_ree(buf, buf_len)));

    return esp_sha_dma(sha_type, input, ilen, buf, buf_len, is_first_block);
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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(data_block, block_sz));

    esp_sha_block(sha_type, data_block, is_first_block);
}
#endif

/* ---------------------------------------------- HMAC ------------------------------------------------- */

#if SOC_HMAC_SUPPORTED || SOC_DIG_SIGN_SUPPORTED
/* Keys reserved for the TEE (secure storage, PBKDF2) cannot be used through these services */
static bool hmac_key_id_allowed(uint32_t key_id)
{
#if CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE
    if (key_id == (uint32_t)CONFIG_SECURE_TEE_SEC_STG_EFUSE_HMAC_KEY_ID) {
        return false;
    }
#endif
    return key_id != (uint32_t)CONFIG_SECURE_TEE_PBKDF2_EFUSE_HMAC_KEY_ID;
}
#endif

#if SOC_HMAC_SUPPORTED
esp_err_t _ss_esp_hmac_calculate(hmac_key_id_t key_id, const void *message, size_t message_len, uint8_t *hmac)
{
    bool valid_addr = (esp_tee_buf_in_ree(message, message_len) &&
                       esp_tee_buf_in_ree(hmac, 32) &&
                       hmac_key_id_allowed(key_id));
    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(message, message_len) &&
                     esp_tee_buf_in_ree(hmac, 32) &&
                     hmac_key_id_allowed(key_id));

    return esp_hmac_calculate(key_id, message, message_len, hmac);
}

esp_err_t _ss_esp_hmac_jtag_enable(hmac_key_id_t key_id, const uint8_t *token)
{
    bool valid_addr = (esp_tee_buf_in_ree((void *)token, 32) &&
                       hmac_key_id_allowed(key_id));
    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree((void *)token, 32) &&
                     hmac_key_id_allowed(key_id));

    return esp_hmac_jtag_enable(key_id, token);
}
#endif

/* ---------------------------------------------- DS ------------------------------------------------- */

#if SOC_DIG_SIGN_SUPPORTED
static bool hmac_key_purpose_is_ds(uint32_t key_id)
{
    esp_efuse_purpose_t purpose = esp_efuse_get_key_purpose((esp_efuse_block_t)(EFUSE_BLK_KEY0 + key_id));
    return (purpose == ESP_EFUSE_KEY_PURPOSE_HMAC_DOWN_DIGITAL_SIGNATURE ||
            purpose == ESP_EFUSE_KEY_PURPOSE_HMAC_DOWN_ALL);
}

uint32_t _ss_hmac_hal_config_key(hmac_hal_output_t config, uint32_t key_id)
{
    /* NOTE: Key Manager is not supported with ESP-TEE, so HMAC_KEY_KM fails the eFuse purpose check */
    bool valid_arg = ((config == HMAC_OUTPUT_DS) && (key_id < HMAC_KEY_MAX) &&
                      hmac_key_id_allowed(key_id) && hmac_key_purpose_is_ds(key_id));
    if (!valid_arg) {
        return 1;
    }
    ESP_FAULT_ASSERT((config == HMAC_OUTPUT_DS) && (key_id < HMAC_KEY_MAX) &&
                     hmac_key_id_allowed(key_id) && hmac_key_purpose_is_ds(key_id));

    return hmac_hal_config_key(config, key_id);
}
#endif

/* ---------------------------------------------- ECC ------------------------------------------------- */

#if SOC_ECC_SUPPORTED
int _ss_esp_ecc_point_multiply(const ecc_point_t *point, const uint8_t *scalar, ecc_point_t *result, bool verify_first)
{
    bool valid_addr = (esp_tee_buf_in_ree(point, sizeof(ecc_point_t)) &&
                       esp_tee_buf_in_ree(result, sizeof(ecc_point_t)) &&
                       esp_tee_buf_in_ree(scalar, MAX_SIZE));
    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(point, sizeof(ecc_point_t)) &&
                     esp_tee_buf_in_ree(result, sizeof(ecc_point_t)) &&
                     esp_tee_buf_in_ree(scalar, MAX_SIZE));

    return esp_ecc_point_multiply(point, scalar, result, verify_first);
}

int _ss_esp_ecc_point_verify(const ecc_point_t *point)
{
    bool valid_addr = esp_tee_buf_in_ree(point, sizeof(ecc_point_t));

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(point, sizeof(ecc_point_t)));

    return esp_ecc_point_verify(point);
}
#endif

/* ---------------------------------------------- Secure Storage ------------------------------------------------- */

esp_err_t _ss_esp_tee_sec_storage_clear_key(const char *key_id)
{
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    if (!tee_snapshot_ree_str(&key_id, id_buf, sizeof(id_buf))) {
        return ESP_ERR_INVALID_ARG;
    }

    if (key_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* esp_tee_sec_storage_is_key_tee_owned() reads secure storage, so evaluate it once; volatile keeps
     * its real result in memory for the assert below */
    volatile bool key_tee_owned = esp_tee_sec_storage_is_key_tee_owned(key_id);
    if (key_tee_owned) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(key_id != NULL && !key_tee_owned);

    return esp_tee_sec_storage_clear_key(key_id);
}

esp_err_t _ss_esp_tee_sec_storage_gen_key(const esp_tee_sec_storage_key_cfg_t *cfg)
{
    if (!esp_tee_buf_in_ree(cfg, sizeof(esp_tee_sec_storage_key_cfg_t))) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_tee_sec_storage_key_cfg_t cfg_local = *cfg;
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    if (!tee_snapshot_ree_str(&cfg_local.id, id_buf, sizeof(id_buf))) {
        return ESP_ERR_INVALID_ARG;
    }

    /* esp_tee_sec_storage_is_key_tee_owned() reads secure storage, so evaluate it once; volatile keeps
     * its real result in memory for the assert below */
    volatile bool key_tee_owned = esp_tee_sec_storage_is_key_tee_owned(cfg_local.id);
    bool valid_arg = !(cfg_local.flags & SEC_STORAGE_FLAG_TEE_ONLY) && !key_tee_owned;
    if (!valid_arg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(!(cfg_local.flags & SEC_STORAGE_FLAG_TEE_ONLY) && !key_tee_owned);

    return esp_tee_sec_storage_gen_key(&cfg_local);
}

esp_err_t _ss_esp_tee_sec_storage_ecdsa_sign(const esp_tee_sec_storage_key_cfg_t *cfg, const uint8_t *hash, size_t hlen, esp_tee_sec_storage_ecdsa_sign_t *out_sign)
{
    if (!esp_tee_buf_in_ree(cfg, sizeof(esp_tee_sec_storage_key_cfg_t))) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_tee_sec_storage_key_cfg_t cfg_local = *cfg;
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    if (!tee_snapshot_ree_str(&cfg_local.id, id_buf, sizeof(id_buf))) {
        return ESP_ERR_INVALID_ARG;
    }

    /* esp_tee_sec_storage_is_key_tee_owned() reads secure storage, so evaluate it once; volatile keeps
     * its real result in memory for the assert below */
    volatile bool key_tee_owned = esp_tee_sec_storage_is_key_tee_owned(cfg_local.id);
    bool valid_arg = (esp_tee_buf_in_ree(hash, hlen) &&
                      esp_tee_buf_in_ree(out_sign, sizeof(esp_tee_sec_storage_ecdsa_sign_t)) &&
                      !key_tee_owned);
    if (!valid_arg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(hash, hlen) &&
                     esp_tee_buf_in_ree(out_sign, sizeof(esp_tee_sec_storage_ecdsa_sign_t)) &&
                     !key_tee_owned);

    return esp_tee_sec_storage_ecdsa_sign(&cfg_local, hash, hlen, out_sign);
}

esp_err_t _ss_esp_tee_sec_storage_ecdsa_get_pubkey(const esp_tee_sec_storage_key_cfg_t *cfg, esp_tee_sec_storage_ecdsa_pubkey_t *out_pubkey)
{
    if (!esp_tee_buf_in_ree(cfg, sizeof(esp_tee_sec_storage_key_cfg_t))) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_tee_sec_storage_key_cfg_t cfg_local = *cfg;
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    if (!tee_snapshot_ree_str(&cfg_local.id, id_buf, sizeof(id_buf))) {
        return ESP_ERR_INVALID_ARG;
    }

    /* esp_tee_sec_storage_is_key_tee_owned() reads secure storage, so evaluate it once; volatile keeps
     * its real result in memory for the assert below */
    volatile bool key_tee_owned = esp_tee_sec_storage_is_key_tee_owned(cfg_local.id);
    bool valid_arg = (esp_tee_buf_in_ree(out_pubkey, sizeof(esp_tee_sec_storage_ecdsa_pubkey_t)) &&
                      !key_tee_owned);
    if (!valid_arg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(out_pubkey, sizeof(esp_tee_sec_storage_ecdsa_pubkey_t)) &&
                     !key_tee_owned);

    return esp_tee_sec_storage_ecdsa_get_pubkey(&cfg_local, out_pubkey);
}

esp_err_t _ss_esp_tee_sec_storage_aead_encrypt(const esp_tee_sec_storage_aead_ctx_t *ctx, uint8_t *iv, size_t iv_len, uint8_t *tag, size_t tag_len, uint8_t *output)
{
    if (!esp_tee_buf_in_ree(ctx, sizeof(esp_tee_sec_storage_aead_ctx_t))) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_tee_sec_storage_aead_ctx_t ctx_local = *ctx;
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    if (!tee_snapshot_ree_str(&ctx_local.key_id, id_buf, sizeof(id_buf))) {
        return ESP_ERR_INVALID_ARG;
    }

    /* esp_tee_sec_storage_is_key_tee_owned() reads secure storage, so evaluate it once; volatile keeps
     * its real result in memory for the assert below */
    volatile bool key_tee_owned = esp_tee_sec_storage_is_key_tee_owned(ctx_local.key_id);
    bool valid_arg = (esp_tee_buf_in_ree(ctx_local.input, ctx_local.input_len) &&
                      esp_tee_buf_in_ree(iv, iv_len) &&
                      esp_tee_buf_in_ree(tag, tag_len) &&
                      esp_tee_buf_in_ree(output, ctx_local.input_len) &&
                      (ctx_local.aad_len == 0 || esp_tee_buf_in_ree(ctx_local.aad, ctx_local.aad_len)) &&
                      !key_tee_owned);
    if (!valid_arg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx_local.input, ctx_local.input_len) &&
                     esp_tee_buf_in_ree(iv, iv_len) &&
                     esp_tee_buf_in_ree(tag, tag_len) &&
                     esp_tee_buf_in_ree(output, ctx_local.input_len) &&
                     (ctx_local.aad_len == 0 || esp_tee_buf_in_ree(ctx_local.aad, ctx_local.aad_len)) &&
                     !key_tee_owned);

    return esp_tee_sec_storage_aead_encrypt(&ctx_local, iv, iv_len, tag, tag_len, output);
}

esp_err_t _ss_esp_tee_sec_storage_aead_decrypt(const esp_tee_sec_storage_aead_ctx_t *ctx, const uint8_t *iv, size_t iv_len, const uint8_t *tag, size_t tag_len, uint8_t *output)
{
    if (!esp_tee_buf_in_ree(ctx, sizeof(esp_tee_sec_storage_aead_ctx_t))) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_tee_sec_storage_aead_ctx_t ctx_local = *ctx;
    char id_buf[NVS_KEY_NAME_MAX_SIZE];
    if (!tee_snapshot_ree_str(&ctx_local.key_id, id_buf, sizeof(id_buf))) {
        return ESP_ERR_INVALID_ARG;
    }

    /* esp_tee_sec_storage_is_key_tee_owned() reads secure storage, so evaluate it once; volatile keeps
     * its real result in memory for the assert below */
    volatile bool key_tee_owned = esp_tee_sec_storage_is_key_tee_owned(ctx_local.key_id);
    bool valid_arg = (esp_tee_buf_in_ree(ctx_local.input, ctx_local.input_len) &&
                      esp_tee_buf_in_ree(iv, iv_len) &&
                      esp_tee_buf_in_ree(tag, tag_len) &&
                      esp_tee_buf_in_ree(output, ctx_local.input_len) &&
                      (ctx_local.aad_len == 0 || esp_tee_buf_in_ree(ctx_local.aad, ctx_local.aad_len)) &&
                      !key_tee_owned);
    if (!valid_arg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(ctx_local.input, ctx_local.input_len) &&
                     esp_tee_buf_in_ree(iv, iv_len) &&
                     esp_tee_buf_in_ree(tag, tag_len) &&
                     esp_tee_buf_in_ree(output, ctx_local.input_len) &&
                     (ctx_local.aad_len == 0 || esp_tee_buf_in_ree(ctx_local.aad, ctx_local.aad_len)) &&
                     !key_tee_owned);

    return esp_tee_sec_storage_aead_decrypt(&ctx_local, iv, iv_len, tag, tag_len, output);
}

esp_err_t _ss_esp_tee_sec_storage_ecdsa_sign_pbkdf2(const esp_tee_sec_storage_pbkdf2_ctx_t *ctx, const uint8_t *hash, size_t hlen, esp_tee_sec_storage_ecdsa_sign_t *out_sign, esp_tee_sec_storage_ecdsa_pubkey_t *out_pubkey)
{
    if (!esp_tee_buf_in_ree(ctx, sizeof(esp_tee_sec_storage_pbkdf2_ctx_t))) {
        return ESP_ERR_INVALID_ARG;
    }

    const esp_tee_sec_storage_pbkdf2_ctx_t ctx_local = *ctx;

    bool valid_addr = (esp_tee_buf_in_ree(hash, hlen) &&
                       esp_tee_buf_in_ree(out_sign, sizeof(esp_tee_sec_storage_ecdsa_sign_t)) &&
                       esp_tee_buf_in_ree(out_pubkey, sizeof(esp_tee_sec_storage_ecdsa_pubkey_t)) &&
                       esp_tee_buf_in_ree(ctx_local.salt, ctx_local.salt_len));

    if (!valid_addr) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(hash, hlen) &&
                     esp_tee_buf_in_ree(out_sign, sizeof(esp_tee_sec_storage_ecdsa_sign_t)) &&
                     esp_tee_buf_in_ree(out_pubkey, sizeof(esp_tee_sec_storage_ecdsa_pubkey_t)) &&
                     esp_tee_buf_in_ree(ctx_local.salt, ctx_local.salt_len));

    return esp_tee_sec_storage_ecdsa_sign_pbkdf2(&ctx_local, hash, hlen, out_sign, out_pubkey);
}

/* ---------------------------------------------- OTA ------------------------------------------------- */

int _ss_esp_tee_ota_write(uint32_t rel_offset, void *data, size_t size)
{
    bool valid_addr = esp_tee_buf_in_ree(data, size);

    if (!valid_addr) {
        return -1;
    }
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(data, size));

    return esp_tee_ota_write(rel_offset, data, size);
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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(auth_challenge, challenge_size) &&
                     esp_tee_buf_in_ree(token_buf, token_buf_size) &&
                     esp_tee_buf_in_ree(token_size, sizeof(size_t)));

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
    ESP_FAULT_ASSERT(esp_tee_buf_in_ree(token_size, sizeof(size_t)));

    return esp_err_to_psa_status(esp_att_get_token_size(challenge_size, token_size));
#else
    return PSA_ERROR_NOT_SUPPORTED;
#endif
}

/* ---------------------------------------------- MMU HAL ------------------------------------------------- */

/* NOTE: force-inlined so each check stays within its service */
FORCE_INLINE_ATTR bool tee_ree_ext_vaddr_ok(uint32_t mmu_id, uint32_t vaddr, uint32_t len)
{
    uint32_t page = mmu_hal_pages_to_bytes(mmu_id, 1);
    uint32_t map_len = ESP_ALIGN_UP(len, page);

    return (len != 0 && map_len >= len && (vaddr % page == 0) &&
            mmu_hal_check_valid_ext_vaddr_region(mmu_id, vaddr, map_len,
                                                 MMU_VADDR_DATA | MMU_VADDR_INSTRUCTION) &&
            !esp_tee_flash_check_vrange_in_tee_region(vaddr, map_len));
}

FORCE_INLINE_ATTR bool tee_ree_ext_paddr_ok(uint32_t mmu_id, uint32_t paddr, uint32_t len)
{
    uint32_t page = mmu_hal_pages_to_bytes(mmu_id, 1);
    uint32_t map_len = ESP_ALIGN_UP(len, page);

    return (len != 0 && map_len >= len && (paddr % page == 0) &&
            mmu_hal_check_valid_paddr_region(mmu_id, paddr, map_len) &&
            !esp_tee_flash_check_prange_in_tee_region(paddr, map_len));
}

void _ss_mmu_hal_map_region(uint32_t mmu_id, mmu_target_t mem_type, uint32_t vaddr,
                            uint32_t paddr, uint32_t len, uint32_t *out_len)
{
    bool valid_addr = (tee_ree_ext_vaddr_ok(mmu_id, vaddr, len) &&
                       tee_ree_ext_paddr_ok(mmu_id, paddr, len) &&
                       esp_tee_buf_in_ree(out_len, sizeof(uint32_t)));

    if (!valid_addr) {
        ESP_LOGD(TAG, "[%s] Illegal flash access at 0x%08x | 0x%08x", __func__, vaddr, paddr);
        return;
    }
    ESP_FAULT_ASSERT(tee_ree_ext_vaddr_ok(mmu_id, vaddr, len) &&
                     tee_ree_ext_paddr_ok(mmu_id, paddr, len) &&
                     esp_tee_buf_in_ree(out_len, sizeof(uint32_t)));

    mmu_hal_map_region(mmu_id, mem_type, vaddr, paddr, len, out_len);
}

void _ss_mmu_hal_unmap_region(uint32_t mmu_id, uint32_t vaddr, uint32_t len)
{
    bool valid_addr = tee_ree_ext_vaddr_ok(mmu_id, vaddr, len);

    if (!valid_addr) {
        ESP_LOGD(TAG, "[%s] Illegal flash access at 0x%08x", __func__, vaddr);
        return;
    }

    mmu_hal_unmap_region(mmu_id, vaddr, len);
}

bool _ss_mmu_hal_vaddr_to_paddr(uint32_t mmu_id, uint32_t vaddr, uint32_t *out_paddr, mmu_target_t *out_target)
{
    uint32_t page = mmu_hal_pages_to_bytes(mmu_id, 1);
    bool valid_addr = (tee_ree_ext_vaddr_ok(mmu_id, ESP_ALIGN_DOWN(vaddr, page), 1) &&
                       esp_tee_buf_in_ree(out_paddr, sizeof(uint32_t)) &&
                       esp_tee_buf_in_ree(out_target, sizeof(mmu_target_t)));

    if (!valid_addr) {
        return false;
    }
    ESP_FAULT_ASSERT(tee_ree_ext_vaddr_ok(mmu_id, ESP_ALIGN_DOWN(vaddr, page), 1) &&
                     esp_tee_buf_in_ree(out_paddr, sizeof(uint32_t)) &&
                     esp_tee_buf_in_ree(out_target, sizeof(mmu_target_t)));

    return mmu_hal_vaddr_to_paddr(mmu_id, vaddr, out_paddr, out_target);
}

bool _ss_mmu_hal_paddr_to_vaddr(uint32_t mmu_id, uint32_t paddr, mmu_target_t target, mmu_vaddr_t type, uint32_t *out_vaddr)
{
    bool valid_addr = (mmu_hal_check_valid_paddr_region(mmu_id, paddr, 1) &&
                       !esp_tee_flash_check_paddr_in_tee_region(paddr) &&
                       esp_tee_buf_in_ree(out_vaddr, sizeof(uint32_t)));

    if (!valid_addr) {
        return false;
    }
    ESP_FAULT_ASSERT(mmu_hal_check_valid_paddr_region(mmu_id, paddr, 1) &&
                     !esp_tee_flash_check_paddr_in_tee_region(paddr) &&
                     esp_tee_buf_in_ree(out_vaddr, sizeof(uint32_t)));

    return mmu_hal_paddr_to_vaddr(mmu_id, paddr, target, type, out_vaddr);
}

#if CONFIG_IDF_TARGET_ESP32C5
void _ss_Cache_Set_IDROM_MMU_Size(uint32_t irom_size, uint32_t drom_size)
{
    Cache_Set_IDROM_MMU_Size(irom_size, drom_size);
}
#endif
