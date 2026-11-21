/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 *
 * MACsec Driver Unit Tests - Consolidated
 */

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>
#include <sys/time.h>
#include "unity.h"
#include "unity_test_utils.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_private/esp_eth_macsec_internal.h"
#include "esp_eth_macsec_test.h"
#include "esp_eth_macsec_driver_i.h"

static const char *TAG = "macsec_test";

/*****************************************************************************
 * Test Vectors
 ****************************************************************************/

static const uint8_t test_sak_1[] = {
    0xad, 0x7a, 0x2b, 0xd0, 0x3e, 0xac, 0x83, 0x5a,
    0x6f, 0x62, 0x0f, 0xdc, 0xb5, 0x06, 0xb3, 0x45
};

static const uint8_t test_sak_2[] = {
    0x7a, 0xd2, 0x5e, 0x9f, 0x4c, 0x31, 0x86, 0xb0,
    0x12, 0xa4, 0x6d, 0xe7, 0x95, 0x58, 0x23, 0xcf
};

/* 256-bit SAK for GCM-AES-256 testing */
static const uint8_t test_sak_256[] = {
    0xad, 0x7a, 0x2b, 0xd0, 0x3e, 0xac, 0x83, 0x5a,
    0x6f, 0x62, 0x0f, 0xdc, 0xb5, 0x06, 0xb3, 0x45,
    0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0,
    0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10
};

static const uint8_t test_sci_1[] = {
    0xf0, 0x76, 0x1e, 0x8d, 0xcd, 0x3d, 0x00, 0x01
};

static const uint8_t test_sci_2[] = {
    0xf0, 0x76, 0x1e, 0x8d, 0xcd, 0x3e, 0x00, 0x01
};

static const uint8_t test_plaintext_frame_1[] = {
    /* DA */
    0xe2, 0x01, 0x06, 0xd7, 0xcd, 0x0d,
    /* SA */
    0xf0, 0x76, 0x1e, 0x8d, 0xcd, 0x3d,
    /* EtherType (IPv4 = 0x0800) */
    0x08, 0x00,
    /* Payload */
    0x08, 0x00, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14,
    0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c,
    0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24,
    0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c,
    0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0x34,
    0x00, 0x01
};

static const uint8_t ieee_sci[] = {
    0x12, 0x15, 0x35, 0x24, 0xc0, 0x89, 0x5e, 0x81
};

static const uint8_t ieee_gcm_plain[] = {
    0xd6, 0x09, 0xb1, 0xf0, 0x56, 0x63, 0x7a, 0x0d, 0x46, 0xdf, 0x99, 0x8d, 0x08, 0x00, 0x0f, 0x10,
    0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20,
    0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f, 0x30,
    0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x00, 0x02,
};

static const uint8_t ieee_gcm_protected[] = {
    0xd6, 0x09, 0xb1, 0xf0, 0x56, 0x63, 0x7a, 0x0d, 0x46, 0xdf, 0x99, 0x8d, 0x88, 0xe5, 0x2e, 0x00,
    0xb2, 0xc2, 0x84, 0x65, 0x12, 0x15, 0x35, 0x24, 0xc0, 0x89, 0x5e, 0x81, 0x70, 0x1a, 0xfa, 0x1c,
    0xc0, 0x39, 0xc0, 0xd7, 0x65, 0x12, 0x8a, 0x66, 0x5d, 0xab, 0x69, 0x24, 0x38, 0x99, 0xbf, 0x73,
    0x18, 0xcc, 0xdc, 0x81, 0xc9, 0x93, 0x1d, 0xa1, 0x7f, 0xbe, 0x8e, 0xdd, 0x7d, 0x17, 0xcb, 0x8b,
    0x4c, 0x26, 0xfc, 0x81, 0xe3, 0x28, 0x4f, 0x2b, 0x7f, 0xba, 0x71, 0x3d, 0x4f, 0x8d, 0x55, 0xe7,
    0xd3, 0xf0, 0x6f, 0xd5, 0xa1, 0x3c, 0x0c, 0x29, 0xb9, 0xd5, 0xb8, 0x80,
};

static const uint8_t ieee_integrity_plain[] = {
    0xd6, 0x09, 0xb1, 0xf0, 0x56, 0x63, 0x7a, 0x0d, 0x46, 0xdf, 0x99, 0x8d, 0x08, 0x00, 0x0f, 0x10,
    0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20,
    0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f, 0x30,
    0x31, 0x32, 0x33, 0x34, 0x00, 0x01,
};

static const uint8_t ieee_integrity_protected[] = {
    0xd6, 0x09, 0xb1, 0xf0, 0x56, 0x63, 0x7a, 0x0d, 0x46, 0xdf, 0x99, 0x8d, 0x88, 0xe5, 0x22, 0x2a,
    0xb2, 0xc2, 0x84, 0x65, 0x12, 0x15, 0x35, 0x24, 0xc0, 0x89, 0x5e, 0x81, 0x08, 0x00, 0x0f, 0x10,
    0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20,
    0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f, 0x30,
    0x31, 0x32, 0x33, 0x34, 0x00, 0x01, 0xf0, 0x94, 0x78, 0xa9, 0xb0, 0x90, 0x07, 0xd0, 0x6f, 0x46,
    0xe9, 0xb6, 0xa1, 0xda, 0x25, 0xdd,
};

static void run_ieee_vector(const uint8_t *plain, size_t plain_len,
                            const uint8_t *expected, size_t expected_len,
                            esp_eth_macsec_conf_offset_t conf_offset)
{
    esp_eth_macsec_config_t config = ESP_ETH_MACSEC_DEFAULT_CONFIG();
    config.always_include_sci = true;
    config.replay_protect = true;
    config.replay_window = 0;

    esp_eth_macsec_ctx_t *tx_ctx = NULL;
    esp_eth_macsec_ctx_t *rx_ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &tx_ctx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &rx_ctx));

    esp_eth_macsec_sa_t sa = {
        .sak = test_sak_1,
        .sak_len = sizeof(test_sak_1),
        .an = 2,
        .conf_offset = conf_offset,
        .initial_pn = UINT32_C(0xb2c28465),
    };
    memcpy(sa.sci, ieee_sci, sizeof(sa.sci));

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(tx_ctx, &sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(rx_ctx, &sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(tx_ctx, sa.an));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(rx_ctx, sa.an));

    uint8_t protected[sizeof(ieee_gcm_protected)] = {0};
    size_t protected_len = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_encrypt_copy(tx_ctx, plain, plain_len,
                                                          protected, &protected_len));
    TEST_ASSERT_EQUAL(expected_len, protected_len);
    TEST_ASSERT_EQUAL_MEMORY(expected, protected, expected_len);

    uint8_t recovered[sizeof(ieee_gcm_plain)] = {0};
    size_t recovered_len = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_decrypt_copy(rx_ctx, expected, expected_len,
                                                          recovered, &recovered_len));
    TEST_ASSERT_EQUAL(plain_len, recovered_len);
    TEST_ASSERT_EQUAL_MEMORY(plain, recovered, plain_len);

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(rx_ctx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(tx_ctx));
}

TEST_CASE("MACsec IEEE 802.1AE known-answer vectors", "[macsec][kat]")
{
    run_ieee_vector(ieee_gcm_plain, sizeof(ieee_gcm_plain),
                    ieee_gcm_protected, sizeof(ieee_gcm_protected),
                    ESP_ETH_MACSEC_CONF_OFFSET_0);
    run_ieee_vector(ieee_integrity_plain, sizeof(ieee_integrity_plain),
                    ieee_integrity_protected, sizeof(ieee_integrity_protected),
                    ESP_ETH_MACSEC_CONF_OFFSET_NONE);
}

