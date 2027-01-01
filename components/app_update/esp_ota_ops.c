/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>

#include "esp_err.h"
#include "esp_partition.h"
#include "esp_image_format.h"
#include "esp_secure_boot.h"
#include "spi_flash_mmap.h"
#include "sdkconfig.h"

#include "esp_ota_ops.h"
#include "sys/queue.h"
#include "esp_log.h"
#include "esp_flash_partitions.h"
#include "bootloader_common.h"
#include "sys/param.h"
#include "esp_system.h"
#include "esp_efuse.h"
#include "esp_attr.h"
#include "esp_bootloader_desc.h"
#include "esp_flash.h"
#include "esp_private/esp_flash_internal.h" //For dangerous write protection
#include "esp_private/esp_partition_utils.h"
#include "esp_macros.h"
#if CONFIG_APP_UPDATE_SECURE_SIGNED_DATA_PARTITION
#include "psa/crypto.h"
#endif // CONFIG_APP_UPDATE_SECURE_SIGNED_DATA_PARTITION

#define OTA_SLOT(i) (i & 0x0F)

/* Partial_data is word aligned so no reallocation is necessary for encrypted flash write */
typedef struct ota_ops_entry_ {
    uint32_t handle;
    struct {
        const esp_partition_t *staging;      /*!< New image will be downloaded in this staging partition. */
        const esp_partition_t *final;        /*!< Final destination partition which is intended to be updated. Its type/subtype shall be used for verification. */
        bool finalize_with_copy;             /*!< Flag to copy the image from staging partition to the final partition at the end of OTA update */
    } partition;
    bool need_erase;
    uint32_t wrote_size;
    uint8_t partial_bytes;
    bool ota_resumption;
    WORD_ALIGNED_ATTR uint8_t partial_data[16];
    LIST_ENTRY(ota_ops_entry_) entries;
} ota_ops_entry_t;

static LIST_HEAD(ota_ops_entries_head, ota_ops_entry_) s_ota_ops_entries_head =
    LIST_HEAD_INITIALIZER(s_ota_ops_entries_head);

static uint32_t s_ota_ops_last_handle = 0;

const static char *TAG = "esp_ota_ops";

static ota_ops_entry_t *get_ota_ops_entry(esp_ota_handle_t handle);

/* Check if there's already an ongoing OTA operation on the same staging or final partition */
static bool esp_ota_check_partition_conflict(const esp_partition_t *partition)
{
    ota_ops_entry_t *it;
    for (it = LIST_FIRST(&s_ota_ops_entries_head); it != NULL; it = LIST_NEXT(it, entries)) {
        if (it->partition.staging == partition || it->partition.final == partition) {
            return true;
        }
    }
    return false;
}

/* Return true if this is an OTA app partition */
static bool is_ota_partition(const esp_partition_t *p)
{
    return (p != NULL
            && p->type == ESP_PARTITION_TYPE_APP
            && p->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_0
            && p->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MAX);
}

// Read otadata partition and fill array from two otadata structures.
// Also return pointer to otadata info partition.
static const esp_partition_t *read_otadata(esp_ota_select_entry_t *two_otadata)
{
    const esp_partition_t *otadata_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);

    if (otadata_partition == NULL) {
        ESP_LOGE(TAG, "not found otadata");
        return NULL;
    }

    esp_partition_mmap_handle_t ota_data_map;
    const void *result = NULL;
    esp_err_t err = esp_partition_mmap(otadata_partition, 0, otadata_partition->size, ESP_PARTITION_MMAP_DATA | ESP_PARTITION_MMAP_BLOCKS_WRITE, &result, &ota_data_map);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mmap otadata filed. Err=0x%8x", err);
        return NULL;
    } else {
        memcpy(&two_otadata[0], result, sizeof(esp_ota_select_entry_t));
        memcpy(&two_otadata[1], result + otadata_partition->erase_size, sizeof(esp_ota_select_entry_t));
        esp_partition_munmap(ota_data_map);
    }
    return otadata_partition;
}

static esp_err_t image_validate(const esp_partition_t *partition, esp_image_load_mode_t load_mode)
{
    esp_image_metadata_t data;
    const esp_partition_pos_t part_pos = {
        .offset = partition->address,
        .size = partition->size,
    };

    if (esp_image_verify(load_mode, &part_pos, &data) != ESP_OK) {
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }

    return ESP_OK;
}

static esp_ota_img_states_t set_new_state_otadata(void)
{
#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK
    ESP_LOGD(TAG, "Monitoring the first boot of the app is enabled.");
    return ESP_OTA_IMG_NEW;
#else
    return ESP_OTA_IMG_UNDEFINED;
#endif
}

static ota_ops_entry_t* esp_ota_init_entry(const esp_partition_t *partition)
{
    ota_ops_entry_t *new_entry = (ota_ops_entry_t *) calloc(1, sizeof(ota_ops_entry_t));
    if (new_entry == NULL) {
        return NULL;
    }

    LIST_INSERT_HEAD(&s_ota_ops_entries_head, new_entry, entries);

    new_entry->partition.staging = partition;
    new_entry->partition.final = partition;
    new_entry->partition.finalize_with_copy = false;
    new_entry->handle = ++s_ota_ops_last_handle;

    return new_entry;
}

static bool is_dangerous_region_partition(const esp_partition_t *p)
{
    return p->type == ESP_PARTITION_TYPE_BOOTLOADER || p->type == ESP_PARTITION_TYPE_PARTITION_TABLE;
}

static void esp_ota_restore_dangerous_write_protection(void)
{
    ota_ops_entry_t *it;
    for (it = LIST_FIRST(&s_ota_ops_entries_head); it != NULL; it = LIST_NEXT(it, entries)) {
        if (is_dangerous_region_partition(it->partition.staging) ||
                is_dangerous_region_partition(it->partition.final)) {
            return;
        }
    }
    esp_flash_set_dangerous_write_protection(esp_flash_default_chip, true);
}


