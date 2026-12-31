/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * PSA ITS (Internal Trusted Storage) implementation using ESP-IDF NVS.
 *
 * This file provides the PSA Internal Trusted Storage API using ESP-IDF's
 * NVS (Non-Volatile Storage) flash storage instead of a filesystem.
 * This is suitable for embedded systems without filesystem support.
 */

#include "mbedtls/platform.h"
#include "mbedtls/platform_util.h"
#include "psa_crypto_its.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>

/* ESP-IDF specific includes */
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"

#include "sdkconfig.h"
#include "esp_psa_its_nvs.h"

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
#include "esp_psa_its.h"
#endif

#include <stdatomic.h>

static const char *TAG = "esp_psa_its";

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
/* Single registered custom backend (NULL when none registered) */
static const esp_psa_its_custom_ops_t *s_custom_ops = NULL;

/**
 * Check if a UID falls within the custom backend range.
 */
static inline bool uid_in_custom_range(psa_storage_uid_t uid)
{
    return (uid >= CONFIG_MBEDTLS_PSA_ITS_CUSTOM_BACKEND_UID_MIN &&
            uid <= CONFIG_MBEDTLS_PSA_ITS_CUSTOM_BACKEND_UID_MAX);
}
#endif /* CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND */

/* PSA ITS partition: NULL until the setter or the first ITS access fixes it
 * for the boot (compare-and-swap, so exactly one of them wins); a fixed
 * partition never changes. Before that, a failed setter call may store
 * s_part_pending. The setter publishes s_part_name only after writing it. */
static _Atomic(const char *) s_part;
/* Taken by the one setter allowed to write s_part_name; ITS accesses never take it */
static atomic_flag s_part_claimed = ATOMIC_FLAG_INIT;
static char s_part_name[NVS_PART_NAME_MAX_SIZE + 1];
/* Marker stored in s_part by a failed setter call: ITS calls fail instead of
 * falling back to "nvs", until a setter call succeeds. Only its address is used. */
static const char s_part_pending[] = "";

/* Return the PSA ITS partition, or s_part_pending; the first call fixes it
 * (default "nvs") unless a failed setter call left the pending marker. */
static const char *its_partition(void)
{
    const char *part = atomic_load(&s_part);

    /* On failure the CAS stores the setter's partition in part */
    if (part == NULL && atomic_compare_exchange_strong(&s_part, &part, NVS_DEFAULT_PART_NAME)) {
        part = NVS_DEFAULT_PART_NAME;
    }
    return part;
}

/**
 * Open the PSA ITS namespace in the PSA ITS NVS partition. Logs every failure,
 * except a missing namespace on a read-only open, which only means that no
 * entry exists yet; callers do not log again.
 */
static esp_err_t its_nvs_open(nvs_open_mode_t mode, nvs_handle_t *handle)
{
    const char *part = its_partition();

    if (part == s_part_pending) {
        ESP_LOGE(TAG, "PSA ITS partition not set: esp_psa_its_set_custom_partition() failed");
        return ESP_ERR_INVALID_STATE;  /* PSA_ERROR_STORAGE_FAILURE for the caller */
    }
    esp_err_t err = nvs_open_from_partition(part, ESP_PSA_ITS_NVS_NAMESPACE, mode, handle);

    if (err != ESP_OK && !(err == ESP_ERR_NVS_NOT_FOUND && mode == NVS_READONLY)) {
        ESP_LOGE(TAG, "Failed to open NVS partition \"%s\": %s", part, esp_err_to_name(err));
    }
    return err;
}

/* The maximum value of psa_storage_info_t.size */
#define PSA_ITS_MAX_SIZE 0xffffffff

/* Magic number for entry validation: 'PSAI' */
#define PSA_ITS_MAGIC 0x50534149

/* NVS key length limit is 15 characters + null terminator */
#define PSA_ITS_NVS_KEY_LEN 14  /* 13 chars + null */

/**
 * Storage entry format stored in NVS blob:
 * - magic: 4 bytes (0x50534149 'PSAI')
 * - flags: 4 bytes (PSA storage flags)
 * - size:  4 bytes (data size)
 * - data:  variable length
 */
typedef struct {
    uint32_t magic;
    uint32_t flags;
    uint32_t size;
    uint8_t data[];
} __attribute__((packed)) psa_its_entry_t;