TEST_CASE("MACsec RX requires FCS to be stripped by the MAC driver", "[macsec][fcs]")
{
    esp_eth_macsec_config_t config = ESP_ETH_MACSEC_DEFAULT_CONFIG();
    config.always_include_sci = true;
    config.replay_protect = false;

    esp_eth_macsec_ctx_t *ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &ctx));

    esp_eth_macsec_sa_t sa = {
        .sak = test_sak_1,
        .sak_len = sizeof(test_sak_1),
        .an = 2,
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_NONE,
        .initial_pn = UINT32_C(0xb2c28465),
    };
    memcpy(sa.sci, ieee_sci, sizeof(sa.sci));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(ctx, &sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(ctx, sa.an));

    uint8_t with_fcs[sizeof(ieee_integrity_protected) + 4];
    memcpy(with_fcs, ieee_integrity_protected, sizeof(ieee_integrity_protected));
    memset(with_fcs + sizeof(ieee_integrity_protected), 0xA5, 4);

    uint8_t recovered[sizeof(ieee_integrity_plain)] = {0};
    size_t recovered_len = 123;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      esp_eth_macsec_decrypt_copy(ctx, with_fcs, sizeof(with_fcs),
                                                  recovered, &recovered_len));
    TEST_ASSERT_EQUAL(0, recovered_len);

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(ctx));
}

/*****************************************************************************
 * Test 1: MACsec Crypto and Integrity
 * Covers: GCM-AES encrypt/decrypt, tamper detection, in-place mode
 ****************************************************************************/

