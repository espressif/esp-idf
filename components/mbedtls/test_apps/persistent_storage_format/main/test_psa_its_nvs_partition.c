/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Tests for esp_psa_its_set_custom_partition().
 *
 * Built in two configs: psa_its_nvs_partition, with
 * CONFIG_MBEDTLS_PSA_ITS_CUSTOM_PARTITION_ENCRYPTED_ONLY (the default), and
 * psa_its_nvs_partition_plain, without it. The tests initialize ITS_PART
 * themselves, as an application must, with fixed NVS encryption keys.
 *
 * Every case is tagged [leaks], so Unity resets the chip after it and each
 * case starts from a boot in which PSA ITS has not been used. (This app's own
 * tearDown() still checks leaks; the configs raise the threshold, since NVS
 * keeps initialized partitions allocated.) app_main() erases "nvs" and
 * ITS_PART at every boot, except the boot into the next stage of a
 * multi-stage case (see psa_its_nvs_partition_boot_erase()).
 */

#include <stdlib.h>
#include <string.h>
#include "unity.h"
#include "sdkconfig.h"

#if CONFIG_TEST_PSA_ITS_NVS_PARTITION

#include "esp_attr.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "psa/internal_trusted_storage.h"
#include "esp_psa_its.h"
#include "esp_psa_its_nvs.h"

#define ITS_PART            "psa_keys"
/* Below CONFIG_MBEDTLS_PSA_ITS_CUSTOM_BACKEND_UID_MIN, so stored in NVS */
#define TEST_UID            0x2001U
#define TEST_KEY_ID         0x2002U
#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
#define CUSTOM_UID          ((psa_storage_uid_t)CONFIG_MBEDTLS_PSA_ITS_CUSTOM_BACKEND_UID_MIN)
#endif

/* Distinctive data, searched for in the raw partition to tell plaintext
 * storage from encrypted storage. */
static const uint8_t s_pattern[32] = {
    0x9e, 0x37, 0x79, 0xb9, 0x7f, 0x4a, 0x7c, 0x15, 0xf3, 0x9c, 0xc0, 0x60, 0x5c, 0xed, 0xc8, 0x34,
    0x10, 0x82, 0x27, 0x6b, 0xf3, 0xa2, 0x72, 0x51, 0xe6, 0xd2, 0x4e, 0x1b, 0xc4, 0x8f, 0x3a, 0x95,
};

/* Fixed NVS encryption keys; they only need to differ from all-0xFF. Not const,
 * since the NVS init functions take a non-const pointer. */
static nvs_sec_cfg_t s_test_sec_cfg = {
    .eky = { [0 ... NVS_KEY_SIZE - 1] = 0x5A },
    .tky = { [0 ... NVS_KEY_SIZE - 1] = 0xA5 },
};

/* Initialize ITS_PART with NVS encryption, as an application would. */
static void init_its_part_encrypted(void)
{
    TEST_ESP_OK(nvs_flash_secure_init_partition(ITS_PART, &s_test_sec_cfg));
}

/* Initialize ITS_PART so that the setter accepts it in this config:
 * encrypted when encryption is required, plain otherwise. */
static void init_its_part(void)
{
#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_PARTITION_ENCRYPTED_ONLY
    TEST_ESP_OK(nvs_flash_secure_init_partition(ITS_PART, &s_test_sec_cfg));
#else
    TEST_ESP_OK(nvs_flash_init_partition(ITS_PART));
#endif
}

/* Initialize ITS_PART and make it the PSA ITS partition. */
static void set_its_part(void)
{
    init_its_part();
    TEST_ASSERT_EQUAL(PSA_SUCCESS, esp_psa_its_set_custom_partition(ITS_PART));
}

/* Number of entries in the PSA ITS namespace of an initialized partition. */
static size_t its_entry_count(const char *part)
{
    nvs_iterator_t it = NULL;
    size_t count = 0;
    esp_err_t err = nvs_entry_find(part, ESP_PSA_ITS_NVS_NAMESPACE, NVS_TYPE_ANY, &it);

    while (err == ESP_OK) {
        count++;
        err = nvs_entry_next(&it);
    }
    TEST_ASSERT_EQUAL(ESP_ERR_NVS_NOT_FOUND, err);
    nvs_release_iterator(it);
    return count;
}

