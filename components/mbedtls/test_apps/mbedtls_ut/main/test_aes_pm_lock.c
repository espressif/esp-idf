/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <string.h>
#include <stdint.h>
#include "unity.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if CONFIG_PM_ENABLE && CONFIG_MBEDTLS_HARDWARE_AES && CONFIG_MBEDTLS_AES_USE_INTERRUPT && SOC_AES_SUPPORT_DMA && SOC_GDMA_SUPPORTED

#include "esp_heap_caps.h"
#include "esp_pm.h"
#include "esp_private/gdma.h"
#include "esp_crypto_shared_gdma.h"
#include "psa/crypto.h"

#define PM_TEST_LEN             4096
#define PM_TEST_OUT_LEN         (PM_TEST_LEN + 16)
#define PM_TEST_MAX_CHANNELS    16
#define PM_TEST_CAPS            (MALLOC_CAP_8BIT | MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)

typedef struct {
    gdma_channel_handle_t tx[PM_TEST_MAX_CHANNELS];
    gdma_channel_handle_t rx[PM_TEST_MAX_CHANNELS];
    size_t tx_count;
    size_t rx_count;
} held_channels_t;

typedef struct {
    size_t cpu_freq_max;
    size_t no_light_sleep;
} pm_counts_t;

static esp_err_t new_channel(gdma_channel_handle_t *tx, gdma_channel_handle_t *rx)
{
    gdma_channel_alloc_config_t config = {0};
#if SOC_AXI_GDMA_SUPPORTED
    return gdma_new_axi_channel(&config, tx, rx);
#else
    return gdma_new_ahb_channel(&config, tx, rx);
#endif
}

static void hold_all_channels(held_channels_t *held)
{
    memset(held, 0, sizeof(*held));
    while (held->tx_count < PM_TEST_MAX_CHANNELS && new_channel(&held->tx[held->tx_count], NULL) == ESP_OK) {
        held->tx_count++;
    }
    while (held->rx_count < PM_TEST_MAX_CHANNELS && new_channel(NULL, &held->rx[held->rx_count]) == ESP_OK) {
        held->rx_count++;
    }
}

static void release_channels(held_channels_t *held)
{
    for (size_t i = 0; i < held->tx_count; i++) {
        gdma_del_channel(held->tx[i]);
    }
    for (size_t i = 0; i < held->rx_count; i++) {
        gdma_del_channel(held->rx[i]);
    }
}

static pm_counts_t pm_lock_counts(void)
{
    esp_pm_lock_stats_t stats[ESP_PM_LOCK_MAX];
    TEST_ESP_OK(esp_pm_get_lock_stats_all(stats));
    return (pm_counts_t) {
        .cpu_freq_max = stats[ESP_PM_CPU_FREQ_MAX].acquired,
        .no_light_sleep = stats[ESP_PM_NO_LIGHT_SLEEP].acquired,
    };
}

static psa_key_id_t import_aes_key(psa_algorithm_t alg)
{
    const uint8_t key[32] = { 0x44 };
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attributes, alg);
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attributes, 256);
    psa_key_id_t key_id = 0;
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_import_key(&attributes, key, sizeof(key), &key_id));
    psa_reset_key_attributes(&attributes);
    return key_id;
}

TEST_CASE("AES DMA releases PM locks when the DMA cannot start", "[aes][pm]")
{
    held_channels_t held;
    size_t out_len = 0;

    uint8_t *input = heap_caps_calloc(1, PM_TEST_LEN, PM_TEST_CAPS);
    uint8_t *output = heap_caps_calloc(1, PM_TEST_OUT_LEN, PM_TEST_CAPS);
    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(output);

    psa_key_id_t cbc_key = import_aes_key(PSA_ALG_CBC_NO_PADDING);
#if CONFIG_MBEDTLS_HARDWARE_GCM
    const uint8_t nonce[12] = { 0 };
    const size_t aad_len = 16;
    uint8_t *aad = heap_caps_calloc(1, aad_len, PM_TEST_CAPS);
    TEST_ASSERT_NOT_NULL(aad);
    psa_key_id_t gcm_key = import_aes_key(PSA_ALG_GCM);
#endif

    pm_counts_t before = pm_lock_counts();

    esp_crypto_shared_gdma_free();
    hold_all_channels(&held);

    psa_status_t cbc_status = psa_cipher_encrypt(cbc_key, PSA_ALG_CBC_NO_PADDING, input, PM_TEST_LEN,
                                                 output, PM_TEST_OUT_LEN, &out_len);
#if CONFIG_MBEDTLS_HARDWARE_GCM
    psa_status_t gcm_status = psa_aead_encrypt(gcm_key, PSA_ALG_GCM, nonce, sizeof(nonce), aad, aad_len,
                                               input, PM_TEST_LEN, output, PM_TEST_OUT_LEN, &out_len);
#endif
    pm_counts_t after_failure = pm_lock_counts();

    release_channels(&held);

    psa_status_t cbc_retry_status = psa_cipher_encrypt(cbc_key, PSA_ALG_CBC_NO_PADDING, input, PM_TEST_LEN,
                                                       output, PM_TEST_OUT_LEN, &out_len);
#if CONFIG_MBEDTLS_HARDWARE_GCM
    psa_status_t gcm_retry_status = psa_aead_encrypt(gcm_key, PSA_ALG_GCM, nonce, sizeof(nonce), aad, aad_len,
                                                     input, PM_TEST_LEN, output, PM_TEST_OUT_LEN, &out_len);
    psa_destroy_key(gcm_key);
    heap_caps_free(aad);
#endif
    pm_counts_t after_retry = pm_lock_counts();

    psa_destroy_key(cbc_key);
    heap_caps_free(input);
    heap_caps_free(output);

    TEST_ASSERT_GREATER_THAN(0, held.tx_count + held.rx_count);
    TEST_ASSERT_LESS_THAN(PM_TEST_MAX_CHANNELS, held.tx_count);
    TEST_ASSERT_LESS_THAN(PM_TEST_MAX_CHANNELS, held.rx_count);
    TEST_ASSERT_NOT_EQUAL(PSA_SUCCESS, cbc_status);
#if CONFIG_MBEDTLS_HARDWARE_GCM
    TEST_ASSERT_NOT_EQUAL(PSA_SUCCESS, gcm_status);
    TEST_ASSERT_EQUAL(PSA_SUCCESS, gcm_retry_status);
#endif
    TEST_ASSERT_EQUAL(PSA_SUCCESS, cbc_retry_status);
    TEST_ASSERT_EQUAL(before.cpu_freq_max, after_failure.cpu_freq_max);
    TEST_ASSERT_EQUAL(before.no_light_sleep, after_failure.no_light_sleep);
    TEST_ASSERT_EQUAL(before.cpu_freq_max, after_retry.cpu_freq_max);
    TEST_ASSERT_EQUAL(before.no_light_sleep, after_retry.no_light_sleep);
}

#endif