TEST_CASE("MACsec Crypto and Integrity", "[macsec]")
{
    esp_eth_macsec_ctx_t *ctx = NULL;
    esp_err_t ret;

    ESP_LOGI(TAG, "=== MACsec Crypto and Integrity Test ===");

    /* Initialize context */
    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_1, sizeof(test_sak_1), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_NOT_NULL(ctx);

    /* --- Part 1: Basic encrypt/decrypt roundtrip --- */
    ESP_LOGI(TAG, "--- Part 1: Encrypt/Decrypt Roundtrip ---");

    uint8_t encrypted[sizeof(test_plaintext_frame_1) + 32];
    uint8_t decrypted[sizeof(test_plaintext_frame_1)];
    size_t encrypted_len = 0, decrypted_len = 0;

    /* All transform entry points clear a valid output-length pointer even
     * when validation fails before the backend is entered. */
    encrypted_len = 123;
    ret = esp_eth_macsec_encrypt(NULL, encrypted, sizeof(test_plaintext_frame_1), &encrypted_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ret);
    TEST_ASSERT_EQUAL(0, encrypted_len);

    decrypted_len = 123;
    ret = esp_eth_macsec_decrypt(NULL, encrypted, sizeof(test_plaintext_frame_1), &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ret);
    TEST_ASSERT_EQUAL(0, decrypted_len);

    encrypted_len = 123;
    ret = esp_eth_macsec_encrypt_copy(NULL, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      encrypted, &encrypted_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ret);
    TEST_ASSERT_EQUAL(0, encrypted_len);

    decrypted_len = 123;
    ret = esp_eth_macsec_decrypt_copy(NULL, encrypted, sizeof(test_plaintext_frame_1),
                                      decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ret);
    TEST_ASSERT_EQUAL(0, decrypted_len);

    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                       sizeof(test_plaintext_frame_1),
                                       encrypted, &encrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_GREATER_THAN(sizeof(test_plaintext_frame_1), encrypted_len);
    ESP_LOGI(TAG, "Encrypted: %zu -> %zu bytes", sizeof(test_plaintext_frame_1), encrypted_len);

    /* Verify MACsec ethertype */
    TEST_ASSERT_EQUAL_HEX8(0x88, encrypted[12]);
    TEST_ASSERT_EQUAL_HEX8(0xE5, encrypted[13]);

    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted, encrypted_len, decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(sizeof(test_plaintext_frame_1), decrypted_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(test_plaintext_frame_1, decrypted, decrypted_len);
    ESP_LOGI(TAG, "Roundtrip: PASS ✓");

    /* The decrypted frame is shorter than the protected one, so an output
     * buffer that ends right where the input starts does not overlap it. */
    uint8_t adjacent[sizeof(test_plaintext_frame_1) + sizeof(encrypted)];
    uint8_t *adjacent_in = adjacent + sizeof(test_plaintext_frame_1);
    size_t adjacent_in_len = 0, adjacent_out_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1, sizeof(test_plaintext_frame_1),
                                      adjacent_in, &adjacent_in_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    ret = esp_eth_macsec_decrypt_copy(ctx, adjacent_in, adjacent_in_len, adjacent, &adjacent_out_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(sizeof(test_plaintext_frame_1), adjacent_out_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(test_plaintext_frame_1, adjacent, adjacent_out_len);

    /* --- Part 2: Tamper detection --- */
    ESP_LOGI(TAG, "--- Part 2: Tamper Detection ---");

    /* Tamper with payload */
    encrypted[30] ^= 0xFF;
    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted, encrypted_len, decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_CRC, ret);
    TEST_ASSERT_EQUAL(0, decrypted_len);
    ESP_LOGI(TAG, "Payload tamper detected ✓");

    /* Restore and tamper ICV */
    encrypted[30] ^= 0xFF;
    encrypted[encrypted_len - 1] ^= 0xFF;
    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted, encrypted_len, decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_CRC, ret);
    TEST_ASSERT_EQUAL(0, decrypted_len);
    ESP_LOGI(TAG, "ICV tamper detected ✓");

    /* --- Part 3: In-place encrypt/decrypt --- */
    ESP_LOGI(TAG, "--- Part 3: In-place Mode ---");

    const size_t headroom = ESP_ETH_MACSEC_OVERHEAD;
    const size_t frame_len = 64;
    uint8_t buffer[headroom + frame_len + ESP_ETH_MACSEC_OVERHEAD];
    memset(buffer, 0, sizeof(buffer));

    uint8_t *frame = buffer + headroom;
    memcpy(frame, test_plaintext_frame_1, sizeof(test_plaintext_frame_1));
    memset(frame + sizeof(test_plaintext_frame_1), 0xAB,
           frame_len - sizeof(test_plaintext_frame_1));

    uint8_t original[frame_len];
    memcpy(original, frame, frame_len);

    size_t enc_len = 0;
    ret = esp_eth_macsec_encrypt(ctx, frame, frame_len, &enc_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_GREATER_THAN(frame_len, enc_len);

    uint8_t *encrypted_frame = esp_eth_macsec_encrypt_output_frame(frame);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(original, encrypted_frame, 12);
    TEST_ASSERT_EQUAL_HEX8(0x88, encrypted_frame[12]);
    TEST_ASSERT_EQUAL_HEX8(0xE5, encrypted_frame[13]);

    size_t dec_len = 0;
    ret = esp_eth_macsec_decrypt(ctx, encrypted_frame, enc_len, &dec_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(frame_len, dec_len);
    TEST_ASSERT_EQUAL_MEMORY(original, encrypted_frame, dec_len);
    ESP_LOGI(TAG, "In-place mode: PASS ✓");

    /* Authentication failure in the in-place API must never leave backend-
     * produced unauthenticated plaintext in the ciphertext destination. */
    memcpy(frame, original, frame_len);
    enc_len = 0;
    ret = esp_eth_macsec_encrypt(ctx, frame, frame_len, &enc_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    encrypted_frame = esp_eth_macsec_encrypt_output_frame(frame);
    encrypted_frame[enc_len - 1] ^= 0x01;
    dec_len = 123;
    ret = esp_eth_macsec_decrypt(ctx, encrypted_frame, enc_len, &dec_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_CRC, ret);
    TEST_ASSERT_EQUAL(0, dec_len);
    const size_t compact_data_start = 20; /* DA/SA + 0x88E5 + TCI/SL/PN */
    const size_t compact_ciphertext_len = frame_len - 12;
    for (size_t i = 0; i < compact_ciphertext_len; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, encrypted_frame[compact_data_start + i]);
    }

    /* Copy APIs deliberately reject overlapping input/output buffers. */
    uint8_t overlap[sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD] = {0};
    memcpy(overlap, test_plaintext_frame_1, sizeof(test_plaintext_frame_1));
    size_t overlap_len = 123;
    ret = esp_eth_macsec_encrypt_copy(ctx, overlap, sizeof(test_plaintext_frame_1),
                                      overlap, &overlap_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);
    TEST_ASSERT_EQUAL(0, overlap_len);

    memcpy(overlap, encrypted, encrypted_len);
    overlap_len = 123;
    ret = esp_eth_macsec_decrypt_copy(ctx, overlap, encrypted_len,
                                      overlap, &overlap_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);
    TEST_ASSERT_EQUAL(0, overlap_len);

    /* --- Part 4: Multiple frame sizes --- */
    ESP_LOGI(TAG, "--- Part 4: Multiple Frame Sizes ---");

    size_t sizes[] = {60, 256, 1000, 1500};
    for (size_t t = 0; t < sizeof(sizes)/sizeof(sizes[0]); t++) {
        size_t len = sizes[t];
        uint8_t *orig = calloc(len, 1);
        uint8_t *enc = calloc(len + 32, 1);
        uint8_t *dec = calloc(len, 1);
        TEST_ASSERT_NOT_NULL(orig);
        TEST_ASSERT_NOT_NULL(enc);
        TEST_ASSERT_NOT_NULL(dec);

        for (size_t i = 0; i < len; i++) orig[i] = (uint8_t)(i & 0xFF);
        orig[12] = 0x08; orig[13] = 0x00;

        size_t enc_sz = 0, dec_sz = 0;
        ret = esp_eth_macsec_encrypt_copy(ctx, orig, len, enc, &enc_sz);
        TEST_ASSERT_EQUAL(ESP_OK, ret);

        ret = esp_eth_macsec_decrypt_copy(ctx, enc, enc_sz, dec, &dec_sz);
        TEST_ASSERT_EQUAL(ESP_OK, ret);
        TEST_ASSERT_EQUAL(len, dec_sz);
        TEST_ASSERT_EQUAL_MEMORY(orig, dec, len);

        ESP_LOGI(TAG, "Size %zu: PASS ✓", len);
        free(orig); free(enc); free(dec);
    }

    esp_eth_macsec_test_deinit(ctx);

    /* --- Part 5: AES-256 Support --- */
    ESP_LOGI(TAG, "--- Part 5: AES-256 Support ---");

#if CONFIG_MBEDTLS_AES_ONLY_128_BIT_KEY_LENGTH
    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_256, sizeof(test_sak_256), &ctx);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, ret);
    TEST_ASSERT_NULL(ctx);
#else
    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_256, sizeof(test_sak_256), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_NOT_NULL(ctx);

    memset(encrypted, 0, sizeof(encrypted));
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                       sizeof(test_plaintext_frame_1),
                                       encrypted, &encrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_HEX8(0x88, encrypted[12]);
    TEST_ASSERT_EQUAL_HEX8(0xE5, encrypted[13]);

    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted, encrypted_len, decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(test_plaintext_frame_1, decrypted, decrypted_len);
    ESP_LOGI(TAG, "AES-256 Roundtrip: PASS ✓");

    esp_eth_macsec_test_deinit(ctx);
#endif
    ESP_LOGI(TAG, "=== MACsec Crypto and Integrity: PASSED ===");
}

/*****************************************************************************
 * Test 2: MACsec Packet Flow and Stats
 * Covers: Multi-packet PN tracking, statistics, PN boundaries
 ****************************************************************************/

TEST_CASE("MACsec Packet Flow and Stats", "[macsec]")
{
    esp_eth_macsec_ctx_t *ctx = NULL;
    esp_err_t ret;
    const int NUM_PACKETS = 10;

    ESP_LOGI(TAG, "=== MACsec Packet Flow and Stats Test ===");

    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_1, sizeof(test_sak_1), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    uint8_t encrypted_frames[10][sizeof(test_plaintext_frame_1) + 32];
    size_t encrypted_lens[10];

    /* --- Part 1: TX with PN tracking --- */
    ESP_LOGI(TAG, "--- Part 1: TX with PN Tracking ---");

    for (int i = 0; i < NUM_PACKETS; i++) {
        uint32_t tx_pn_before = 0;
        ret = esp_eth_macsec_get_tx_sa_next_pn(ctx, 0, &tx_pn_before);
        TEST_ASSERT_EQUAL(ESP_OK, ret);

        ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                           sizeof(test_plaintext_frame_1),
                                           encrypted_frames[i], &encrypted_lens[i]);
        TEST_ASSERT_EQUAL(ESP_OK, ret);

        uint32_t tx_pn_after = 0;
        ret = esp_eth_macsec_get_tx_sa_next_pn(ctx, 0, &tx_pn_after);
        TEST_ASSERT_EQUAL(ESP_OK, ret);
        TEST_ASSERT_EQUAL(tx_pn_before + 1, tx_pn_after);
    }
    ESP_LOGI(TAG, "TX PN tracking: PASS ✓");

    /* --- Part 2: RX with PN tracking --- */
    ESP_LOGI(TAG, "--- Part 2: RX with PN Tracking ---");

    for (int i = 0; i < NUM_PACKETS; i++) {
        uint8_t decrypted[sizeof(test_plaintext_frame_1)];
        size_t decrypted_len = 0;

        ret = esp_eth_macsec_decrypt_copy(ctx, encrypted_frames[i], encrypted_lens[i],
                                           decrypted, &decrypted_len);
        TEST_ASSERT_EQUAL(ESP_OK, ret);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(test_plaintext_frame_1, decrypted, decrypted_len);
    }
    ESP_LOGI(TAG, "RX PN tracking: PASS ✓");

    /* --- Part 3: Statistics --- */
    ESP_LOGI(TAG, "--- Part 3: Statistics ---");

    esp_eth_macsec_stats_t stats;
    ret = esp_eth_macsec_get_stats(ctx, &stats);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(NUM_PACKETS, stats.tx_protected);
    TEST_ASSERT_EQUAL(NUM_PACKETS, stats.rx_validated);
    TEST_ASSERT_EQUAL(0, stats.rx_integrity_fail);
    ESP_LOGI(TAG, "Stats: TX=%llu, RX=%llu, AuthFail=%llu ✓",
             (unsigned long long)stats.tx_protected,
             (unsigned long long)stats.rx_validated,
             (unsigned long long)stats.rx_integrity_fail);

    /* --- Part 4: PN in encrypted frame --- */
    ESP_LOGI(TAG, "--- Part 4: PN Verification in Frame ---");

    uint8_t enc[128];
    size_t enc_len;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                       sizeof(test_plaintext_frame_1), enc, &enc_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    uint32_t frame_pn = ((uint32_t)enc[16] << 24) | ((uint32_t)enc[17] << 16) |
                        ((uint32_t)enc[18] << 8) | enc[19];
    ESP_LOGI(TAG, "PN in frame: %lu ✓", (unsigned long)frame_pn);

    esp_eth_macsec_test_deinit(ctx);
    ESP_LOGI(TAG, "=== MACsec Packet Flow and Stats: PASSED ===");
}

/*****************************************************************************
 * Test 3: MACsec Replay and SecTAG Regressions
 * Covers: authenticated replay commit, duplicate tracking, short length,
 * integrity-only TCI, TX PN exhaustion, and cipher/key-size validation.
 ****************************************************************************/

