/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <stdint.h>
#include <stdlib.h>
#include "unity.h"
#include "unity_test_utils_memory.h"
#include "sdkconfig.h"
#include "esp_private/esp_eth_macsec_internal.h"
#include "esp_eth_macsec_test.h"

#if !CONFIG_ETH_MACSEC_TEST_ENABLE
#error "This test app requires CONFIG_ETH_MACSEC_TEST_ENABLE"
#endif

#define TEST_MEMORY_LEAK_THRESHOLD 0

void setUp(void)
{
    unity_utils_record_free_mem();
}

void tearDown(void)
{
    unity_utils_evaluate_leaks_direct(TEST_MEMORY_LEAK_THRESHOLD);
}

/* The crypto stack allocates some state on first use and keeps it for the
 * process lifetime: the PSA key store's first slice of key slots and, on chips
 * with DMA AES, the shared crypto DMA channels. Run one MACsec round trip before
 * Unity records per-test heap baselines, so each test measures only its own
 * allocations. */
static void macsec_crypto_warm_up(void)
{
    static const uint8_t sci[8] = {0x02, 0, 0, 0, 0, 0, 0, 0x01};
    static const uint8_t sak[16] = {0x01};
    static const uint8_t frame[64] = {0x02, 0, 0, 0, 0, 0x01, 0x02, 0, 0, 0, 0, 0x02, 0x08, 0x00};
    uint8_t encrypted[sizeof(frame) + ESP_ETH_MACSEC_OVERHEAD];
    uint8_t decrypted[sizeof(frame)];
    size_t encrypted_len = 0, decrypted_len = 0;
    esp_eth_macsec_ctx_t *ctx = NULL;

    if (esp_eth_macsec_test_init(sci, sak, sizeof(sak), &ctx) != ESP_OK ||
            esp_eth_macsec_encrypt_copy(ctx, frame, sizeof(frame), encrypted, &encrypted_len) != ESP_OK ||
            esp_eth_macsec_decrypt_copy(ctx, encrypted, encrypted_len, decrypted, &decrypted_len) != ESP_OK) {
        abort();
    }
    esp_eth_macsec_test_deinit(ctx);
}

void app_main(void)
{
    macsec_crypto_warm_up();
    /* Run Unity in the main task: a separate test task would let the main
     * task's deferred self-delete free memory inside a measured test. */
    unity_run_menu();
}