/* True if s_pattern appears anywhere in the raw flash of the partition. */
static bool raw_partition_contains_pattern(const char *part)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_DATA_NVS, part);
    TEST_ASSERT_NOT_NULL(p);
    uint8_t *buf = malloc(p->size);
    TEST_ASSERT_NOT_NULL(buf);
    /* ITS_PART is not flagged for flash encryption, so this reads the bytes
     * exactly as NVS wrote them. */
    TEST_ESP_OK(esp_partition_read_raw(p, 0, buf, p->size));
    bool found = memmem(buf, p->size, s_pattern, sizeof(s_pattern)) != NULL;
    free(buf);
    return found;
}

static void read_back_equals(psa_storage_uid_t uid, const uint8_t *expected, size_t len)
{
    uint8_t buf[sizeof(s_pattern)] = { 0 };
    size_t out_len = 0;

    TEST_ASSERT_LESS_OR_EQUAL(sizeof(buf), len);
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_its_get(uid, 0, len, buf, &out_len));
    TEST_ASSERT_EQUAL(len, out_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, buf, len);
}

/* Store s_pattern under TEST_UID. */
static void store_pattern(void)
{
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_its_set(TEST_UID, sizeof(s_pattern), s_pattern,
                                               PSA_STORAGE_FLAG_NONE));
}

/* After a failed setter call, ITS calls fail instead of falling back to
 * "nvs", and nothing reaches "nvs". */
static void expect_its_blocked(void)
{
    struct psa_storage_info_t info;

    TEST_ASSERT_EQUAL(PSA_ERROR_STORAGE_FAILURE, psa_its_get_info(TEST_UID, &info));
    TEST_ASSERT_EQUAL(PSA_ERROR_STORAGE_FAILURE, psa_its_set(TEST_UID, sizeof(s_pattern), s_pattern,
                                                             PSA_STORAGE_FLAG_NONE));
    TEST_ASSERT_EQUAL(0, its_entry_count(NVS_DEFAULT_PART_NAME));
}

/* Store s_pattern, check it reads back, and report whether it is in the
 * raw partition in plaintext. */
static bool store_pattern_is_plaintext(void)
{
    store_pattern();
    read_back_equals(TEST_UID, s_pattern, sizeof(s_pattern));
    return raw_partition_contains_pattern(ITS_PART);
}

/* Set by a multi-stage case right before it restarts, so that the next boot
 * keeps the partitions for its next stage. RTC_NOINIT survives esp_restart();
 * a random power-on value matches the magic with negligible probability. */
#define KEEP_PARTITIONS_MAGIC 0x4B505354U
static RTC_NOINIT_ATTR uint32_t s_keep_partitions;

/* Called by app_main() before nvs_flash_init(). Every boot starts from empty
 * NVS so that no test depends on data left by an earlier one, except the boot
 * into the next stage of a multi-stage case. The marker counts once. */
void psa_its_nvs_partition_boot_erase(void)
{
    bool keep = (s_keep_partitions == KEEP_PARTITIONS_MAGIC);

    s_keep_partitions = 0;
    if (keep) {
        return;
    }
    ESP_ERROR_CHECK(nvs_flash_erase());
    ESP_ERROR_CHECK(nvs_flash_erase_partition(ITS_PART));
}

/* Stage 1: store s_pattern in the custom partition, then restart and keep
 * the partitions. */
static void persist_store_and_restart(void)
{
    set_its_part();
    store_pattern();
    s_keep_partitions = KEEP_PARTITIONS_MAGIC;
    esp_restart();
}

/* Stage 2: the same setup in a new boot reads the data back, from the
 * custom partition. */
static void persist_read_back(void)
{
    set_its_part();
    read_back_equals(TEST_UID, s_pattern, sizeof(s_pattern));
    TEST_ASSERT_EQUAL(1, its_entry_count(ITS_PART));
    TEST_ASSERT_EQUAL(0, its_entry_count(NVS_DEFAULT_PART_NAME));
}

TEST_CASE_MULTIPLE_STAGES("psa its partition: data persists across a restart",
                          "[psa_its_nvs_partition][leaks]",
                          persist_store_and_restart, persist_read_back);