TEST_CASE("MACsec Replay and SecTAG Regressions", "[macsec][replay]")
{
    esp_eth_macsec_ctx_t *ctx = NULL;
    esp_err_t ret;
    uint8_t frames[4][sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD];
    size_t frame_lens[4] = {0};

    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_1, sizeof(test_sak_1), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_set_replay_protect(ctx, true, 3));

    for (size_t i = 0; i < 4; i++) {
        ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                          sizeof(test_plaintext_frame_1),
                                          frames[i], &frame_lens[i]);
        TEST_ASSERT_EQUAL(ESP_OK, ret);
    }

    /* A forged high PN must fail authentication without moving the replay
     * window. The authentic lower-PN frame must still be accepted afterward. */
    uint8_t forged[sizeof(frames[0])];
    memcpy(forged, frames[3], frame_lens[3]);
    forged[16] = 0x40;
    forged[17] = 0x00;
    forged[18] = 0x00;
    forged[19] = 0x00;

    uint8_t plain[sizeof(test_plaintext_frame_1)];
    size_t plain_len = 0;
    ret = esp_eth_macsec_decrypt_copy(ctx, forged, frame_lens[3], plain, &plain_len);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, ret);

    /* Establish PN 4 as the high-water mark. For a three-packet replay
     * window, PN 1 is exactly three behind and therefore out of window;
     * PNs 2 and 3 remain admissible once each. */
    ret = esp_eth_macsec_decrypt_copy(ctx, frames[3], frame_lens[3], plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    ret = esp_eth_macsec_decrypt_copy(ctx, frames[0], frame_lens[0], plain, &plain_len);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, ret);
    ret = esp_eth_macsec_decrypt_copy(ctx, frames[1], frame_lens[1], plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    ret = esp_eth_macsec_decrypt_copy(ctx, frames[1], frame_lens[1], plain, &plain_len);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, ret);
    ret = esp_eth_macsec_decrypt_copy(ctx, frames[2], frame_lens[2], plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    /* ES and SCB advertise SCI inference modes that the software SecY does
     * not implement. Reject them before authentication in both RX APIs. */
    for (size_t flag_idx = 0; flag_idx < 2; flag_idx++) {
        const uint8_t unsupported_flag = flag_idx == 0 ? 0x40 : 0x10;
        uint8_t unsupported[sizeof(frames[0])];
        memcpy(unsupported, frames[2], frame_lens[2]);
        unsupported[14] = (unsupported[14] & ~0x20) | unsupported_flag;

        ret = esp_eth_macsec_decrypt_copy(ctx, unsupported, frame_lens[2],
                                          plain, &plain_len);
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);

        uint8_t unsupported_in_place[sizeof(frames[0])];
        memcpy(unsupported_in_place, unsupported, frame_lens[2]);
        ret = esp_eth_macsec_decrypt(ctx, unsupported_in_place, frame_lens[2],
                                     &plain_len);
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);
    }

    /* PN zero is reserved for non-XPN MACsec and is malformed before replay
     * or authentication state is consulted. */
    uint8_t pn_zero[sizeof(frames[0])];
    memcpy(pn_zero, frames[2], frame_lens[2]);
    memset(pn_zero + 16, 0, 4);
    ret = esp_eth_macsec_decrypt_copy(ctx, pn_zero, frame_lens[2], plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);
    ret = esp_eth_macsec_decrypt(ctx, pn_zero, frame_lens[2], &plain_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);

    esp_eth_macsec_test_deinit(ctx);
    ctx = NULL;

    /* With replay protection disabled, authenticated duplicate/out-of-order
     * traffic is not rejected by dynamic high-water state. The configured
     * lowest-PN floor remains the only PN floor. */
    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_1, sizeof(test_sak_1), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_set_replay_protect(ctx, false, 0));

    uint8_t replay_off_frames[3][sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD];
    size_t replay_off_lens[3] = {0};
    for (size_t i = 0; i < 3; i++) {
        ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                          sizeof(test_plaintext_frame_1),
                                          replay_off_frames[i], &replay_off_lens[i]);
        TEST_ASSERT_EQUAL(ESP_OK, ret);
    }

    /* Enforcement is off: duplicate and out-of-order authenticated traffic is
     * accepted, but its PN history is still remembered. */
    ret = esp_eth_macsec_decrypt_copy(ctx, replay_off_frames[2], replay_off_lens[2],
                                      plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    ret = esp_eth_macsec_decrypt_copy(ctx, replay_off_frames[0], replay_off_lens[0],
                                      plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    ret = esp_eth_macsec_decrypt_copy(ctx, replay_off_frames[0], replay_off_lens[0],
                                      plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_set_replay_protect(ctx, true, 3));
    ret = esp_eth_macsec_decrypt_copy(ctx, replay_off_frames[0], replay_off_lens[0],
                                      plain, &plain_len);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, ret);

    esp_eth_macsec_test_deinit(ctx);
    ctx = NULL;

    /* Short Length may locate the ICV before minimum-frame Ethernet padding,
     * but it must never authorize an arbitrary unauthenticated trailer or a
     * decapsulated frame without a complete original EtherType. */
    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_1, sizeof(test_sak_1), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    uint8_t short_frame[sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD + 16];
    size_t short_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      short_frame, &short_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_UINT8(sizeof(test_plaintext_frame_1) - 12, short_frame[15]);

    memset(short_frame + short_len, 0xA5, 12);
    ret = esp_eth_macsec_decrypt_copy(ctx, short_frame, short_len + 12, plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);

    uint8_t runt_sl[sizeof(short_frame)];
    memcpy(runt_sl, short_frame, short_len);
    runt_sl[15] = 1;
    ret = esp_eth_macsec_decrypt_copy(ctx, runt_sl, short_len, plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ret);

    uint8_t min_plain[14] = {0};
    memcpy(min_plain, test_plaintext_frame_1, sizeof(min_plain));
    uint8_t min_protected[60] = {0};
    size_t min_protected_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, min_plain, sizeof(min_plain),
                                      min_protected, &min_protected_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_LESS_THAN(sizeof(min_protected), min_protected_len);
    TEST_ASSERT_EQUAL_UINT8(2, min_protected[15]);
    memset(min_protected + min_protected_len, 0, sizeof(min_protected) - min_protected_len);
    ret = esp_eth_macsec_decrypt_copy(ctx, min_protected, sizeof(min_protected),
                                      plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(sizeof(min_plain), plain_len);
    TEST_ASSERT_EQUAL_MEMORY(min_plain, plain, sizeof(min_plain));

    esp_eth_macsec_test_deinit(ctx);
    ctx = NULL;

    /* Integrity-only default GCM encoding keeps E and C clear. Use separate
     * TX and RX SecYs so SCI+PN remains a unique nonce namespace. */
    esp_eth_macsec_config_t integ_cfg = ESP_ETH_MACSEC_DEFAULT_CONFIG();
    integ_cfg.replay_protect = false;
    esp_eth_macsec_ctx_t *integ_rx_ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&integ_cfg, &ctx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&integ_cfg, &integ_rx_ctx));
    esp_eth_macsec_sa_t integ_sa = {
        .an = 1,
        .sak = test_sak_1,
        .sak_len = sizeof(test_sak_1),
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_NONE,
    };
    memcpy(integ_sa.sci, test_sci_1, sizeof(integ_sa.sci));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(ctx, &integ_sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(integ_rx_ctx, &integ_sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(ctx, integ_sa.an));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(integ_rx_ctx, integ_sa.an));

    uint8_t integrity_frame[sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD];
    size_t integrity_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      integrity_frame, &integrity_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_HEX8(1, integrity_frame[14] & 0x03);
    TEST_ASSERT_EQUAL_HEX8(0, integrity_frame[14] & 0x0C);
    ret = esp_eth_macsec_decrypt_copy(integ_rx_ctx, integrity_frame, integrity_len, plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_MEMORY(test_plaintext_frame_1, plain, plain_len);

    /* Copy RX must not publish integrity-only cleartext before ICV
     * verification. On failure the caller's clear output region stays
     * untouched and out_len remains zero. */
    uint8_t bad_integrity[sizeof(integrity_frame)];
    memcpy(bad_integrity, integrity_frame, integrity_len);
    bad_integrity[integrity_len - 1] ^= 0x01;
    uint8_t unauth_output[sizeof(test_plaintext_frame_1)];
    uint8_t untouched_output[sizeof(test_plaintext_frame_1)];
    memset(unauth_output, 0xA5, sizeof(unauth_output));
    memset(untouched_output, 0xA5, sizeof(untouched_output));
    plain_len = 123;
    ret = esp_eth_macsec_decrypt_copy(integ_rx_ctx, bad_integrity, integrity_len,
                                      unauth_output, &plain_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_CRC, ret);
    TEST_ASSERT_EQUAL(0, plain_len);
    TEST_ASSERT_EQUAL_MEMORY(untouched_output, unauth_output, sizeof(unauth_output));

    /* Integrity-only authenticates the entire clear MSDU. Exercise an
     * MTU-sized frame so RX cannot accidentally depend on a 50-byte
     * confidentiality-offset-sized AAD buffer. */
    const size_t mtu_frame_len = 1514;
    uint8_t *mtu_plain = malloc(mtu_frame_len);
    uint8_t *mtu_protected = malloc(mtu_frame_len + ESP_ETH_MACSEC_OVERHEAD);
    uint8_t *mtu_decrypted = malloc(mtu_frame_len);
    TEST_ASSERT_NOT_NULL(mtu_plain);
    TEST_ASSERT_NOT_NULL(mtu_protected);
    TEST_ASSERT_NOT_NULL(mtu_decrypted);

    memcpy(mtu_plain, test_plaintext_frame_1, 14);
    for (size_t i = 14; i < mtu_frame_len; i++) {
        mtu_plain[i] = (uint8_t)(i & 0xFF);
    }

    size_t mtu_protected_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, mtu_plain, mtu_frame_len,
                                      mtu_protected, &mtu_protected_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_HEX8(0, mtu_protected[14] & 0x0C);

    size_t mtu_decrypted_len = 0;
    ret = esp_eth_macsec_decrypt_copy(integ_rx_ctx, mtu_protected, mtu_protected_len,
                                      mtu_decrypted, &mtu_decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(mtu_frame_len, mtu_decrypted_len);
    TEST_ASSERT_EQUAL_MEMORY(mtu_plain, mtu_decrypted, mtu_frame_len);

    mtu_protected[mtu_protected_len - 17] ^= 0x01;
    ret = esp_eth_macsec_decrypt_copy(integ_rx_ctx, mtu_protected, mtu_protected_len,
                                      mtu_decrypted, &mtu_decrypted_len);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, ret);

    free(mtu_decrypted);
    free(mtu_protected);
    free(mtu_plain);

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(integ_rx_ctx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(ctx));
    ctx = NULL;

    /* Confidentiality offset may cover the entire secured payload. In that
     * case there are no changed/encrypted octets and E/C remain clear even
     * though the SA policy is confidentiality-enabled. */
    esp_eth_macsec_config_t offset_cfg = ESP_ETH_MACSEC_DEFAULT_CONFIG();
    offset_cfg.replay_protect = false;
    esp_eth_macsec_ctx_t *offset_rx_ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&offset_cfg, &ctx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&offset_cfg, &offset_rx_ctx));
    esp_eth_macsec_sa_t offset_sa = {
        .an = 0,
        .sak = test_sak_1,
        .sak_len = sizeof(test_sak_1),
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_50,
    };
    memcpy(offset_sa.sci, test_sci_1, sizeof(offset_sa.sci));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(ctx, &offset_sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(offset_rx_ctx, &offset_sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(ctx, offset_sa.an));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(offset_rx_ctx, offset_sa.an));

    uint8_t offset_frame[sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD];
    size_t offset_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      offset_frame, &offset_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_HEX8(0, offset_frame[14] & 0x0C);
    ret = esp_eth_macsec_decrypt_copy(offset_rx_ctx, offset_frame, offset_len, plain, &plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_MEMORY(test_plaintext_frame_1, plain, plain_len);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(offset_rx_ctx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(ctx));
    ctx = NULL;

    /* TX PN exhaustion is terminal for the SA and must never wrap to zero. */
    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_1, sizeof(test_sak_1), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_set_tx_pn(ctx, UINT32_MAX - 1));

    uint8_t exhausted_frame[sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD];
    size_t exhausted_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      exhausted_frame, &exhausted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    uint32_t frame_pn = ((uint32_t)exhausted_frame[16] << 24) |
                        ((uint32_t)exhausted_frame[17] << 16) |
                        ((uint32_t)exhausted_frame[18] << 8) |
                        exhausted_frame[19];
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX - 1, frame_pn);

    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      exhausted_frame, &exhausted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    frame_pn = ((uint32_t)exhausted_frame[16] << 24) |
               ((uint32_t)exhausted_frame[17] << 16) |
               ((uint32_t)exhausted_frame[18] << 8) |
               exhausted_frame[19];
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, frame_pn);

    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      exhausted_frame, &exhausted_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ret);

    uint32_t tx_pn = UINT32_MAX;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_get_tx_sa_next_pn(ctx, 0, &tx_pn));
    TEST_ASSERT_EQUAL_UINT32(0, tx_pn);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_macsec_set_tx_sa_next_pn(ctx, 0, 1));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_tx_sa(ctx, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_macsec_enable_tx_sa(ctx, 0));
    esp_eth_macsec_test_deinit(ctx);

    /* Public cipher selection must reject a SAK of the wrong size. */
    esp_eth_macsec_config_t macsec_cfg = ESP_ETH_MACSEC_DEFAULT_CONFIG();
    macsec_cfg.cipher = ESP_ETH_MACSEC_CIPHER_GCM_AES_128;
    ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&macsec_cfg, &ctx));
    esp_eth_macsec_sa_t bad_sa = {
        .an = 0,
        .sak = test_sak_256,
        .sak_len = sizeof(test_sak_256),
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0,
    };
    memcpy(bad_sa.sci, test_sci_1, sizeof(bad_sa.sci));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_eth_macsec_install_tx_sa(ctx, &bad_sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(ctx));