/**
 * Convert 64-bit UID to 13-character base32 NVS key.
 * Uses RFC 4648 base32 alphabet: A-Z, 2-7 (32 characters).
 * 64 bits / 5 bits per char = 12.8, needs 13 chars + null terminator.
 */
static void uid_to_nvs_key(psa_storage_uid_t uid, char *key)
{
    static const char base32_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

    /* Encode 64-bit UID as 13 base32 characters */
    for (int i = 0; i < 13; i++) {
        key[12 - i] = base32_alphabet[uid & 0x1F];
        uid >>= 5;
    }
    key[13] = '\0';
}

/**
 * Map ESP error codes to PSA status codes.
 */
static psa_status_t esp_err_to_psa_status(esp_err_t err)
{
    switch (err) {
        case ESP_OK:
            return PSA_SUCCESS;
        case ESP_ERR_NVS_NOT_FOUND:
            return PSA_ERROR_DOES_NOT_EXIST;
        case ESP_ERR_NVS_NOT_ENOUGH_SPACE:
        case ESP_ERR_NVS_NO_FREE_PAGES:
            return PSA_ERROR_INSUFFICIENT_STORAGE;
        case ESP_ERR_NVS_INVALID_LENGTH:
        case ESP_ERR_NVS_INVALID_NAME:
            return PSA_ERROR_INVALID_ARGUMENT;
        default:
            return PSA_ERROR_STORAGE_FAILURE;
    }
}

/**
 * Get storage information for a UID.
 */
psa_status_t psa_its_get_info(psa_storage_uid_t uid,
                              struct psa_storage_info_t *p_info)
{
    nvs_handle_t handle;
    esp_err_t err;
    char nvs_key[PSA_ITS_NVS_KEY_LEN];
    size_t required_size = 0;
    psa_its_entry_t *entry = NULL;
    psa_status_t status = PSA_ERROR_STORAGE_FAILURE;

    if (p_info == NULL) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
    if (uid_in_custom_range(uid)) {
        if (s_custom_ops == NULL || s_custom_ops->get_info == NULL) {
            return PSA_ERROR_STORAGE_FAILURE;
        }
        return s_custom_ops->get_info(s_custom_ops->ctx, uid, p_info);
    }
#endif

    /* Convert UID to NVS key */
    uid_to_nvs_key(uid, nvs_key);

    /* Open NVS handle */
    err = its_nvs_open(NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* Namespace doesn't exist yet, which means key doesn't exist */
        return PSA_ERROR_DOES_NOT_EXIST;
    }
    if (err != ESP_OK) {
        return esp_err_to_psa_status(err);
    }