/* Invalid and unknown labels are rejected, fix nothing and block PSA ITS until a call succeeds. */
TEST_CASE("psa its partition: invalid labels are rejected", "[psa_its_nvs_partition][leaks]")
{
    char too_long[NVS_PART_NAME_MAX_SIZE + 2];
    char longest[NVS_PART_NAME_MAX_SIZE + 1];

    memset(too_long, 'a', sizeof(too_long) - 1);
    too_long[sizeof(too_long) - 1] = '\0';
    memset(longest, 'a', sizeof(longest) - 1);
    longest[sizeof(longest) - 1] = '\0';
    TEST_ASSERT_EQUAL(PSA_ERROR_INVALID_ARGUMENT, esp_psa_its_set_custom_partition(NULL));
    expect_its_blocked();
    TEST_ASSERT_EQUAL(PSA_ERROR_INVALID_ARGUMENT, esp_psa_its_set_custom_partition(""));
    TEST_ASSERT_EQUAL(PSA_ERROR_INVALID_ARGUMENT, esp_psa_its_set_custom_partition(too_long));
    /* The longest valid label passes the length check and reaches NVS. It names
     * no partition, so it cannot have been initialized: BAD_STATE, like an
     * uninitialized one. */
    TEST_ASSERT_EQUAL(PSA_ERROR_BAD_STATE, esp_psa_its_set_custom_partition(longest));

    set_its_part();
}

/* The application must initialize the partition first. The rejection does
 * not fix the partition, so the call can be retried after the init. */
TEST_CASE("psa its partition: uninitialized partition is rejected until initialized",
          "[psa_its_nvs_partition][leaks]")
{
    TEST_ASSERT_EQUAL(PSA_ERROR_BAD_STATE, esp_psa_its_set_custom_partition(ITS_PART));
    expect_its_blocked();

    set_its_part();
    store_pattern();
    TEST_ASSERT_EQUAL(1, its_entry_count(ITS_PART));
}

/* After the call, PSA ITS data goes to the custom partition, not "nvs". */
TEST_CASE("psa its partition: data is stored in the custom partition", "[psa_its_nvs_partition][leaks]")
{
    set_its_part();
    store_pattern();
    TEST_ASSERT_EQUAL(1, its_entry_count(ITS_PART));
    TEST_ASSERT_EQUAL(0, its_entry_count(NVS_DEFAULT_PART_NAME));
    read_back_equals(TEST_UID, s_pattern, sizeof(s_pattern));
}

/* The partition can be set only once per boot. The partition is still
 * initialized, so only the set-once rule can reject the second call. */
TEST_CASE("psa its partition: second call is rejected", "[psa_its_nvs_partition][leaks]")
{
    set_its_part();
    TEST_ASSERT_EQUAL(PSA_ERROR_BAD_STATE, esp_psa_its_set_custom_partition(ITS_PART));

    /* A call that fails once the partition is fixed does not block PSA ITS */
    store_pattern();
    TEST_ASSERT_EQUAL(1, its_entry_count(ITS_PART));
}

/* The setter keeps its own copy of the label: changing the caller's buffer
 * afterwards does not move PSA ITS. */
TEST_CASE("psa its partition: the label is copied", "[psa_its_nvs_partition][leaks]")
{
    char label[] = ITS_PART;

    init_its_part();
    TEST_ASSERT_EQUAL(PSA_SUCCESS, esp_psa_its_set_custom_partition(label));
    memset(label, 'x', sizeof(label) - 1);
    store_pattern();
    TEST_ASSERT_EQUAL(1, its_entry_count(ITS_PART));
}

/* The first PSA ITS access fixes the default partition; a later call fails
 * even for a partition that it would otherwise accept. */
TEST_CASE("psa its partition: first its access fixes the default partition",
          "[psa_its_nvs_partition][leaks]")
{
    struct psa_storage_info_t info;

    TEST_ASSERT_EQUAL(PSA_ERROR_DOES_NOT_EXIST, psa_its_get_info(TEST_UID, &info));
    init_its_part();
    TEST_ASSERT_EQUAL(PSA_ERROR_BAD_STATE, esp_psa_its_set_custom_partition(ITS_PART));

    store_pattern();
    TEST_ASSERT_EQUAL(1, its_entry_count(NVS_DEFAULT_PART_NAME));
    TEST_ASSERT_EQUAL(0, its_entry_count(ITS_PART));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_its_remove(TEST_UID));
}