#if CONFIG_MBEDTLS_AES_ONLY_128_BIT_KEY_LENGTH
    macsec_cfg.cipher = ESP_ETH_MACSEC_CIPHER_GCM_AES_256;
    ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, esp_eth_macsec_init(&macsec_cfg, &ctx));
    TEST_ASSERT_NULL(ctx);
#endif
}


/*****************************************************************************
 * Test 4: MACsec Confidentiality Offsets and Explicit SCI
 * Covers: explicit-SCI SecTAG form, partial-cleartext offsets
 * 30/50, copy/in-place RX, and explicit-SCI mismatch rejection.
 ****************************************************************************/

TEST_CASE("MACsec Confidentiality Offsets and Explicit SCI", "[macsec][sectag]")
{
    uint8_t plaintext[128] = {0};
    memcpy(plaintext, test_plaintext_frame_1, 14);
    for (size_t i = 14; i < sizeof(plaintext); i++) {
        plaintext[i] = (uint8_t)(0x40U + (i & 0x3FU));
    }

    const esp_eth_macsec_conf_offset_t offsets[] = {
        ESP_ETH_MACSEC_CONF_OFFSET_30,
        ESP_ETH_MACSEC_CONF_OFFSET_50,
    };

    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        esp_eth_macsec_config_t config = ESP_ETH_MACSEC_DEFAULT_CONFIG();
        config.always_include_sci = true;
        config.replay_protect = false;

        esp_eth_macsec_ctx_t *ctx = NULL;
        esp_eth_macsec_ctx_t *rx_ctx = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &ctx));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &rx_ctx));
        TEST_ASSERT_NOT_NULL(ctx);
        TEST_ASSERT_NOT_NULL(rx_ctx);

        esp_eth_macsec_sa_t sa = {
            .an = 0,
            .sak = test_sak_1,
            .sak_len = sizeof(test_sak_1),
            .conf_offset = offsets[i],
            .initial_pn = 1,
        };
        memcpy(sa.sci, test_sci_1, sizeof(sa.sci));

        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(ctx, &sa));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(rx_ctx, &sa));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(ctx, sa.an));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(rx_ctx, sa.an));

        uint8_t encrypted[sizeof(plaintext) + ESP_ETH_MACSEC_OVERHEAD] = {0};
        size_t encrypted_len = 0;
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_encrypt_copy(ctx, plaintext, sizeof(plaintext),
                                                              encrypted, &encrypted_len));

        /* Explicit-SCI mode and partial confidentiality
         * must set both E and C when protected data remains after the offset. */
        TEST_ASSERT_NOT_EQUAL(0, encrypted[14] & 0x20);
        TEST_ASSERT_EQUAL_HEX8(0x0C, encrypted[14] & 0x0C);
        TEST_ASSERT_EQUAL_MEMORY(test_sci_1, encrypted + 20, sizeof(test_sci_1));

        const size_t data_start = 28; /* DA/SA + 0x88E5 + TCI/SL/PN + SCI */
        const size_t clear_len = (size_t)offsets[i];
        TEST_ASSERT_EQUAL_MEMORY(plaintext + 12, encrypted + data_start, clear_len);
        TEST_ASSERT_NOT_EQUAL(0, memcmp(plaintext + 12 + clear_len,
                                        encrypted + data_start + clear_len,
                                        sizeof(plaintext) - 12 - clear_len));

        uint8_t decrypted[sizeof(plaintext)] = {0};
        size_t decrypted_len = 0;
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_decrypt_copy(rx_ctx, encrypted, encrypted_len,
                                                              decrypted, &decrypted_len));
        TEST_ASSERT_EQUAL(sizeof(plaintext), decrypted_len);
        TEST_ASSERT_EQUAL_MEMORY(plaintext, decrypted, sizeof(plaintext));

        /* Production RX uses the in-place decrypt path. Replay enforcement is
         * disabled here so the same authenticated frame can qualify both APIs. */
        uint8_t in_place[sizeof(encrypted)] = {0};
        memcpy(in_place, encrypted, encrypted_len);
        size_t in_place_len = 0;
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_decrypt(rx_ctx, in_place, encrypted_len,
                                                         &in_place_len));
        TEST_ASSERT_EQUAL(sizeof(plaintext), in_place_len);
        TEST_ASSERT_EQUAL_MEMORY(plaintext, in_place, sizeof(plaintext));

        uint8_t wrong_sci[sizeof(encrypted)] = {0};
        memcpy(wrong_sci, encrypted, encrypted_len);
        wrong_sci[20] ^= 0x01;
        TEST_ASSERT_NOT_EQUAL(ESP_OK, esp_eth_macsec_decrypt_copy(rx_ctx, wrong_sci, encrypted_len,
                                                                  decrypted, &decrypted_len));

        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(rx_ctx));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(ctx));
    }
}

