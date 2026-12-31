/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * PSA ITS NVS partition selection API.
 *
 * Kept apart from esp_psa_its.h, which declares the custom storage backend API
 * (implemented only with CONFIG_MBEDTLS_PSA_ITS_CUSTOM_STORAGE_BACKEND).
 */

#pragma once

#include "psa/crypto_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** NVS namespace that PSA ITS reserves in its partition; do not use it for other data. */
#define ESP_PSA_ITS_NVS_NAMESPACE "psa_its"

/**
 * @brief Store PSA ITS data in a custom NVS partition.
 *
 * Makes the default PSA ITS backend use NVS partition @p partition_label instead of "nvs". The application
 * initializes the partition first: nvs_flash_secure_init_partition() for an encrypted partition, or
 * nvs_flash_init_partition(). This function does not initialize, erase or deinitialize it.
 *
 * With CONFIG_MBEDTLS_PSA_ITS_CUSTOM_PARTITION_ENCRYPTED_ONLY (enabled by default), the partition must be
 * NVS-encrypted, as reported by nvs_flash_partition_is_encrypted(). The option checks every partition passed to
 * this function, "nvs" included; it does not check the default "nvs" partition that PSA ITS uses when this
 * function is not called. The check is made once, in this call: PSA ITS does not check the partition again.
 * For example, when recovering from ESP_ERR_NVS_NO_FREE_PAGES by erasing the partition, initialize it again with
 * nvs_flash_secure_init_partition(), not nvs_flash_init_partition().
 *
 * Call it once at startup, before using persistent PSA keys. The first access to the PSA ITS NVS
 * backend fixes the partition for the rest of the boot (default "nvs" if none was set), even if that access fails;
 * later calls fail.
 *
 * If this call fails before the partition is fixed, PSA ITS does not fall back to "nvs": its NVS-backed calls
 * fail with PSA_ERROR_STORAGE_FAILURE until a later call succeeds.
 *
 * @warning With persistent keys, keep the partition and its NVS encryption keys unchanged across boots: another
 *          partition leaves the keys inaccessible (not migrated or erased); other encryption keys make them
 *          unreadable, and NVS erases them on a later write. Do not deinitialize the partition while PSA ITS
 *          may use it.
 *
 * @param partition_label NVS partition label, 1 to NVS_PART_NAME_MAX_SIZE chars. Copied.
 *
 * @return PSA_SUCCESS on success
 * @return PSA_ERROR_INVALID_ARGUMENT if the label is NULL, empty or too long
 * @return PSA_ERROR_BAD_STATE if the partition is already fixed, another call is setting it at the same time,
 *         or the NVS partition is not initialized (including a label that names no NVS partition)
 * @return PSA_ERROR_NOT_PERMITTED if encryption is required and the partition is not NVS-encrypted
 * @return PSA_ERROR_STORAGE_FAILURE if NVS cannot be queried
 */
#ifdef ESP_PSA_ITS_AVAILABLE /* NVS-based PSA ITS is built: nvs_flash in the build, not linux */
psa_status_t esp_psa_its_set_custom_partition(const char *partition_label);
#endif

#ifdef __cplusplus
}
#endif