/* A partition the application initialized with NVS encryption is accepted in
 * both configs, and data at rest is encrypted. */
TEST_CASE("psa its partition: data at rest is encrypted in an encrypted partition",
          "[psa_its_nvs_partition][leaks]")
{
    init_its_part_encrypted();
    TEST_ASSERT_EQUAL(PSA_SUCCESS, esp_psa_its_set_custom_partition(ITS_PART));
    TEST_ASSERT_FALSE(store_pattern_is_plaintext());
}

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_PARTITION_ENCRYPTED_ONLY
/* A plain partition is refused. The refusal does not fix the partition, so
 * the application can initialize it with encryption and retry. */
TEST_CASE("psa its partition: unencrypted partition is refused when encryption is required",
          "[psa_its_nvs_partition][leaks]")
{
    TEST_ESP_OK(nvs_flash_init_partition(ITS_PART));
    TEST_ASSERT_EQUAL(PSA_ERROR_NOT_PERMITTED, esp_psa_its_set_custom_partition(ITS_PART));
    expect_its_blocked();

    TEST_ESP_OK(nvs_flash_deinit_partition(ITS_PART));
    TEST_ESP_OK(nvs_flash_erase_partition(ITS_PART));
    init_its_part_encrypted();
    TEST_ASSERT_EQUAL(PSA_SUCCESS, esp_psa_its_set_custom_partition(ITS_PART));
}

/* The requirement covers any partition passed to the setter, "nvs" included
 * (app_main() initialized it without encryption). */
TEST_CASE("psa its partition: an unencrypted nvs passed explicitly is refused when encryption is required",
          "[psa_its_nvs_partition][leaks]")
{
    TEST_ASSERT_EQUAL(PSA_ERROR_NOT_PERMITTED, esp_psa_its_set_custom_partition(NVS_DEFAULT_PART_NAME));
    set_its_part();
}
#else
/* Without the requirement a plain partition is accepted, and the same data
 * is found in the raw partition, so the raw search does detect plaintext
 * (control for the encrypted case). */
TEST_CASE("psa its partition: unencrypted partition is accepted when encryption is not required",
          "[psa_its_nvs_partition][leaks]")
{
    TEST_ESP_OK(nvs_flash_init_partition(ITS_PART));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, esp_psa_its_set_custom_partition(ITS_PART));
    TEST_ASSERT_TRUE(store_pattern_is_plaintext());
}
#endif

/* The API works next to a default "nvs" partition initialized with
 * nvs_flash_secure_init(), and both partitions stay usable. */
TEST_CASE("psa its partition: works next to nvs_flash_secure_init", "[psa_its_nvs_partition][leaks]")
{
    nvs_handle_t handle;
    uint32_t value = 0;

    TEST_ESP_OK(nvs_flash_deinit());
    TEST_ESP_OK(nvs_flash_secure_init(&s_test_sec_cfg));
    set_its_part();
    store_pattern();
    read_back_equals(TEST_UID, s_pattern, sizeof(s_pattern));

    TEST_ESP_OK(nvs_open("test", NVS_READWRITE, &handle));
    TEST_ESP_OK(nvs_set_u32(handle, "v", 0x1234));
    TEST_ESP_OK(nvs_get_u32(handle, "v", &value));
    nvs_close(handle);
    TEST_ASSERT_EQUAL_HEX32(0x1234, value);
}

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
/* Minimal custom backend for the test below: only counts set calls. Reads are not
 * needed to tell where an entry went. */
static int s_stub_set_calls;

static psa_status_t stub_set(void *ctx, const psa_storage_uid_t uid, const uint32_t data_length,
                             const void *p_data, const psa_storage_create_flags_t create_flags)
{
    s_stub_set_calls++;
    return PSA_SUCCESS;
}

static psa_status_t stub_get(void *ctx, const psa_storage_uid_t uid, const uint32_t data_offset,
                             const uint32_t data_length, void *p_data, size_t *p_data_length)
{
    return PSA_ERROR_DOES_NOT_EXIST;
}

static psa_status_t stub_get_info(void *ctx, const psa_storage_uid_t uid, struct psa_storage_info_t *p_info)
{
    return PSA_ERROR_DOES_NOT_EXIST;
}

static psa_status_t stub_remove(void *ctx, const psa_storage_uid_t uid)
{
    return PSA_ERROR_DOES_NOT_EXIST;
}