/*****************************************************************************
 * Directional SA independence and full AN capacity
 ****************************************************************************/

TEST_CASE("MACsec directional SAs are independent", "[macsec][sa]")
{
    esp_eth_macsec_config_t config = ESP_ETH_MACSEC_DEFAULT_CONFIG();
    config.always_include_sci = true;
    config.replay_protect = false;

    esp_eth_macsec_ctx_t *a = NULL;
    esp_eth_macsec_ctx_t *b = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &a));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &b));

    /* A's TX key is B's RX key and vice versa. Same AN, intentionally
     * different local TX/RX SAKs, matching Linux/ip-macsec semantics. */
    esp_eth_macsec_sa_t a_tx = {
        .sak = test_sak_1,
        .sak_len = sizeof(test_sak_1),
        .an = 0,
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0,
        .initial_pn = 1,
    };
    esp_eth_macsec_sa_t a_rx = a_tx;
    a_rx.sak = test_sak_2;
    memcpy(a_tx.sci, test_sci_1, sizeof(a_tx.sci));
    memcpy(a_rx.sci, test_sci_2, sizeof(a_rx.sci));

    esp_eth_macsec_sa_t b_tx = a_rx;
    esp_eth_macsec_sa_t b_rx = a_tx;

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(a, &a_tx));

    /* AN is direction-scoped, but the GCM nonce namespace is not: the same
     * SAK+SCI must never be configured in both directions with independent
     * PN allocators. Different directional SAKs at the same AN remain valid. */
    esp_eth_macsec_sa_t nonce_collision_rx = a_tx;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_macsec_install_rx_sa(a, &nonce_collision_rx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(a, &a_rx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(b, &b_tx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(b, &b_rx));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(a, 0));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(a, 0));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(b, 0));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(b, 0));

    uint8_t protected_frame[sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD] = {0};
    uint8_t recovered[sizeof(test_plaintext_frame_1)] = {0};
    size_t protected_len = 0;
    size_t recovered_len = 0;

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_encrypt_copy(a, test_plaintext_frame_1,
                                                          sizeof(test_plaintext_frame_1),
                                                          protected_frame, &protected_len));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_decrypt_copy(b, protected_frame, protected_len,
                                                          recovered, &recovered_len));
    TEST_ASSERT_EQUAL(sizeof(test_plaintext_frame_1), recovered_len);
    TEST_ASSERT_EQUAL_MEMORY(test_plaintext_frame_1, recovered, recovered_len);

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_encrypt_copy(b, test_plaintext_frame_1,
                                                          sizeof(test_plaintext_frame_1),
                                                          protected_frame, &protected_len));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_decrypt_copy(a, protected_frame, protected_len,
                                                          recovered, &recovered_len));
    TEST_ASSERT_EQUAL(sizeof(test_plaintext_frame_1), recovered_len);
    TEST_ASSERT_EQUAL_MEMORY(test_plaintext_frame_1, recovered, recovered_len);

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(b));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(a));

    /* One SecY must also be able to hold every legal AN in both directions.
     * Give each same-direction SA a distinct key so each has its own nonce
     * namespace while keeping one SCI per direction. */
    esp_eth_macsec_ctx_t *ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&config, &ctx));

    uint8_t tx_keys[4][sizeof(test_sak_1)];
    uint8_t rx_keys[4][sizeof(test_sak_2)];
    for (uint8_t an = 0; an < 4; an++) {
        memcpy(tx_keys[an], test_sak_1, sizeof(test_sak_1));
        memcpy(rx_keys[an], test_sak_2, sizeof(test_sak_2));
        tx_keys[an][0] ^= (uint8_t)(0x10U * an);
        rx_keys[an][0] ^= (uint8_t)(0x10U * an);

        esp_eth_macsec_sa_t tx = {
            .sak = tx_keys[an],
            .sak_len = sizeof(tx_keys[an]),
            .an = an,
            .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0,
            .initial_pn = (uint32_t)an + 1,
        };
        esp_eth_macsec_sa_t rx = {
            .sak = rx_keys[an],
            .sak_len = sizeof(rx_keys[an]),
            .an = an,
            .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0,
            .initial_pn = (uint32_t)an + 1,
        };
        memcpy(tx.sci, test_sci_1, sizeof(tx.sci));
        memcpy(rx.sci, test_sci_1, sizeof(rx.sci));

        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(ctx, &tx));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_rx_sa(ctx, &rx));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(ctx, an));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(ctx, an));
    }

    uint8_t all_an_frame[sizeof(test_plaintext_frame_1) + ESP_ETH_MACSEC_OVERHEAD] = {0};
    size_t all_an_len = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                                          sizeof(test_plaintext_frame_1),
                                                          all_an_frame, &all_an_len));
    TEST_ASSERT_EQUAL_UINT8(3, all_an_frame[14] & 0x03);

    for (uint8_t an = 0; an < 4; an++) {
        uint32_t tx_pn = 0;
        uint32_t rx_pn = 0;
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_get_tx_sa_next_pn(ctx, an, &tx_pn));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_get_rx_sa_lowest_pn(ctx, an, &rx_pn));
        TEST_ASSERT_GREATER_THAN(0, tx_pn);
        TEST_ASSERT_GREATER_THAN(0, rx_pn);
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_tx_sa(ctx, an));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_rx_sa(ctx, an));
    }
    for (uint8_t an = 0; an < 4; an++) {
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_delete_tx_sa(ctx, an));
        TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_delete_rx_sa(ctx, an));
    }

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(ctx));
}