esp_err_t esp_ota_begin(const esp_partition_t *partition, size_t image_size, esp_ota_handle_t *out_handle)
{
    ota_ops_entry_t *new_entry;
    if ((partition == NULL) || (out_handle == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }

    partition = esp_partition_verify(partition);
    if (partition == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    if (partition->type == ESP_PARTITION_TYPE_APP) {
        // The staging partition cannot be of type Factory, but the final partition can be.
        if (!is_ota_partition(partition)) {
           return ESP_ERR_INVALID_ARG;
        }

        const esp_partition_t* running_partition = esp_ota_get_running_partition();
        if (partition == running_partition) {
            return ESP_ERR_OTA_PARTITION_CONFLICT;
        }

#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK
        esp_ota_img_states_t ota_state_running_part;
        if (esp_ota_get_state_partition(running_partition, &ota_state_running_part) == ESP_OK) {
            if (ota_state_running_part == ESP_OTA_IMG_PENDING_VERIFY) {
                ESP_LOGE(TAG, "Running app has not confirmed state (ESP_OTA_IMG_PENDING_VERIFY)");
                return ESP_ERR_OTA_ROLLBACK_INVALID_STATE;
            }
        }
#endif
    }

    // Check if there's already an ongoing OTA operation on this partition
    if (esp_ota_check_partition_conflict(partition)) {
        ESP_LOGE(TAG, "OTA operation already in progress on partition %s", partition->label);
        return ESP_ERR_OTA_ALREADY_IN_PROGRESS;
    }

    new_entry = esp_ota_init_entry(partition);
    if (new_entry == NULL) {
        return ESP_ERR_NO_MEM;
    }
    new_entry->need_erase = (image_size == OTA_WITH_SEQUENTIAL_WRITES);

    if (partition->type == ESP_PARTITION_TYPE_BOOTLOADER || partition->type == ESP_PARTITION_TYPE_PARTITION_TABLE) {
        esp_flash_set_dangerous_write_protection(esp_flash_default_chip, false);
    }

    if (image_size != OTA_WITH_SEQUENTIAL_WRITES) {
        // If input image size is 0 or OTA_SIZE_UNKNOWN, erase entire partition
        size_t erase_size;
        if ((image_size == 0) || (image_size == OTA_SIZE_UNKNOWN)) {
            erase_size = partition->size;
        } else {
            erase_size = ESP_ALIGN_UP(image_size, partition->erase_size);
        }
        esp_err_t err = esp_partition_erase_range(partition, 0, erase_size);
        if (err != ESP_OK) {
            LIST_REMOVE(new_entry, entries);
            free(new_entry);
            if (is_dangerous_region_partition(partition)) {
                esp_ota_restore_dangerous_write_protection();
            }
            return err;
        }
    }

    if (partition->type == ESP_PARTITION_TYPE_BOOTLOADER) {
        esp_image_bootloader_offset_set(partition->address);
    }

#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK
    if (is_ota_partition(partition)) {
        esp_ota_invalidate_inactive_ota_data_slot();
    }
#endif

    *out_handle = new_entry->handle;
    return ESP_OK;
}

esp_err_t esp_ota_resume(const esp_partition_t *partition, const size_t erase_size, const size_t image_offset, esp_ota_handle_t *out_handle)
{
    ota_ops_entry_t *new_entry;

    if ((partition == NULL) || (out_handle == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (image_offset > partition->size) {
        return ESP_ERR_INVALID_ARG;
    }

    partition = esp_partition_verify(partition);
    if (partition == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    if (partition->type == ESP_PARTITION_TYPE_APP) {
        // The staging partition cannot be of type Factory, but the final partition can be.
        if (!is_ota_partition(partition)) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    const esp_partition_t* running_partition = esp_ota_get_running_partition();
    if (partition == running_partition) {
        return ESP_ERR_OTA_PARTITION_CONFLICT;
    }

#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK
    // Mirror esp_ota_begin(): refuse to resume an OTA into an app slot while the running
    // app is still pending verification, otherwise the rollback target could be
    // overwritten during the unconfirmed window.
    if (partition->type == ESP_PARTITION_TYPE_APP) {
        esp_ota_img_states_t ota_state_running_part;
        if (esp_ota_get_state_partition(running_partition, &ota_state_running_part) == ESP_OK) {
            if (ota_state_running_part == ESP_OTA_IMG_PENDING_VERIFY) {
                ESP_LOGE(TAG, "Running app has not confirmed state (ESP_OTA_IMG_PENDING_VERIFY)");
                return ESP_ERR_OTA_ROLLBACK_INVALID_STATE;
            }
        }
    }
#endif

    // Check if there's already an ongoing OTA operation on this partition
    if (esp_ota_check_partition_conflict(partition)) {
        ESP_LOGE(TAG, "OTA operation already in progress on partition %s", partition->label);
        return ESP_ERR_OTA_ALREADY_IN_PROGRESS;
    }

    new_entry = esp_ota_init_entry(partition);
    if (new_entry == NULL) {
        return ESP_ERR_NO_MEM;
    }

    if (partition->type == ESP_PARTITION_TYPE_BOOTLOADER) {
        esp_image_bootloader_offset_set(partition->address);
    }
    if (partition->type == ESP_PARTITION_TYPE_BOOTLOADER || partition->type == ESP_PARTITION_TYPE_PARTITION_TABLE) {
        esp_flash_set_dangerous_write_protection(esp_flash_default_chip, false);
    }

    new_entry->ota_resumption = true;
    new_entry->wrote_size = image_offset;
    new_entry->need_erase = (erase_size == OTA_WITH_SEQUENTIAL_WRITES);
    *out_handle = new_entry->handle;
    return ESP_OK;
}

esp_err_t esp_ota_set_final_partition(esp_ota_handle_t handle, const esp_partition_t *final, bool finalize_with_copy)
{
    ota_ops_entry_t *it = get_ota_ops_entry(handle);
    if (final == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (it == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    // If OTA resumption is enabled, it->wrote_size may already contain the size of previously written data.
    // Ensure that wrote_size is zero only when OTA resumption is disabled, as any non-zero value in this case
    // indicates an invalid state.
    if (!it->ota_resumption && it->wrote_size != 0) {
        return ESP_ERR_INVALID_STATE;
    }

    if (it->partition.staging != final) {
        const esp_partition_t* final_partition = esp_partition_verify(final);
        if (final_partition == NULL) {
            return ESP_ERR_NOT_FOUND;
        }
        ESP_LOGI(TAG,"Staging partition - <%s>. Final partition - <%s>.", it->partition.staging->label, final_partition->label);
        it->partition.final = final_partition;
        it->partition.finalize_with_copy = finalize_with_copy;
        if (final_partition->type == ESP_PARTITION_TYPE_BOOTLOADER) {
            esp_image_bootloader_offset_set(it->partition.staging->address);
        }
        if (final_partition->type == ESP_PARTITION_TYPE_BOOTLOADER || final_partition->type == ESP_PARTITION_TYPE_PARTITION_TABLE) {
            esp_flash_set_dangerous_write_protection(esp_flash_default_chip, false);
        }
    }
    return ESP_OK;
}

esp_err_t esp_ota_write(esp_ota_handle_t handle, const void *data, size_t size)
{
    const uint8_t *data_bytes = (const uint8_t *)data;
    esp_err_t ret;
    ota_ops_entry_t *it;

    if (data == NULL) {
        ESP_LOGE(TAG, "write data is invalid");
        return ESP_ERR_INVALID_ARG;
    }

    if (size == 0) {
        ESP_LOGD(TAG, "write data size is 0");
        return ESP_OK;
    }

    // find ota handle in linked list
    for (it = LIST_FIRST(&s_ota_ops_entries_head); it != NULL; it = LIST_NEXT(it, entries)) {
        if (it->handle == handle) {
            if (it->need_erase) {
                // must erase the partition before writing to it
                uint32_t first_sector = it->wrote_size / it->partition.staging->erase_size; // first affected sector
                uint32_t last_sector = (it->wrote_size + size - 1) / it->partition.staging->erase_size; // last affected sector

                ret = ESP_OK;
                if ((it->wrote_size % it->partition.staging->erase_size) == 0) {
                    ret = esp_partition_erase_range(it->partition.staging, it->wrote_size, ((last_sector - first_sector) + 1) * it->partition.staging->erase_size);
                } else if (first_sector != last_sector) {
                    ret = esp_partition_erase_range(it->partition.staging, (first_sector + 1) * it->partition.staging->erase_size, (last_sector - first_sector) * it->partition.staging->erase_size);
                }
                if (ret != ESP_OK) {
                    return ret;
                }
            }

            if (it->wrote_size == 0 && it->partial_bytes == 0 && size > 0) {
                if (it->partition.final->type == ESP_PARTITION_TYPE_APP || it->partition.final->type == ESP_PARTITION_TYPE_BOOTLOADER) {
                    if (data_bytes[0] != ESP_IMAGE_HEADER_MAGIC) {
                        ESP_LOGE(TAG, "OTA image has invalid magic byte (expected 0xE9, saw 0x%02x)", data_bytes[0]);
                        return ESP_ERR_OTA_VALIDATE_FAILED;
                    }

                } else if (it->partition.final->type == ESP_PARTITION_TYPE_PARTITION_TABLE) {
                    /* Read the 2-byte magic word only if the caller-supplied buffer is large
                     * enough; otherwise this would read past a short (e.g. 1-byte) first chunk.
                     * A too-short chunk is still fully validated later by esp_partition_table_verify(). */
                    if (size >= sizeof(uint16_t) && *(uint16_t*)data_bytes != (uint16_t)ESP_PARTITION_MAGIC) {
                        ESP_LOGE(TAG, "Partition table image has invalid magic word (expected 0x50AA, saw 0x%04x)", *(uint16_t*)data_bytes);
                        return ESP_ERR_OTA_VALIDATE_FAILED;
                    }
                }
            }

            if (esp_efuse_is_flash_encryption_enabled()) {
                /* Can only write 16 byte blocks to flash, so need to cache anything else */
                size_t copy_len;

                /* check if we have partially written data from earlier */
                if (it->partial_bytes != 0) {
                    copy_len = MIN(16 - it->partial_bytes, size);
                    memcpy(it->partial_data + it->partial_bytes, data_bytes, copy_len);
                    it->partial_bytes += copy_len;
                    if (it->partial_bytes != 16) {
                        return ESP_OK; /* nothing to write yet, just filling buffer */
                    }
                    /* write 16 byte to partition */
                    ret = esp_partition_write(it->partition.staging, it->wrote_size, it->partial_data, 16);
                    if (ret != ESP_OK) {
                        return ret;
                    }
                    it->partial_bytes = 0;
                    memset(it->partial_data, 0xFF, 16);
                    it->wrote_size += 16;
                    data_bytes += copy_len;
                    size -= copy_len;
                }

                /* check if we need to save trailing data that we're about to write */
                it->partial_bytes = size % 16;
                if (it->partial_bytes != 0) {
                    size -= it->partial_bytes;
                    memcpy(it->partial_data, data_bytes + size, it->partial_bytes);
                }
            }

            ret = esp_partition_write(it->partition.staging, it->wrote_size, data_bytes, size);
            if(ret == ESP_OK){
                it->wrote_size += size;
            }
            return ret;
        }
    }

    //if go to here ,means don't find the handle
    ESP_LOGE(TAG,"not found the handle");
    return ESP_ERR_INVALID_ARG;
}

esp_err_t esp_ota_write_with_offset(esp_ota_handle_t handle, const void *data, size_t size, uint32_t offset)
{
    const uint8_t *data_bytes = (const uint8_t *)data;
    esp_err_t ret;
    ota_ops_entry_t *it;

    if (data == NULL) {
        ESP_LOGE(TAG, "write data is invalid");
        return ESP_ERR_INVALID_ARG;
    }

    // find ota handle in linked list
    for (it = LIST_FIRST(&s_ota_ops_entries_head); it != NULL; it = LIST_NEXT(it, entries)) {
        if (it->handle == handle) {
            // must erase the partition before writing to it
            assert(it->need_erase == 0 && "must erase the partition before writing to it");

            /* esp_ota_write_with_offset is used to write data in non contiguous manner.
             * Hence, unaligned data(less than 16 bytes) cannot be cached if flash encryption is enabled.
             */
            if (esp_efuse_is_flash_encryption_enabled() && (size % 16)) {
                ESP_LOGE(TAG, "Size should be 16byte aligned for flash encryption case");
                return ESP_ERR_INVALID_ARG;
            }
            ret = esp_partition_write(it->partition.staging, offset, data_bytes, size);
            if (ret == ESP_OK) {
                it->wrote_size += size;
            }
            return ret;
        }
    }

    // OTA handle is not found in linked list
    ESP_LOGE(TAG,"OTA handle not found");
    return ESP_ERR_INVALID_ARG;
}

static ota_ops_entry_t *get_ota_ops_entry(esp_ota_handle_t handle)
{
    ota_ops_entry_t *it = NULL;
    for (it = LIST_FIRST(&s_ota_ops_entries_head); it != NULL; it = LIST_NEXT(it, entries)) {
        if (it->handle == handle) {
            break;
        }
    }
   return it;
}

esp_err_t esp_ota_abort(esp_ota_handle_t handle)
{
    ota_ops_entry_t *it = get_ota_ops_entry(handle);

    if (it == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    bool was_dangerous = is_dangerous_region_partition(it->partition.staging) || is_dangerous_region_partition(it->partition.final);
    bool was_bootloader = it->partition.staging->type == ESP_PARTITION_TYPE_BOOTLOADER || it->partition.final->type == ESP_PARTITION_TYPE_BOOTLOADER;
    LIST_REMOVE(it, entries);
    free(it);
    if (was_dangerous) {
        esp_ota_restore_dangerous_write_protection();
    }
    if (was_bootloader) {
        // Reset the bootloader offset so an aborted slot is no longer treated as a bootloader.
        esp_image_bootloader_offset_set(ESP_PRIMARY_BOOTLOADER_OFFSET);
    }
    return ESP_OK;
}

#if CONFIG_APP_UPDATE_SECURE_SIGNED_DATA_PARTITION
#define SHA_CHUNK 256
static esp_err_t ota_calc_partition_bin_sha(const esp_partition_t *partition, uint32_t length, uint8_t out_digest[ESP_SECURE_BOOT_DIGEST_LEN], psa_algorithm_t alg)
{
    esp_err_t err = ESP_OK;

    psa_hash_operation_t hash_operation = PSA_HASH_OPERATION_INIT;
    uint8_t sha_buf[SHA_CHUNK];
    size_t sha_length = 0;
    uint32_t i = 0;
    psa_status_t status = psa_hash_setup(&hash_operation, alg);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "Failed to setup psa, status: %d", status);
        return ESP_FAIL;
    }
    while (i < length) {
        uint32_t n = (length - i > SHA_CHUNK) ? SHA_CHUNK : (length - i);//take a chunk, or the last of it
        err = esp_partition_read(partition, i, sha_buf, n);
        if (err != ESP_OK) {
            psa_hash_abort(&hash_operation);
            return err;
        }
        status = psa_hash_update(&hash_operation, sha_buf, n);
        if (status != PSA_SUCCESS) {
            ESP_LOGE(TAG, "Failed to update psa hash, status: %d", status);
            psa_hash_abort(&hash_operation);
            return ESP_FAIL;
        }

        i += n;
    }
    status = psa_hash_finish(&hash_operation, out_digest, ESP_SECURE_BOOT_DIGEST_LEN, &sha_length);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "Failed to finish psa hash, status: %d", status);
        psa_hash_abort(&hash_operation);
        return ESP_FAIL;
    }
    return err;
}

static esp_err_t ota_verify_data_partition_signature(const esp_partition_t *partition, uint32_t total_written_size, uint32_t *out_verified_length)
{
    esp_err_t err = ESP_FAIL;
    uint8_t digest[ESP_SECURE_BOOT_DIGEST_LEN] = {0};

    /* The written image must hold at least one sector of data plus the trailing
     * signature sector. Without this check, a total_written_size below one sector makes
     * the subtraction below underflow uint32_t (CWE-191), driving the hash/read with a
     * wild length and offset. Reject undersized (caller-controlled) input up front. */
    if (total_written_size < (2 * SPI_FLASH_SEC_SIZE)) {
        ESP_LOGE(TAG, "Written size %lu too small for a signed data partition", (unsigned long)total_written_size);
        return ESP_ERR_INVALID_SIZE;
    }

    /* Reject non-sector-aligned sizes: the trailing bytes are unsigned and must not be committed. */
    if (total_written_size & (SPI_FLASH_SEC_SIZE - 1)) {
        ESP_LOGE(TAG, "Signed data image size %lu is not sector-aligned", (unsigned long)total_written_size);
        return ESP_ERR_INVALID_SIZE;
    }

    /* The signed data is everything except the trailing signature sector */
    const uint32_t data_length = total_written_size - SPI_FLASH_SEC_SIZE;
#if CONFIG_SECURE_BOOT_ECDSA_KEY_LEN_384_BITS
    err = ota_calc_partition_bin_sha(partition, data_length, digest, PSA_ALG_SHA_384);
#else
    err = ota_calc_partition_bin_sha(partition, data_length, digest, PSA_ALG_SHA_256);
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Digest calculation failed partition: %s", partition->label);
        return err;
    }

    /* The signature block is a full flash sector (4 KB): keep it off the caller's stack */
    ets_secure_boot_signature_t *sig_block = calloc(1, sizeof(ets_secure_boot_signature_t));
    if (sig_block == NULL) {
        ESP_LOGE(TAG, "Failed to allocate memory for the signature block");
        return ESP_ERR_NO_MEM;
    }

    err = esp_partition_read(partition, data_length, sig_block, sizeof(ets_secure_boot_signature_t));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Reading signature block failed for partition: %s", partition->label);
    } else {
        err = esp_secure_boot_verify_sbv2_signature_block(sig_block, digest, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Secure Boot V2 verification failed.");
        }
    }
    free(sig_block);
    if (err == ESP_OK && out_verified_length != NULL) {
        *out_verified_length = total_written_size;
    }
    return err;
}
#endif // CONFIG_APP_UPDATE_SECURE_SIGNED_DATA_PARTITION

static esp_err_t ota_verify_partition(ota_ops_entry_t *ota_ops, uint32_t *commit_length)
{
    esp_err_t ret = ESP_OK;
    if (commit_length != NULL) {
        *commit_length = ota_ops->partition.final->size;
    }
    if (ota_ops->partition.final->type == ESP_PARTITION_TYPE_APP || ota_ops->partition.final->type == ESP_PARTITION_TYPE_BOOTLOADER) {
        esp_image_metadata_t data;
        const esp_partition_pos_t part_pos = {
            .offset = ota_ops->partition.staging->address,
            .size = ota_ops->partition.staging->size,
        };
        if (esp_image_verify(ESP_IMAGE_VERIFY, &part_pos, &data) != ESP_OK) {
            return ESP_ERR_OTA_VALIDATE_FAILED;
        }
    } else if (ota_ops->partition.final->type == ESP_PARTITION_TYPE_PARTITION_TABLE) {
        const esp_partition_info_t *partition_table = NULL;
        esp_partition_mmap_handle_t partition_table_map;
        ret = esp_partition_mmap(ota_ops->partition.staging, 0, ESP_PARTITION_TABLE_MAX_LEN, ESP_PARTITION_MMAP_DATA | ESP_PARTITION_MMAP_BLOCKS_WRITE, (const void**)&partition_table, &partition_table_map);
        if (ret == ESP_OK) {
            int num_partitions;
            if (esp_partition_table_verify(partition_table, true, &num_partitions) != ESP_OK) {
                esp_partition_munmap(partition_table_map);
                return ESP_ERR_OTA_VALIDATE_FAILED;
            }
            esp_partition_munmap(partition_table_map);
        }
    }
#if CONFIG_APP_UPDATE_SECURE_SIGNED_DATA_PARTITION
    else if (ota_ops->partition.final->type == ESP_PARTITION_TYPE_DATA &&
            ota_ops->partition.final->subtype == ESP_PARTITION_SUBTYPE_DATA_UNDEFINED) {
        uint32_t verified_length = 0;
        esp_err_t err = ota_verify_data_partition_signature(ota_ops->partition.staging, ota_ops->wrote_size, &verified_length);
        if (err != ESP_OK) {
            ESP_LOGE(TAG,"esp_secure_boot_verify_signature failed for partition %s, return %d", ota_ops->partition.final->label, err);
            return ESP_ERR_OTA_VALIDATE_FAILED;
        }
        if (commit_length != NULL) {
            /* The signature sector is kept in the final partition only if there is room for it */
            const bool sig_fits = verified_length <= ota_ops->partition.final->size;
            *commit_length = sig_fits ? verified_length : verified_length - SPI_FLASH_SEC_SIZE;
        }
        return ESP_OK;
    }
#endif // CONFIG_APP_UPDATE_SECURE_SIGNED_DATA_PARTITION
    return ret;
}

esp_err_t esp_ota_end(esp_ota_handle_t handle)
{
    ota_ops_entry_t *it = get_ota_ops_entry(handle);
    esp_err_t ret = ESP_OK;

    if (it == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    /* 'it' holds the ota_ops_entry_t for 'handle' */

    // esp_ota_end() is only valid if some data was written to this handle
    if (it->wrote_size == 0) {
        ret = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    if (it->partial_bytes > 0) {
        /* Write out last 16 bytes, if necessary */
        ret = esp_partition_write(it->partition.staging, it->wrote_size, it->partial_data, 16);
        if (ret != ESP_OK) {
            ret = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        it->wrote_size += 16;
        it->partial_bytes = 0;
    }

    uint32_t commit_length = it->partition.final->size;
    ret = ota_verify_partition(it, &commit_length);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "New image failed verification");
    } else {
        if (it->partition.finalize_with_copy) {
            ESP_LOGI(TAG, "Copy from <%s> staging partition to <%s>...", it->partition.staging->label, it->partition.final->label);
            /* Copy only the verified image, not the whole partition. */
            ret = esp_partition_copy(it->partition.final, 0, it->partition.staging, 0, commit_length);
            /* Erase the rest (whole sectors only), so the final partition holds only the verified image */
            const uint32_t erase_end = it->partition.final->size & ~(SPI_FLASH_SEC_SIZE - 1);
            if (ret == ESP_OK && commit_length < erase_end) {
                ret = esp_partition_erase_range(it->partition.final, commit_length, erase_end - commit_length);
            }
        }
    }

 cleanup:
    if (it->partition.final->type == ESP_PARTITION_TYPE_BOOTLOADER || it->partition.staging->type == ESP_PARTITION_TYPE_BOOTLOADER) {
        // In esp_ota_begin, bootloader offset was updated, here we return it to default.
        esp_image_bootloader_offset_set(ESP_PRIMARY_BOOTLOADER_OFFSET);
    }
    bool was_dangerous = is_dangerous_region_partition(it->partition.staging) || is_dangerous_region_partition(it->partition.final);
    // Keep protection off when the caller still has to copy the staged image to the final partition.
    bool pending_manual_copy = (it->partition.staging != it->partition.final) && !it->partition.finalize_with_copy;
    LIST_REMOVE(it, entries);
    free(it);
    if (was_dangerous && !pending_manual_copy) {
        esp_ota_restore_dangerous_write_protection();
    }
    return ret;
}

static esp_err_t rewrite_ota_seq(esp_ota_select_entry_t *two_otadata, uint32_t seq, uint8_t sec_id, const esp_partition_t *ota_data_partition)
{
    if (two_otadata == NULL || sec_id > 1) {
        return ESP_ERR_INVALID_ARG;
    }

    two_otadata[sec_id].ota_seq = seq;
    two_otadata[sec_id].crc = bootloader_common_ota_select_crc(&two_otadata[sec_id]);
    esp_err_t ret = esp_partition_erase_range(ota_data_partition, sec_id * ota_data_partition->erase_size, ota_data_partition->erase_size);
    if (ret != ESP_OK) {
        return ret;
    } else {
        return esp_partition_write(ota_data_partition, ota_data_partition->erase_size * sec_id, &two_otadata[sec_id], sizeof(esp_ota_select_entry_t));
    }
}

/**
 * @brief Calculate the next OTA sequence number that will boot the given OTA slot.
 *
 * Based on the ESP-IDF OTA boot scheme, the system selects the OTA slot to boot by:
 *   boot_slot = (seq - 1) % ota_app_count
 *
 * This function determines the required seq value that would cause the given ota_slot_idx
 * to be selected on next boot.
 *
 * @param current_seq     Current active OTA sequence number
 * @param ota_slot_idx    Target OTA slot index (0-based)
 * @param ota_app_count   Total number of OTA slots
 *
 * @return New sequence number that will result in booting ota_slot_idx
 */
static uint32_t compute_ota_seq_for_target_slot(uint32_t current_seq, uint32_t ota_slot_idx, uint8_t ota_app_count)
{
    if (ota_app_count == 0) {
        return 0;
    }
    /* ESP-IDF stores OTA boot information in the OTA data partition, which consists of two sectors.
     * Each sector holds an esp_ota_select_entry_t structure: otadata[0] and otadata[1].
     * These structures record the OTA sequence number (ota_seq) used to determine the current boot partition.
     *
     * Boot selection logic:
     * - If both otadata[0].ota_seq and otadata[1].ota_seq are 0xFFFFFFFF (invalid), it is the initial state:
     *     → Boot the factory app, if it exists.
     *     → Otherwise, fall back to booting ota[0].
     *
     * - If both otadata entries have valid sequence numbers and CRCs:
     *     → Choose the higher sequence number (max_seq).
     *     → Determine the OTA partition for boot (or running partition) using:
     *          running_ota_slot = (max_seq - 1) % ota_app_count
     *       where ota_app_count is the total number of OTA app partitions.
     *
     * Example:
     *     otadata[0].ota_seq = 4
     *     otadata[1].ota_seq = 5
     *     ota_app_count = 8 (available OTA slots: ota_0 to ota_7)
     *     → max_seq = 5
     *     → running slot = (5 - 1) % 8 = 4
     *     → So ota_4 is currently running
     *
     * If you want to switch to boot a different OTA slot (e.g., ota_7):
     *     → You need to compute a new sequence number such that:
     *          (new_seq - 1) % ota_app_count == 7
     *       while ensuring new_seq > current_seq.
     *
     * General formula:
     *         x = current OTA slot ID
     *         ota_slot_idx = desired OTA slot ID
     *         seq = current ota_seq
     *
     *     To find the next ota_seq that will boot ota_y, use:
     *         new_seq = ((ota_slot_idx + 1) % ota_app_count) + ota_app_count * i;
     *         // where i is the smallest non-negative integer such that new_seq > seq
     */
    uint32_t i = 0;
    uint32_t base = (ota_slot_idx + 1) % ota_app_count;
    while (current_seq > (base + i * ota_app_count)) { i++; };
    return base + i * ota_app_count;
}

uint8_t esp_ota_get_app_partition_count(void)
{
    uint16_t ota_app_count = 0;
    while (ota_app_count < ESP_PARTITION_SUBTYPE_APP_OTA_MAX - ESP_PARTITION_SUBTYPE_APP_OTA_MIN
           && esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_MIN + ota_app_count, NULL) != NULL) {
        ota_app_count++;
    }
    return ota_app_count;
}

/**
 * @brief Update the OTA data partition to set the given OTA app subtype as the next boot target.
 *
 * ESP-IDF uses the OTA data partition to track which OTA app should boot.
 * This partition contains two entries (otadata[0] and otadata[1]), each storing an esp_ota_select_entry_t struct,
 * which includes the OTA sequence number (ota_seq).
 *
 * On boot, the chip determines the current running OTA slot using:
 *     current_slot = (max(ota_seq) - 1) % ota_app_count
 *
 * This function updates the OTA data to switch the next boot to the partition with the given subtype.
 *
 * Behavior:
 * - If the currently selected OTA slot already matches the requested subtype,
 *   only the state field is updated (e.g., to mark the app as newly downloaded).
 * - Otherwise, it calculates the next valid ota_seq that will cause the bootloader to select
 *   the requested OTA slot on reboot, and writes it to the inactive OTA data sector.
 *
 * @param subtype The OTA partition subtype (e.g., ESP_PARTITION_SUBTYPE_APP_OTA_0, ..._OTA_1, ...)
 * @return
 *     - ESP_OK if update was successful
 *     - ESP_ERR_NOT_FOUND if OTA data partition not found
 *     - ESP_ERR_INVALID_ARG if subtype is out of range
 */
static esp_err_t esp_rewrite_ota_data(esp_partition_subtype_t subtype)
{
    esp_ota_select_entry_t otadata[2];
    const esp_partition_t *otadata_partition = read_otadata(otadata);
    if (otadata_partition == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t ota_app_count = esp_ota_get_app_partition_count();
    if (OTA_SLOT(subtype) >= ota_app_count) {
        return ESP_ERR_INVALID_ARG;
    }
    int active_otadata = bootloader_common_get_active_otadata(otadata);
    int next_otadata;
    uint32_t new_seq;
    if (active_otadata != -1) {
        uint32_t ota_slot = (otadata[active_otadata].ota_seq - 1) % ota_app_count;
        if (ota_slot == OTA_SLOT(subtype)) {
            // ota_data is already valid and points to the correct OTA slot.
            // So after reboot the requested partition will be selected for boot.
            // Only update the ota_state of the requested partition.
            next_otadata = active_otadata;
            new_seq = otadata[active_otadata].ota_seq;
        } else {
            next_otadata = (~active_otadata) & 1; // if 0 -> will be next 1. and if 1 -> will be next 0.
            new_seq = compute_ota_seq_for_target_slot(otadata[active_otadata].ota_seq, OTA_SLOT(subtype), ota_app_count);
        }
    } else {
        /* Both OTA slots are invalid, probably because unformatted... */
        next_otadata = 0;
        new_seq = OTA_SLOT(subtype) + 1;
    }
    otadata[next_otadata].ota_state = set_new_state_otadata();
    return rewrite_ota_seq(otadata, new_seq, next_otadata, otadata_partition);
}

static esp_err_t esp_ota_set_boot_partition_internal(const esp_partition_t* partition)
{
    // if set boot partition to factory bin ,just format ota info partition
    if (partition->type == ESP_PARTITION_TYPE_APP) {
        if (partition->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY) {
            const esp_partition_t *find_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
            if (find_partition != NULL) {
                return esp_partition_erase_range(find_partition, 0, find_partition->size);
            } else {
                return ESP_ERR_NOT_FOUND;
            }
        } else {
#ifdef CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
            esp_app_desc_t partition_app_desc;
            esp_err_t err = esp_ota_get_partition_description(partition, &partition_app_desc);
            if (err != ESP_OK) {
                return err;
            }

            if (esp_efuse_check_secure_version(partition_app_desc.secure_version) == false) {
                ESP_LOGE(TAG, "This a new partition can not be booted due to a secure version is lower than stored in efuse. Partition will be erased.");
                esp_err_t err = esp_partition_erase_range(partition, 0, partition->size);
                if (err != ESP_OK) {
                    return err;
                }
                return ESP_ERR_OTA_SMALL_SEC_VER;
            }
#endif
            return esp_rewrite_ota_data(partition->subtype);
        }
    } else {
        return ESP_ERR_INVALID_ARG;
    }
}

esp_err_t esp_ota_set_boot_partition(const esp_partition_t *partition)
{
    if (partition == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (image_validate(partition, ESP_IMAGE_VERIFY) != ESP_OK) {
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }

    return esp_ota_set_boot_partition_internal(partition);
}

esp_err_t esp_ota_set_boot_partition_skip_validate(const esp_partition_t *partition)
{
    if (partition == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    return esp_ota_set_boot_partition_internal(partition);
}

static const esp_partition_t *find_default_boot_partition(void)
{
    // This logic matches the logic of bootloader get_selected_boot_partition() & load_boot_image().

    // Default to factory if present
    const esp_partition_t *result = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    if (result != NULL) {
        return result;
    }

    // Try first OTA slot if no factory partition
    for (esp_partition_subtype_t s = ESP_PARTITION_SUBTYPE_APP_OTA_MIN; s != ESP_PARTITION_SUBTYPE_APP_OTA_MAX; s++) {
        result = esp_partition_find_first(ESP_PARTITION_TYPE_APP, s, NULL);
        if (result != NULL) {
            return result;
        }
    }

    // Test app slot if present
    result = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_TEST, NULL);
    if (result != NULL) {
        return result;
    }

    ESP_LOGE(TAG, "invalid partition table, no app partitions");
    return NULL;
}

const esp_partition_t *esp_ota_get_boot_partition(void)
{
    esp_ota_select_entry_t otadata[2];
    const esp_partition_t *otadata_partition = read_otadata(otadata);
    if (otadata_partition == NULL) {
        return NULL;
    }

    int ota_app_count = esp_ota_get_app_partition_count();
    ESP_LOGD(TAG, "found ota app max = %d", ota_app_count);

    if ((bootloader_common_ota_select_invalid(&otadata[0]) &&
         bootloader_common_ota_select_invalid(&otadata[1])) ||
         ota_app_count == 0) {
        ESP_LOGD(TAG, "finding factory app...");
        return find_default_boot_partition();
    } else {
        int active_otadata = bootloader_common_get_active_otadata(otadata);
        if (active_otadata != -1) {
            int ota_slot = (otadata[active_otadata].ota_seq - 1) % ota_app_count; // Actual OTA partition selection
            ESP_LOGD(TAG, "finding ota_%d app...", ESP_PARTITION_SUBTYPE_APP_OTA_MIN + ota_slot);
            return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_MIN + ota_slot, NULL);
        } else {
            ESP_LOGE(TAG, "ota data invalid, no current app. Assuming factory");
            return find_default_boot_partition();
        }
    }
}


const esp_partition_t* esp_ota_get_running_partition(void)
{
    return esp_partition_get_running_partition();
}


const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t *start_from)
{
    const esp_partition_t *default_ota = NULL;
    bool next_is_result = false;
    if (start_from == NULL) {
        start_from = esp_ota_get_running_partition();
    } else {
        start_from = esp_partition_verify(start_from);
    }
    assert (start_from != NULL);
    /* at this point, 'start_from' points to actual partition table data in flash */


    /* Two possibilities: either we want the OTA partition immediately after the current running OTA partition, or we
       want the first OTA partition in the table (for the case when the last OTA partition is the running partition, or
       if the current running partition is not OTA.)

       This loop iterates subtypes instead of using esp_partition_find, so we
       get all OTA partitions in a known order (low slot to high slot).
    */

    for (esp_partition_subtype_t t = ESP_PARTITION_SUBTYPE_APP_OTA_0;
         t != ESP_PARTITION_SUBTYPE_APP_OTA_MAX;
         t++) {
        const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, t, NULL);
        if (p == NULL) {
            continue;
        }

        if (default_ota == NULL) {
            /* Default to first OTA partition we find,
               will be used if nothing else matches */
            default_ota = p;
        }

        if (p == start_from) {
            /* Next OTA partition is the one to use */
            next_is_result = true;
        }
        else if (next_is_result) {
            return p;
        }
    }

    return default_ota;

}

esp_err_t esp_ota_get_bootloader_description(const esp_partition_t *bootloader_partition, esp_bootloader_desc_t *desc)
{
    if (desc == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_partition_t partition = { 0 };
    if (bootloader_partition == NULL) {
        partition.flash_chip = esp_flash_default_chip;
        partition.encrypted = esp_efuse_is_flash_encryption_enabled();
        partition.address = CONFIG_BOOTLOADER_OFFSET_IN_FLASH;
        partition.size = esp_partition_table_get_offset() - CONFIG_BOOTLOADER_OFFSET_IN_FLASH;
    } else {
        memcpy(&partition, bootloader_partition, sizeof(partition));
    }
    esp_err_t err = esp_partition_read(&partition, sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t), desc, sizeof(esp_bootloader_desc_t));
    if (err != ESP_OK) {
        return err;
    }

    if (desc->magic_byte != ESP_BOOTLOADER_DESC_MAGIC_BYTE) {
        return ESP_ERR_NOT_FOUND;
    }

    return ESP_OK;
}

esp_err_t esp_ota_get_partition_description(const esp_partition_t *partition, esp_app_desc_t *app_desc)
{
    if (partition == NULL || app_desc == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if(partition->type != ESP_PARTITION_TYPE_APP) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    esp_err_t err = esp_partition_read(partition, sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t), app_desc, sizeof(esp_app_desc_t));
    if (err != ESP_OK) {
        return err;
    }

    if (app_desc->magic_word != ESP_APP_DESC_MAGIC_WORD) {
        return ESP_ERR_NOT_FOUND;
    }

    return ESP_OK;
}

#ifdef CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
static esp_err_t esp_ota_set_anti_rollback(void) {
    const esp_partition_t* partition = esp_ota_get_running_partition();
    esp_app_desc_t app_desc = {0};

    esp_err_t err = esp_ota_get_partition_description(partition, &app_desc);
    if (err == ESP_OK) {
        return esp_efuse_update_secure_version(app_desc.secure_version);
    }
    return err;
}
#endif

// Checks applications on the slots which can be booted in case of rollback.
// Returns true if the slots have at least one app (except the running app).
bool esp_ota_check_rollback_is_possible(void)
{
    esp_ota_select_entry_t otadata[2];
    if (read_otadata(otadata) == NULL) {
        return false;
    }

    int ota_app_count = esp_ota_get_app_partition_count();
    if (ota_app_count == 0) {
        return false;
    }

    bool valid_otadata[2];
    valid_otadata[0] = bootloader_common_ota_select_valid(&otadata[0]);
    valid_otadata[1] = bootloader_common_ota_select_valid(&otadata[1]);

    int active_ota = bootloader_common_select_otadata(otadata, valid_otadata, true);
    if (active_ota == -1) {
        return false;
    }
    int last_active_ota = (~active_ota)&1;

    const esp_partition_t *partition = NULL;
#ifndef CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
    if (valid_otadata[last_active_ota] == false) {
        partition = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
        if (partition != NULL) {
            if(image_validate(partition, ESP_IMAGE_VERIFY_SILENT) == ESP_OK) {
                return true;
            }
        }
    }
#endif

    if (valid_otadata[last_active_ota] == true) {
        int slot = (otadata[last_active_ota].ota_seq - 1) % ota_app_count;
        partition = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_MIN + slot, NULL);
        if (partition != NULL) {
            if(image_validate(partition, ESP_IMAGE_VERIFY_SILENT) == ESP_OK) {
#ifdef CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
                esp_app_desc_t app_desc;
                if (esp_ota_get_partition_description(partition, &app_desc) == ESP_OK &&
                    esp_efuse_check_secure_version(app_desc.secure_version) == true) {
                    return true;
                }
#else
                return true;
#endif
            }
        }
    }
    return false;
}

esp_err_t esp_ota_check_image_validity(esp_partition_type_t part_type,
                                       const esp_image_header_t *img_hdr,
                                       const esp_app_desc_t *app_desc)
{
    if (img_hdr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    // Map partition type to image type for bootloader_common API
    esp_image_type img_type;
    if (part_type == ESP_PARTITION_TYPE_APP) {
        img_type = ESP_IMAGE_APPLICATION;
    } else if (part_type == ESP_PARTITION_TYPE_BOOTLOADER) {
        img_type = ESP_IMAGE_BOOTLOADER;
    } else {
        return ESP_ERR_INVALID_ARG;
    }

    // Check chip ID and chip revision validity
    esp_err_t err = bootloader_common_check_chip_validity(img_hdr, img_type);
    if (err != ESP_OK) {
        return ESP_ERR_INVALID_VERSION;
    }

    // Check SPI flash mode if app descriptor is provided
    if (part_type == ESP_PARTITION_TYPE_APP && app_desc != NULL) {
        // Get the running app's descriptor
        const esp_app_desc_t *running_app_desc = esp_app_get_description();

        if (running_app_desc->spi_flash_mode == 0 || app_desc->spi_flash_mode == 0) {
            // Older image format, CONFIG_ESPTOOLPY_FLASHMODE_VAL not stored in the app descriptor
            ESP_LOGD(TAG, "Older image format and hence no SPI flash mode info is available");
            return ESP_OK;
        }

        // Compare SPI flash modes as stored in app descriptor (CONFIG_ESPTOOLPY_FLASHMODE_VAL)
        if (app_desc->spi_flash_mode != running_app_desc->spi_flash_mode) {
            ESP_LOGE(TAG, "SPI flash mode mismatch: running app has mode %d, new app has mode %d",
                    running_app_desc->spi_flash_mode, app_desc->spi_flash_mode);
            return ESP_ERR_OTA_SPI_MODE_MISMATCH;
        }
    }

    return ESP_OK;
}

// if valid == false - will done rollback with reboot. After reboot will boot previous OTA[x] or Factory partition.
// if valid == true  - it confirm that current OTA[x] is workable. Reboot will not happen.
static esp_err_t esp_ota_current_ota_is_workable(bool valid)
{
    esp_ota_select_entry_t otadata[2];
    const esp_partition_t *otadata_partition = read_otadata(otadata);
    if (otadata_partition == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    int active_otadata = bootloader_common_get_active_otadata(otadata);
    if (active_otadata != -1 && esp_ota_get_app_partition_count() != 0) {
        if (valid == true && otadata[active_otadata].ota_state != ESP_OTA_IMG_VALID) {
            otadata[active_otadata].ota_state = ESP_OTA_IMG_VALID;
            ESP_LOGD(TAG, "OTA[current] partition is marked as VALID");
            esp_err_t err = rewrite_ota_seq(otadata, otadata[active_otadata].ota_seq, active_otadata, otadata_partition);
#ifdef CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
            if (err == ESP_OK) {
                return esp_ota_set_anti_rollback();
            }
#endif
            return err;
        } else if (valid == false) {
            if (esp_ota_check_rollback_is_possible() == false) {
                ESP_LOGE(TAG, "Rollback is not possible, do not have any suitable apps in slots");
                return ESP_ERR_OTA_ROLLBACK_FAILED;
            }
            ESP_LOGD(TAG, "OTA[current] partition is marked as INVALID");
            otadata[active_otadata].ota_state = ESP_OTA_IMG_INVALID;
            esp_err_t err = rewrite_ota_seq(otadata, otadata[active_otadata].ota_seq, active_otadata, otadata_partition);
            if (err != ESP_OK) {
                return err;
            }
            ESP_LOGI(TAG, "Rollback to previously worked partition.");
        }
    } else {
        ESP_LOGE(TAG, "Running firmware is factory");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t esp_ota_mark_app_valid_cancel_rollback(void)
{
    return esp_ota_current_ota_is_workable(true);
}

esp_err_t esp_ota_mark_app_invalid_rollback(void)
{
    return esp_ota_current_ota_is_workable(false);
}

esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void)
{
    esp_err_t ret = esp_ota_mark_app_invalid_rollback();
    if (ret == ESP_OK) {
        esp_restart();
    }
    return ret;
}

static bool check_invalid_otadata (const esp_ota_select_entry_t *s) {
    return s->ota_seq != UINT32_MAX &&
           s->crc == bootloader_common_ota_select_crc(s) &&
           (s->ota_state == ESP_OTA_IMG_INVALID ||
            s->ota_state == ESP_OTA_IMG_ABORTED);
}

static int get_last_invalid_otadata(const esp_ota_select_entry_t *two_otadata)
{

    bool invalid_otadata[2];
    invalid_otadata[0] = check_invalid_otadata(&two_otadata[0]);
    invalid_otadata[1] = check_invalid_otadata(&two_otadata[1]);
    int num_invalid_otadata = bootloader_common_select_otadata(two_otadata, invalid_otadata, false);
    ESP_LOGD(TAG, "Invalid otadata[%d]", num_invalid_otadata);
    return num_invalid_otadata;
}

const esp_partition_t* esp_ota_get_last_invalid_partition(void)
{
    esp_ota_select_entry_t otadata[2];
    if (read_otadata(otadata) == NULL) {
        return NULL;
    }

    int invalid_otadata = get_last_invalid_otadata(otadata);

    int ota_app_count = esp_ota_get_app_partition_count();
    if (invalid_otadata != -1 && ota_app_count != 0) {
        int ota_slot = (otadata[invalid_otadata].ota_seq - 1) % ota_app_count;
        ESP_LOGD(TAG, "Find invalid ota_%d app", ESP_PARTITION_SUBTYPE_APP_OTA_MIN + ota_slot);

        const esp_partition_t* invalid_partition = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_MIN + ota_slot, NULL);
        if (invalid_partition != NULL) {
            if (image_validate(invalid_partition, ESP_IMAGE_VERIFY_SILENT) != ESP_OK) {
                ESP_LOGD(TAG, "Last invalid partition has corrupted app");
                return NULL;
            }
        }
        return invalid_partition;
    }
    return NULL;
}

esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition, esp_ota_img_states_t *ota_state)
{
    if (partition == NULL || ota_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!is_ota_partition(partition)) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    esp_ota_select_entry_t otadata[2];
    int ota_app_count = esp_ota_get_app_partition_count();
    if (read_otadata(otadata) == NULL || ota_app_count == 0) {
        return ESP_ERR_NOT_FOUND;
    }

    int req_ota_slot = partition->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_MIN;
    bool not_found = true;
    for (int i = 0; i < 2; ++i) {
        int ota_slot = (otadata[i].ota_seq - 1) % ota_app_count;
        if (ota_slot == req_ota_slot && otadata[i].crc == bootloader_common_ota_select_crc(&otadata[i])) {
            *ota_state = otadata[i].ota_state;
            not_found = false;
            break;
        }
    }

    if (not_found) {
        return ESP_ERR_NOT_FOUND;
    }

    return ESP_OK;
}

static esp_err_t erase_last_boot_app_partition(bool skip_app_part_erase)
{
    esp_ota_select_entry_t otadata[2];
    const esp_partition_t* ota_data_partition = read_otadata(otadata);
    if (ota_data_partition == NULL) {
        return ESP_FAIL;
    }

    int active_otadata = bootloader_common_get_active_otadata(otadata);
    int ota_app_count = esp_ota_get_app_partition_count();
    if (active_otadata == -1 || ota_app_count == 0) {
        return ESP_FAIL;
    }

    int inactive_otadata = (~active_otadata)&1;
    if (otadata[inactive_otadata].ota_seq == UINT32_MAX || otadata[inactive_otadata].crc != bootloader_common_ota_select_crc(&otadata[inactive_otadata])) {
        return ESP_FAIL;
    }

    int ota_slot = (otadata[inactive_otadata].ota_seq - 1) % ota_app_count; // Actual OTA partition selection
    ESP_LOGD(TAG, "finding last_boot_app_partition ota_%d app...", ESP_PARTITION_SUBTYPE_APP_OTA_MIN + ota_slot);

    const esp_partition_t* last_boot_app_partition_from_otadata = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_MIN + ota_slot, NULL);
    if (last_boot_app_partition_from_otadata == NULL) {
        return ESP_FAIL;
    }

    const esp_partition_t* running_partition = esp_ota_get_running_partition();
    if (running_partition == NULL || last_boot_app_partition_from_otadata == running_partition) {
        return ESP_FAIL;
    }

    if (!skip_app_part_erase) {
        esp_err_t err = esp_partition_erase_range(last_boot_app_partition_from_otadata, 0, last_boot_app_partition_from_otadata->size);
        if (err != ESP_OK) {
            return err;
        }
    }

    int sec_id = inactive_otadata;
    esp_err_t err = esp_partition_erase_range(ota_data_partition, sec_id * ota_data_partition->erase_size, ota_data_partition->erase_size);
    if (err != ESP_OK) {
        return err;
    }

    return ESP_OK;
}

esp_err_t esp_ota_erase_last_boot_app_partition(void)
{
    return erase_last_boot_app_partition(false);
}

esp_err_t esp_ota_invalidate_inactive_ota_data_slot(void)
{
    return erase_last_boot_app_partition(true);
}

#if SOC_SUPPORT_SECURE_BOOT_REVOKE_KEY && CONFIG_SECURE_BOOT_V2_ENABLED

// Validates the image at "app_pos" with the secure boot digests other than "revoked_key_index"
static bool validate_img(esp_ota_secure_boot_public_key_index_t revoked_key_index, esp_partition_pos_t *app_pos)
{
    bool verified = false;
    for (int i = 0; i < SOC_EFUSE_SECURE_BOOT_KEY_DIGESTS; i++) {
        if (i == revoked_key_index) {
            continue;
        }
        if (esp_secure_boot_verify_with_efuse_digest_index(i, app_pos) == ESP_OK) {
            verified = true;
            ESP_LOGI(TAG, "Application successfully verified with public key digest %d", i);
            break;
        }
    }
    return verified;
}

esp_err_t esp_ota_revoke_secure_boot_public_key(esp_ota_secure_boot_public_key_index_t index)
{
    if (!esp_secure_boot_enabled()) {
        ESP_LOGE(TAG, "Secure boot v2 has not been enabled.");
        return ESP_FAIL;
    }

    if (index != SECURE_BOOT_PUBLIC_KEY_INDEX_0 &&
         index != SECURE_BOOT_PUBLIC_KEY_INDEX_1 &&
         index != SECURE_BOOT_PUBLIC_KEY_INDEX_2) {
        ESP_LOGE(TAG, "Invalid Index found for public key revocation %d.", index);
        return ESP_ERR_INVALID_ARG;
    }

    const esp_partition_t *running_app_part = esp_ota_get_running_partition();
    esp_err_t ret = ESP_FAIL;
#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK
    esp_ota_img_states_t running_app_state;
    ret = esp_ota_get_state_partition(running_app_part, &running_app_state);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_get_state_partition returned: %s", esp_err_to_name(ret));
        return ESP_FAIL;
    }
    if (running_app_state != ESP_OTA_IMG_VALID) {
        ESP_LOGE(TAG, "The current running application is not marked as a valid image. Aborting..");
        return ESP_FAIL;
    }
#endif

    esp_secure_boot_key_digests_t trusted_keys;
    ret = esp_secure_boot_read_key_digests(&trusted_keys);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Could not read the secure boot key digests from efuse. Aborting..");
        return ESP_FAIL;
    }

    if (trusted_keys.key_digests[index] == NULL) {
        ESP_LOGI(TAG, "Given public key digest(%d) is already revoked.", index);
        return ESP_OK;
    }

    /* Check if the application can be verified with a key other than the one being revoked */
    esp_partition_pos_t running_app_pos = {
        .offset = running_app_part->address,
        .size   = running_app_part->size,
    };

    if (!validate_img(index, &running_app_pos)) {
        ESP_LOGE(TAG, "Application cannot be verified with any key other than the one being revoked");
        return ESP_FAIL;
    }

    /* Check if bootloder can be verified with any key other than the one being revoked */
    esp_partition_pos_t bootloader_pos = {
        .offset = ESP_BOOTLOADER_OFFSET,
        .size   = (esp_partition_table_get_offset() - ESP_BOOTLOADER_OFFSET),
    };

    if (!validate_img(index, &bootloader_pos)) {
        ESP_LOGE(TAG, "Bootloader cannot be verified with any key other than the one being revoked");
        return ESP_FAIL;
    }

    esp_err_t err = esp_efuse_set_digest_revoke(index);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to revoke digest (0x%x).", err);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Revoked signature block %d.", index);
    return ESP_OK;
}
#endif