/* With the custom backend registered, UIDs in its range go to the
 * backend and never fix or touch the NVS partition; other UIDs go to the
 * custom partition. */
TEST_CASE("psa its partition: works with the custom storage backend", "[psa_its_nvs_partition][leaks]")
{
    static const esp_psa_its_custom_ops_t ops = {
        .set = stub_set, .get = stub_get, .get_info = stub_get_info, .remove = stub_remove,
    };

    TEST_ASSERT_EQUAL(PSA_SUCCESS, esp_psa_its_register_custom_backend(&ops));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_its_set(CUSTOM_UID, sizeof(s_pattern), s_pattern,
                                               PSA_STORAGE_FLAG_NONE));
    TEST_ASSERT_EQUAL(1, s_stub_set_calls);

    /* The backend access must not have fixed the partition */
    set_its_part();
    store_pattern();
    TEST_ASSERT_EQUAL(1, s_stub_set_calls);
    TEST_ASSERT_EQUAL(1, its_entry_count(ITS_PART));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, esp_psa_its_unregister_custom_backend());
}
#endif /* CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND */

/* Fail closed: with the partition deinitialized, every ITS call reports a
 * storage failure (never "does not exist") and nothing stored is changed. */
TEST_CASE("psa its partition: fails closed when the partition is deinitialized",
          "[psa_its_nvs_partition][leaks]")
{
    static const uint8_t other[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
    struct psa_storage_info_t info;
    uint8_t buf[sizeof(s_pattern)];
    size_t out_len = 0;

    set_its_part();
    store_pattern();
    TEST_ESP_OK(nvs_flash_deinit_partition(ITS_PART));

    TEST_ASSERT_EQUAL(PSA_ERROR_STORAGE_FAILURE, psa_its_get_info(TEST_UID, &info));
    TEST_ASSERT_EQUAL(PSA_ERROR_STORAGE_FAILURE, psa_its_get(TEST_UID, 0, sizeof(buf), buf, &out_len));
    TEST_ASSERT_EQUAL(PSA_ERROR_STORAGE_FAILURE,
                      psa_its_set(TEST_UID, sizeof(other), other, PSA_STORAGE_FLAG_NONE));
    TEST_ASSERT_EQUAL(PSA_ERROR_STORAGE_FAILURE, psa_its_remove(TEST_UID));

    /* The failed set and remove must not have touched the stored data */
    init_its_part();
    read_back_equals(TEST_UID, s_pattern, sizeof(s_pattern));
}

static void import_persistent_aes_key(psa_key_id_t id)
{
    static const uint8_t key[16] = { 0x44 };
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t out_id = 0;

    psa_set_key_id(&attr, id);
    psa_set_key_lifetime(&attr, PSA_KEY_LIFETIME_PERSISTENT);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_ECB_NO_PADDING);
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_import_key(&attr, key, sizeof(key), &out_id));
    TEST_ASSERT_EQUAL(id, out_id);
    psa_reset_key_attributes(&attr);
}

/* Destroying a loaded key while its partition is deinitialized must not
 * report success, and the key must still be in storage afterwards. */
TEST_CASE("psa its partition: destroy key is not silently skipped when deinitialized",
          "[psa_its_nvs_partition][leaks]")
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;

    set_its_part();
    import_persistent_aes_key(TEST_KEY_ID);

    /* The key must be loaded in a slot when the partition goes away, so that
     * psa_destroy_key() goes straight to psa_destroy_persistent_key(), the
     * path under test. Loading it from storage would fail first and let the
     * test pass even if a deinitialized partition were reported as "does not
     * exist", which psa_destroy_persistent_key() takes as already removed. */
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_get_key_attributes(TEST_KEY_ID, &attr));
    psa_reset_key_attributes(&attr);
    TEST_ESP_OK(nvs_flash_deinit_partition(ITS_PART));

    TEST_ASSERT_NOT_EQUAL(PSA_SUCCESS, psa_destroy_key(TEST_KEY_ID));

    init_its_part();
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_get_key_attributes(TEST_KEY_ID, &attr));
    psa_reset_key_attributes(&attr);
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_destroy_key(TEST_KEY_ID));
}

#endif /* CONFIG_TEST_PSA_ITS_NVS_PARTITION */