/*****************************************************************************
 * Test 5: MACsec Key Rotation and Thread Safety
 * Covers: explicit SA create/enable/disable/delete, overlapping ANs,
 * per-SA PN monotonicity, concurrent TX/RX
 ****************************************************************************/

typedef struct {
    esp_eth_macsec_ctx_t *ctx;
    _Atomic int tx_count;
    _Atomic int rx_count;
    _Atomic int tx_errors;
    _Atomic int rx_errors;
    SemaphoreHandle_t start_sem;
    SemaphoreHandle_t done_sem;
    _Atomic bool stop;
    uint8_t encrypted_frame[128];
    size_t encrypted_len;
} concurrent_test_state_t;

static void tx_encrypt_task(void *arg)
{
    concurrent_test_state_t *state = (concurrent_test_state_t *)arg;
    uint8_t plaintext[64], encrypted[128];
    size_t encrypted_len;

    memcpy(plaintext, test_plaintext_frame_1, sizeof(test_plaintext_frame_1));
    memset(plaintext + sizeof(test_plaintext_frame_1), 0xAA,
           sizeof(plaintext) - sizeof(test_plaintext_frame_1));

    xSemaphoreTake(state->start_sem, portMAX_DELAY);
    xSemaphoreGive(state->start_sem);

    while (!atomic_load(&state->stop)) {
        esp_err_t ret = esp_eth_macsec_encrypt_copy(state->ctx, plaintext,
                                                     sizeof(plaintext),
                                                     encrypted, &encrypted_len);
        if (ret == ESP_OK) {
            atomic_fetch_add(&state->tx_count, 1);
        } else {
            atomic_fetch_add(&state->tx_errors, 1);
        }
        vTaskDelay(1);
    }
    xSemaphoreGive(state->done_sem);
    /* The test frees this task with unity_utils_task_delete(); a self-delete
     * would leave its stack to the idle task, possibly past the leak check. */
    vTaskSuspend(NULL);
}

static void rx_decrypt_task(void *arg)
{
    concurrent_test_state_t *state = (concurrent_test_state_t *)arg;
    uint8_t decrypted[64];
    size_t decrypted_len;

    xSemaphoreTake(state->start_sem, portMAX_DELAY);
    xSemaphoreGive(state->start_sem);

    while (!atomic_load(&state->stop)) {
        esp_err_t ret = esp_eth_macsec_decrypt_copy(state->ctx, state->encrypted_frame,
                                                     state->encrypted_len,
                                                     decrypted, &decrypted_len);
        if (ret == ESP_OK) {
            atomic_fetch_add(&state->rx_count, 1);
        } else {
            atomic_fetch_add(&state->rx_errors, 1);
        }
        vTaskDelay(1);
    }
    xSemaphoreGive(state->done_sem);
    /* The test frees this task with unity_utils_task_delete(); a self-delete
     * would leave its stack to the idle task, possibly past the leak check. */
    vTaskSuspend(NULL);
}