    /* Get the blob size first */
    err = nvs_get_blob(handle, nvs_key, NULL, &required_size);
    if (err != ESP_OK) {
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    /* Check minimum size for header */
    if (required_size < sizeof(psa_its_entry_t)) {
        ESP_LOGE(TAG, "Corrupted entry: size too small");
        status = PSA_ERROR_DATA_CORRUPT;
        goto exit;
    }

    /* Allocate and read entry header */
    entry = mbedtls_calloc(1, required_size);
    if (entry == NULL) {
        status = PSA_ERROR_INSUFFICIENT_MEMORY;
        goto exit;
    }

    err = nvs_get_blob(handle, nvs_key, entry, &required_size);
    if (err != ESP_OK) {
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    /* Validate magic number */
    if (entry->magic != PSA_ITS_MAGIC) {
        ESP_LOGE(TAG, "Invalid magic number: 0x%08lx", (unsigned long)entry->magic);
        status = PSA_ERROR_DATA_CORRUPT;
        goto exit;
    }

    /* Return info */
    p_info->size = entry->size;
    p_info->flags = entry->flags;
    status = PSA_SUCCESS;

exit:
    if (entry != NULL) {
        mbedtls_platform_zeroize(entry, required_size);
        mbedtls_free(entry);
    }
    nvs_close(handle);
    return status;
}

/**
 * Retrieve data from storage.
 */
psa_status_t psa_its_get(psa_storage_uid_t uid,
                         uint32_t data_offset,
                         uint32_t data_length,
                         void *p_data,
                         size_t *p_data_length)
{
    nvs_handle_t handle;
    esp_err_t err;
    char nvs_key[PSA_ITS_NVS_KEY_LEN];
    size_t required_size = 0;
    psa_its_entry_t *entry = NULL;
    psa_status_t status = PSA_ERROR_STORAGE_FAILURE;

    if (p_data == NULL && data_length != 0) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
    if (uid_in_custom_range(uid)) {
        if (s_custom_ops == NULL || s_custom_ops->get == NULL) {
            return PSA_ERROR_STORAGE_FAILURE;
        }
        return s_custom_ops->get(s_custom_ops->ctx, uid, data_offset,
                                 data_length, p_data, p_data_length);
    }
#endif

    /* Convert UID to NVS key */
    uid_to_nvs_key(uid, nvs_key);

    /* Open NVS handle */
    err = its_nvs_open(NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return PSA_ERROR_DOES_NOT_EXIST;
    }
    if (err != ESP_OK) {
        return esp_err_to_psa_status(err);
    }

    /* Get the blob size */
    err = nvs_get_blob(handle, nvs_key, NULL, &required_size);
    if (err != ESP_OK) {
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    /* Check minimum size */
    if (required_size < sizeof(psa_its_entry_t)) {
        ESP_LOGE(TAG, "Corrupted entry: size too small");
        status = PSA_ERROR_DATA_CORRUPT;
        goto exit;
    }

    /* Allocate and read full entry */
    entry = mbedtls_calloc(1, required_size);
    if (entry == NULL) {
        status = PSA_ERROR_INSUFFICIENT_MEMORY;
        goto exit;
    }

    err = nvs_get_blob(handle, nvs_key, entry, &required_size);
    if (err != ESP_OK) {
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    /* Validate magic number */
    if (entry->magic != PSA_ITS_MAGIC) {
        ESP_LOGE(TAG, "Invalid magic number: 0x%08lx", (unsigned long)entry->magic);
        status = PSA_ERROR_DATA_CORRUPT;
        goto exit;
    }

    /* Validate offset and length */
    if (data_offset + data_length < data_offset) {
        status = PSA_ERROR_INVALID_ARGUMENT;
        goto exit;
    }
#if SIZE_MAX < 0xffffffff
    if (data_offset + data_length > SIZE_MAX) {
        status = PSA_ERROR_INVALID_ARGUMENT;
        goto exit;
    }
#endif
    if (data_offset + data_length > entry->size) {
        status = PSA_ERROR_INVALID_ARGUMENT;
        goto exit;
    }

    /* Copy requested data portion */
    if (data_length > 0) {
        memcpy(p_data, entry->data + data_offset, data_length);
    }

    if (p_data_length != NULL) {
        *p_data_length = data_length;
    }

    status = PSA_SUCCESS;

exit:
    if (entry != NULL) {
        mbedtls_platform_zeroize(entry, required_size);
        mbedtls_free(entry);
    }
    nvs_close(handle);
    return status;
}

/**
 * Store data in NVS.
 */
psa_status_t psa_its_set(psa_storage_uid_t uid,
                         uint32_t data_length,
                         const void *p_data,
                         psa_storage_create_flags_t create_flags)
{
    nvs_handle_t handle;
    esp_err_t err;
    char nvs_key[PSA_ITS_NVS_KEY_LEN];
    psa_its_entry_t *entry = NULL;
    size_t entry_size;
    size_t existing_size = 0;
    psa_its_entry_t *existing_entry = NULL;
    psa_status_t status = PSA_ERROR_STORAGE_FAILURE;

    /* UID 0 is invalid per PSA spec */
    if (uid == 0) {
        return PSA_ERROR_INVALID_HANDLE;
    }

    if (p_data == NULL && data_length != 0) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
    if (uid_in_custom_range(uid)) {
        if (s_custom_ops == NULL || s_custom_ops->set == NULL) {
            return PSA_ERROR_STORAGE_FAILURE;
        }
        return s_custom_ops->set(s_custom_ops->ctx, uid, data_length,
                                 p_data, create_flags);
    }
#endif

    /* Convert UID to NVS key */
    uid_to_nvs_key(uid, nvs_key);

    /* Open NVS handle with read-write access */
    err = its_nvs_open(NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return esp_err_to_psa_status(err);
    }

    /* Check if entry already exists and has WRITE_ONCE flag */
    err = nvs_get_blob(handle, nvs_key, NULL, &existing_size);
    if (err == ESP_OK && existing_size >= sizeof(psa_its_entry_t)) {
        /* Entry exists, check WRITE_ONCE flag */
        existing_entry = mbedtls_calloc(1, existing_size);
        if (existing_entry != NULL) {
            err = nvs_get_blob(handle, nvs_key, existing_entry, &existing_size);
            if (err == ESP_OK &&
                existing_entry->magic == PSA_ITS_MAGIC &&
                (existing_entry->flags & PSA_STORAGE_FLAG_WRITE_ONCE)) {
                ESP_LOGW(TAG, "Cannot modify WRITE_ONCE entry");
                status = PSA_ERROR_NOT_PERMITTED;
                mbedtls_platform_zeroize(existing_entry, existing_size);
                mbedtls_free(existing_entry);
                goto exit;
            }
            mbedtls_platform_zeroize(existing_entry, existing_size);
            mbedtls_free(existing_entry);
        }
    }

    /* Allocate entry with header + data */
    entry_size = sizeof(psa_its_entry_t) + data_length;
    entry = mbedtls_calloc(1, entry_size);
    if (entry == NULL) {
        status = PSA_ERROR_INSUFFICIENT_MEMORY;
        goto exit;
    }

    /* Fill entry */
    entry->magic = PSA_ITS_MAGIC;
    entry->flags = create_flags;
    entry->size = data_length;
    if (data_length > 0) {
        memcpy(entry->data, p_data, data_length);
    }

    /* Write to NVS */
    err = nvs_set_blob(handle, nvs_key, entry, entry_size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to write blob: %s", esp_err_to_name(err));
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    /* Commit to ensure atomicity */
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to commit: %s", esp_err_to_name(err));
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    status = PSA_SUCCESS;

exit:
    if (entry != NULL) {
        mbedtls_platform_zeroize(entry, entry_size);
        mbedtls_free(entry);
    }
    nvs_close(handle);
    return status;
}

/**
 * Remove data from storage.
 */
psa_status_t psa_its_remove(psa_storage_uid_t uid)
{
    nvs_handle_t handle;
    esp_err_t err;
    char nvs_key[PSA_ITS_NVS_KEY_LEN];
    size_t existing_size = 0;
    psa_its_entry_t *existing_entry = NULL;
    psa_status_t status = PSA_ERROR_STORAGE_FAILURE;

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
    if (uid_in_custom_range(uid)) {
        if (s_custom_ops == NULL || s_custom_ops->remove == NULL) {
            return PSA_ERROR_STORAGE_FAILURE;
        }
        return s_custom_ops->remove(s_custom_ops->ctx, uid);
    }
#endif

    /* Convert UID to NVS key */
    uid_to_nvs_key(uid, nvs_key);

    /* Open NVS handle */
    err = its_nvs_open(NVS_READWRITE, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return PSA_ERROR_DOES_NOT_EXIST;
    }
    if (err != ESP_OK) {
        return esp_err_to_psa_status(err);
    }

    /* Check if entry exists and has WRITE_ONCE flag */
    err = nvs_get_blob(handle, nvs_key, NULL, &existing_size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        status = PSA_ERROR_DOES_NOT_EXIST;
        goto exit;
    }
    if (err != ESP_OK) {
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    if (existing_size >= sizeof(psa_its_entry_t)) {
        /* Read entry to check WRITE_ONCE flag */
        existing_entry = mbedtls_calloc(1, existing_size);
        if (existing_entry == NULL) {
            status = PSA_ERROR_INSUFFICIENT_MEMORY;
            goto exit;
        }

        err = nvs_get_blob(handle, nvs_key, existing_entry, &existing_size);
        if (err == ESP_OK &&
            existing_entry->magic == PSA_ITS_MAGIC &&
            (existing_entry->flags & PSA_STORAGE_FLAG_WRITE_ONCE)) {
            ESP_LOGW(TAG, "Cannot remove WRITE_ONCE entry");
            status = PSA_ERROR_NOT_PERMITTED;
            goto exit;
        }
    }

    /* Erase the key */
    err = nvs_erase_key(handle, nvs_key);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to erase key: %s", esp_err_to_name(err));
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    /* Commit to ensure atomicity */
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to commit: %s", esp_err_to_name(err));
        status = esp_err_to_psa_status(err);
        goto exit;
    }

    status = PSA_SUCCESS;

exit:
    if (existing_entry != NULL) {
        mbedtls_platform_zeroize(existing_entry, existing_size);
        mbedtls_free(existing_entry);
    }
    nvs_close(handle);
    return status;
}

#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND
psa_status_t esp_psa_its_register_custom_backend(const esp_psa_its_custom_ops_t *ops)
{
    if (ops == NULL || ops->set == NULL || ops->get == NULL ||
        ops->get_info == NULL || ops->remove == NULL) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }

    if (s_custom_ops != NULL) {
        return PSA_ERROR_NOT_PERMITTED;
    }

    s_custom_ops = ops;
    return PSA_SUCCESS;
}

psa_status_t esp_psa_its_unregister_custom_backend(void)
{
    if (s_custom_ops == NULL) {
        return PSA_ERROR_DOES_NOT_EXIST;
    }

    s_custom_ops = NULL;
    return PSA_SUCCESS;
}
#endif

/* Check that the application initialized the partition, and encrypted it if required. */
static psa_status_t its_partition_check(const char *label, bool *encrypted)
{
    esp_err_t err = nvs_flash_partition_is_encrypted(label, encrypted);

    if (err == ESP_ERR_NVS_NOT_INITIALIZED) {
        ESP_LOGE(TAG, "NVS partition \"%s\" is not initialized or not found", label);
        return PSA_ERROR_BAD_STATE;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to query NVS partition \"%s\": %s", label, esp_err_to_name(err));
        return PSA_ERROR_STORAGE_FAILURE;
    }
#if CONFIG_MBEDTLS_PSA_ITS_CUSTOM_PARTITION_ENCRYPTED_ONLY
    if (!*encrypted) {
        ESP_LOGE(TAG, "NVS partition \"%s\" is not NVS-encrypted", label);
        return PSA_ERROR_NOT_PERMITTED;
    }
#endif
    return PSA_SUCCESS;
}

/* True once a partition is fixed for the boot (not NULL, not the pending marker). */
static inline bool its_partition_fixed(const char *part)
{
    return part != NULL && part != s_part_pending;
}

/* esp_psa_its_set_custom_partition() without the pending marker. */
static psa_status_t its_partition_set(const char *partition_label)
{
    char label[NVS_PART_NAME_MAX_SIZE + 1];
    const char *expected;
    bool encrypted = false;
    size_t len;
    psa_status_t status;

    if (partition_label == NULL) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    len = strnlen(partition_label, sizeof(label));
    if (len == 0 || len >= sizeof(label)) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    /* Check and store the same private copy, even if the caller's string changes */
    memcpy(label, partition_label, len);
    label[len] = '\0';

    expected = atomic_load(&s_part);
    if (its_partition_fixed(expected)) {
        ESP_LOGE(TAG, "PSA ITS partition is already fixed to \"%s\"", expected);
        return PSA_ERROR_BAD_STATE;
    }
    status = its_partition_check(label, &encrypted);
    if (status != PSA_SUCCESS) {
        return status;  /* nothing claimed: the application may fix the partition and retry */
    }
    /* Only one setter writes s_part_name; an ITS access may still fix "nvs" meanwhile */
    if (atomic_flag_test_and_set(&s_part_claimed)) {
        ESP_LOGE(TAG, "PSA ITS partition is already being set");
        return PSA_ERROR_BAD_STATE;
    }
    memcpy(s_part_name, label, len + 1);
    /* Replace NULL or the pending marker; a failed CAS reloads expected */
    while (!atomic_compare_exchange_weak(&s_part, &expected, s_part_name)) {
        if (its_partition_fixed(expected)) {
            ESP_LOGE(TAG, "PSA ITS partition was fixed to \"%s\" first", expected);
            return PSA_ERROR_BAD_STATE;
        }
    }
    ESP_LOGI(TAG, "PSA ITS uses NVS partition \"%s\" (%s)", label,
             encrypted ? "NVS-encrypted" : "not encrypted");
    return PSA_SUCCESS;
}

psa_status_t esp_psa_its_set_custom_partition(const char *partition_label)
{
    psa_status_t status = its_partition_set(partition_label);

    if (status != PSA_SUCCESS) {
        /* The application asked for its own partition: never fall back to "nvs"
         * silently. No-op once a partition is fixed. */
        const char *expected = NULL;
        (void)atomic_compare_exchange_strong(&s_part, &expected, s_part_pending);
    }
    return status;
}