TEST_CASE("MACsec Key Rotation and Thread Safety", "[macsec][thread]")
{
    esp_eth_macsec_ctx_t *ctx = NULL;
    esp_err_t ret;

    ESP_LOGI(TAG, "=== MACsec Key Rotation and Thread Safety Test ===");

    ret = esp_eth_macsec_test_init(test_sci_1, test_sak_1, sizeof(test_sak_1), &ctx);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    /* --- Part 1: Key Rotation with Different ANs --- */
    ESP_LOGI(TAG, "--- Part 1: Key Rotation with Different ANs ---");

    /* TX/RX with AN=0 */
    uint8_t encrypted_an0[sizeof(test_plaintext_frame_1) + 32];
    size_t encrypted_len_an0 = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                       sizeof(test_plaintext_frame_1),
                                       encrypted_an0, &encrypted_len_an0);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    uint8_t tci_an0 = encrypted_an0[14];
    TEST_ASSERT_EQUAL(0, tci_an0 & 0x03);
    ESP_LOGI(TAG, "AN=0 encrypt: PASS (TCI=0x%02x)", tci_an0);

    uint8_t decrypted[sizeof(test_plaintext_frame_1)];
    size_t decrypted_len = 0;
    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted_an0, encrypted_len_an0,
                                       decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    ESP_LOGI(TAG, "AN=0 decrypt: PASS ✓");

    /* Reusing the same SAK+SCI under another AN would reuse the GCM nonce
     * namespace because AN is not part of SCI||PN. Reject it in either
     * direction before staging a replacement. */
    esp_eth_macsec_sa_t nonce_reuse_sa = {
        .an = 2,
        .sak = test_sak_1,
        .sak_len = sizeof(test_sak_1),
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0,
        .initial_pn = 100,
    };
    memcpy(nonce_reuse_sa.sci, test_sci_1, sizeof(nonce_reuse_sa.sci));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_macsec_install_tx_sa(ctx, &nonce_reuse_sa));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      esp_eth_macsec_install_rx_sa(ctx, &nonce_reuse_sa));

    /* Create/stage a genuinely new key generation with AN=1. Creation alone
     * must not publish it. */
    esp_eth_macsec_sa_t new_sa = {
        .an = 1,
        .sak = test_sak_2,
        .sak_len = sizeof(test_sak_2),
        .conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0,
        .initial_pn = 7,
    };
    memcpy(new_sa.sci, test_sci_1, sizeof(new_sa.sci));

    ret = esp_eth_macsec_install_tx_sa(ctx, &new_sa);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    /* RX represents a peer Secure Channel. It uses the same distributed SAK
     * but a different SCI, so its independent PN space cannot collide with
     * the local TX nonce namespace. */
    esp_eth_macsec_sa_t new_rx_sa = new_sa;
    memcpy(new_rx_sa.sci, test_sci_2, sizeof(new_rx_sa.sci));
    ret = esp_eth_macsec_install_rx_sa(ctx, &new_rx_sa);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    /* TX remains on the already-enabled AN=0 until the control plane explicitly enables AN=1. */
    uint8_t staged_frame[sizeof(test_plaintext_frame_1) + 32];
    size_t staged_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      staged_frame, &staged_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_UINT8(0, staged_frame[14] & 0x03);

    /* Per-SA PN state is independent and monotonic while the SA is staged. */
    uint32_t an1_tx_pn = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_get_tx_sa_next_pn(ctx, 1, &an1_tx_pn));
    TEST_ASSERT_EQUAL_UINT32(7, an1_tx_pn);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_set_tx_sa_next_pn(ctx, 1, 9));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_macsec_set_tx_sa_next_pn(ctx, 1, 8));

    uint32_t an1_rx_pn = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_get_rx_sa_lowest_pn(ctx, 1, &an1_rx_pn));
    TEST_ASSERT_EQUAL_UINT32(7, an1_rx_pn);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_set_rx_sa_lowest_pn(ctx, 1, 8));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_eth_macsec_set_rx_sa_lowest_pn(ctx, 1, 7));

    /* Explicit enable publishes the new generation while the old RX generation remains valid. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_rx_sa(ctx, 1));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(ctx, 1));

    uint8_t encrypted_an1[sizeof(test_plaintext_frame_1) + 32];
    size_t encrypted_len_an1 = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      encrypted_an1, &encrypted_len_an1);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL_UINT8(1, encrypted_an1[14] & 0x03);

    esp_eth_macsec_config_t peer_cfg = ESP_ETH_MACSEC_DEFAULT_CONFIG();
    peer_cfg.replay_protect = false;
    esp_eth_macsec_ctx_t *peer_ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_init(&peer_cfg, &peer_ctx));
    esp_eth_macsec_sa_t peer_tx_sa = new_rx_sa;
    peer_tx_sa.initial_pn = 9;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_install_tx_sa(peer_ctx, &peer_tx_sa));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(peer_ctx, peer_tx_sa.an));

    uint8_t peer_encrypted_an1[sizeof(test_plaintext_frame_1) + 32];
    size_t peer_encrypted_len_an1 = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_encrypt_copy(peer_ctx, test_plaintext_frame_1,
                                                          sizeof(test_plaintext_frame_1),
                                                          peer_encrypted_an1,
                                                          &peer_encrypted_len_an1));

    /* Both generations overlap. Observing traffic on the new AN must never retire the old SA. */
    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted_an0, encrypted_len_an0,
                                      decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    ret = esp_eth_macsec_decrypt_copy(ctx, peer_encrypted_an1, peer_encrypted_len_an1,
                                      decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    /* Authenticated frames whose E/C bits disagree with the configured RX SA
     * confidentiality policy are rejected before plaintext is exposed. */
    uint8_t policy_mismatch[sizeof(peer_encrypted_an1)];
    memcpy(policy_mismatch, peer_encrypted_an1, peer_encrypted_len_an1);
    policy_mismatch[14] &= ~(0x08 | 0x04);
    ret = esp_eth_macsec_decrypt_copy(ctx, policy_mismatch, peer_encrypted_len_an1,
                                      decrypted, &decrypted_len);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, ret);

    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted_an0, encrypted_len_an0,
                                      decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    /* Retirement is an explicit control-plane action: disable first, then delete. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_rx_sa(ctx, 0));
    ret = esp_eth_macsec_decrypt_copy(ctx, encrypted_an0, encrypted_len_an0,
                                      decrypted, &decrypted_len);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_delete_rx_sa(ctx, 0));

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_tx_sa(ctx, 0));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_delete_tx_sa(ctx, 0));

    /* New RX AN remains operational after old generation deletion. */
    ret = esp_eth_macsec_decrypt_copy(ctx, peer_encrypted_an1, peer_encrypted_len_an1,
                                      decrypted, &decrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    /* With no fallback TX generation, disabling the selected TX SA must fail
     * closed immediately rather than spin or reuse a disabled SA. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_tx_sa(ctx, 1));
    size_t disabled_tx_len = 0;
    ret = esp_eth_macsec_encrypt_copy(ctx, test_plaintext_frame_1,
                                      sizeof(test_plaintext_frame_1),
                                      staged_frame, &disabled_tx_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ret);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_enable_tx_sa(ctx, 1));

    /* --- Part 2: PN Atomicity --- */
    ESP_LOGI(TAG, "--- Part 2: PN Atomicity ---");

    uint32_t initial_tx_pn;
    ret = esp_eth_macsec_get_tx_sa_next_pn(ctx, 1, &initial_tx_pn);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    uint8_t plaintext[64], encrypted[128];
    memcpy(plaintext, test_plaintext_frame_1, sizeof(test_plaintext_frame_1));
    size_t enc_len;

    const int num_ops = 50;
    for (int i = 0; i < num_ops; i++) {
        ret = esp_eth_macsec_encrypt_copy(ctx, plaintext, sizeof(plaintext),
                                          encrypted, &enc_len);
        TEST_ASSERT_EQUAL(ESP_OK, ret);
    }

    uint32_t final_tx_pn;
    ret = esp_eth_macsec_get_tx_sa_next_pn(ctx, 1, &final_tx_pn);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(initial_tx_pn + num_ops, final_tx_pn);
    ESP_LOGI(TAG, "PN atomicity: initial=%lu, final=%lu ✓",
             (unsigned long)initial_tx_pn, (unsigned long)final_tx_pn);

    /* --- Part 3: Concurrent TX/RX --- */
    ESP_LOGI(TAG, "--- Part 3: Concurrent TX/RX ---");

    concurrent_test_state_t state = {
        .ctx = ctx,
        .start_sem = xSemaphoreCreateBinary(),
        .done_sem = xSemaphoreCreateCounting(2, 0),
    };
    atomic_init(&state.tx_count, 0);
    atomic_init(&state.rx_count, 0);
    atomic_init(&state.tx_errors, 0);
    atomic_init(&state.rx_errors, 0);
    atomic_init(&state.stop, false);
    TEST_ASSERT_NOT_NULL(state.start_sem);
    TEST_ASSERT_NOT_NULL(state.done_sem);

    /* Pre-encrypt a peer frame for the local RX task. */
    ret = esp_eth_macsec_encrypt_copy(peer_ctx, plaintext, sizeof(plaintext),
                                      state.encrypted_frame, &state.encrypted_len);
    TEST_ASSERT_EQUAL(ESP_OK, ret);
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_deinit(peer_ctx));
    peer_ctx = NULL;

    TaskHandle_t tx_task = NULL;
    TaskHandle_t rx_task = NULL;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(tx_encrypt_task, "tx_encrypt", 4096, &state, 3, &tx_task));
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(rx_decrypt_task, "rx_decrypt", 4096, &state, 3, &rx_task));

    vTaskDelay(pdMS_TO_TICKS(50));
    xSemaphoreGive(state.start_sem);
    vTaskDelay(pdMS_TO_TICKS(150));

    /* Exercise independent TX/RX retirement barriers while both datapath
     * workers are still running. Each directional slot must drain its admitted
     * users before metadata or key material can be reclaimed. */
    int tx_before_retire = atomic_load(&state.tx_count);
    int rx_before_retire = atomic_load(&state.rx_count);
    TEST_ASSERT_GREATER_THAN(0, tx_before_retire);
    TEST_ASSERT_GREATER_THAN(0, rx_before_retire);

    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_tx_sa(ctx, 1));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_delete_tx_sa(ctx, 1));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_disable_rx_sa(ctx, 1));
    TEST_ASSERT_EQUAL(ESP_OK, esp_eth_macsec_delete_rx_sa(ctx, 1));

    vTaskDelay(pdMS_TO_TICKS(100));
    atomic_store(&state.stop, true);

    /* Join both workers before deleting synchronization objects or the MACsec
     * context. A fixed sleep here can race with a task still touching state. */
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(state.done_sem, pdMS_TO_TICKS(2000)));
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(state.done_sem, pdMS_TO_TICKS(2000)));
    unity_utils_task_delete(tx_task);
    unity_utils_task_delete(rx_task);

    int tx_count = atomic_load(&state.tx_count);
    int rx_count = atomic_load(&state.rx_count);
    int tx_errors = atomic_load(&state.tx_errors);
    int rx_errors = atomic_load(&state.rx_errors);
    ESP_LOGI(TAG, "Concurrent: TX=%d, RX=%d, TX_err=%d, RX_err=%d",
             tx_count, rx_count, tx_errors, rx_errors);

    /* Errors after the explicit disable/delete boundary are expected; the
     * regression is that retirement completes without racing metadata/UAF. */
    TEST_ASSERT_GREATER_OR_EQUAL(tx_before_retire, tx_count);
    TEST_ASSERT_GREATER_OR_EQUAL(rx_before_retire, rx_count);
    TEST_ASSERT_GREATER_THAN(0, tx_count);
    TEST_ASSERT_GREATER_THAN(0, rx_count);
    TEST_ASSERT_GREATER_THAN(0, tx_errors);
    TEST_ASSERT_GREATER_THAN(0, rx_errors);

    vSemaphoreDelete(state.done_sem);
    vSemaphoreDelete(state.start_sem);
    ESP_LOGI(TAG, "Concurrent TX/RX: PASS ✓");

    esp_eth_macsec_test_deinit(ctx);
    ESP_LOGI(TAG, "=== MACsec Key Rotation and Thread Safety: PASSED ===");
}
