/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "WL_Ext_Safe.h"
#include <stdlib.h>
#include <inttypes.h>
#include "esp_log.h"

static const char *TAG = "wl_ext_safe";

#define WL_EXT_RESULT_CHECK(result) \
    if (result != ESP_OK) { \
        ESP_LOGE(TAG,"%s(%d): result = 0x%08" PRIx32, __FUNCTION__, __LINE__, (uint32_t) result); \
        return (result); \
    }

#ifndef FLASH_ERASE_VALUE
#define FLASH_ERASE_VALUE 0xffffffff
#endif // FLASH_ERASE_VALUE


/** Magic value written to sector_restore_sign to indicate a transaction is in progress.
 *  After the transaction state sector is erased, this field reads as 0xFFFFFFFF (no transaction). */
#ifndef WL_EXT_SAFE_OK
#define WL_EXT_SAFE_OK 0x12345678
#endif // WL_EXT_SAFE_OK

/** Transaction state persisted to buff_trans_state_addr during a crash-safe erase.
 *  If it is not cleared (power loss, or a failed flash operation), recover() uses these
 *  fields to replay the restore operation on the next mount (init()), or at the start of
 *  the next erase_sector_fit(). */
struct WL_Ext_Safe_State {
public:
    uint32_t sector_restore_sign;       // WL_EXT_SAFE_OK if a transaction is pending, 0xFFFFFFFF if not
    uint32_t sector_base_addr;          // index (in flash_sector_size units, WL address space) of the sector being erased
    uint32_t sector_base_addr_offset;   // index of the first virtual sector within the physical sector to erase
    uint32_t count;                     // number of consecutive virtual sectors to erase
};

WL_Ext_Safe::WL_Ext_Safe(): WL_Ext_Perf()
{
}

WL_Ext_Safe::~WL_Ext_Safe()
{
}

esp_err_t WL_Ext_Safe::config(WL_Config_s *cfg, Flash_Access *partition)
{
    esp_err_t result = ESP_OK;

    result = WL_Ext_Perf::config(cfg, partition);
    WL_EXT_RESULT_CHECK(result);

    // The two reserved sectors are taken from the WL_Ext_Perf space. Reject partitions
    // that leave no sector for user data, otherwise the sizes below underflow.
    if (WL_Ext_Perf::get_flash_size() <= 2 * this->flash_sector_size) {
        ESP_LOGE(TAG, "%s: partition too small for safety mode, wl size = %" PRIu32 ", needs > %" PRIu32, __func__,
                 (uint32_t) WL_Ext_Perf::get_flash_size(), (uint32_t) (2 * this->flash_sector_size));
        this->configured = false;
        return ESP_ERR_INVALID_ARG;
    }

    // Reserve the last two flash-sector-sized blocks of the Perf-mode WL address
    // space. They are accessed through WL like user data, so they are
    // wear-levelled as well:
    //
    //   |<--- Safe usable space --->|<-- state -->|<-- dump -->|
    //                               ^             ^
    //                     buff_trans_state_addr   dump_addr
    //
    // The whole span is the Perf-mode usable space (WL_Ext_Perf::get_flash_size());
    // the part left of the state sector is WL_Ext_Safe::get_flash_size().
    // buff_trans_state_addr: stores WL_Ext_Safe_State (transaction journal)
    // dump_addr: stores backup of virtual sectors that must survive the erase
    this->buff_trans_state_addr = WL_Ext_Perf::get_flash_size() - 2 * this->flash_sector_size;
    this->dump_addr = WL_Ext_Perf::get_flash_size() - 1 * this->flash_sector_size;
    return ESP_OK;
}

esp_err_t WL_Ext_Safe::init()
{
    esp_err_t result = ESP_OK;
    ESP_LOGV(TAG, "%s", __func__);

    result = WL_Ext_Perf::init();
    WL_EXT_RESULT_CHECK(result);

    //check if any buffer write operation was pending and recover data if needed
    result = this->recover();
    return result;
}

size_t WL_Ext_Safe::get_flash_size()
{
    ESP_LOGV(TAG, "%s size = %" PRIu32, __func__, (uint32_t) (WL_Ext_Perf::get_flash_size() - 2 * this->flash_sector_size));
    return WL_Ext_Perf::get_flash_size() - 2 * this->flash_sector_size;
}

/**
 * @brief Finishes an incomplete erase_sector_fit() transaction.
 *
 * Called from init() (on mount) and from erase_sector_fit() while a previous
 * transaction is pending. Reads WL_Ext_Safe_State from buff_trans_state_addr. If
 * sector_restore_sign equals WL_EXT_SAFE_OK and the record's fields are in range,
 * a transaction was interrupted:
 *   1. Read the backup data from dump_addr into sector_buffer
 *   2. Re-erase the target physical sector (it may be partially written)
 *   3. Write back only the virtual sectors that were NOT part of the original
 *      erase request (i.e., sectors outside [offset, offset+count))
 *   4. Clear the transaction state sector
 *
 * If the sign matches but a field is out of range (e.g. the write of the record
 * was interrupted), the record is discarded: the state sector is erased and user
 * data is not touched. The target sector is only erased after the record was
 * written successfully, so there is nothing to restore.
 *
 * This is idempotent: if power fails during recovery itself, the same
 * recovery runs again on the next mount because the state is only cleared at the end.
 *
 * The fields are not protected by a checksum, so the range check does not catch
 * an incomplete record whose fields happen to be in range: if power fails while
 * the record itself is being written or cleared, safe recovery is not guaranteed.
 */
esp_err_t WL_Ext_Safe::recover()
{
    esp_err_t result = ESP_OK;

    // read WL_Ext_Safe_State from flash memory at buff_trans_state_addr
    WL_Ext_Safe_State state;
    result = this->read(this->buff_trans_state_addr, &state, sizeof(WL_Ext_Safe_State));
    WL_EXT_RESULT_CHECK(result);
    ESP_LOGV(TAG, "%s recover, start_addr = 0x%08" PRIx32 ", sector_base_addr = 0x%08" PRIx32 ",  sector_base_addr_offset= %" PRIu32 ", count=%" PRIu32, __func__, state.sector_restore_sign, state.sector_base_addr, state.sector_base_addr_offset, state.count);

    // A failed or interrupted write of the state can leave the sign set while the other fields
    // are incomplete. The target sector is only erased after the state was written successfully,
    // so such a record is discarded without touching user data.
    const bool record_ok =
        state.sector_base_addr < this->get_flash_size() / this->flash_sector_size
        && state.sector_base_addr_offset < this->flash_fat_sector_size_factor
        && state.count >= 1
        && state.count <= this->flash_fat_sector_size_factor - state.sector_base_addr_offset;

    // check if we have any incomplete transaction pending.
    if (state.sector_restore_sign == WL_EXT_SAFE_OK && record_ok) {

        // recover data from dump_addr and store it to temporary storage sector_buffer.
        result = this->read(this->dump_addr, this->sector_buffer, this->flash_sector_size);
        WL_EXT_RESULT_CHECK(result);

        //erase complete flash sector
        result = this->erase_sector(state.sector_base_addr);
        WL_EXT_RESULT_CHECK(result);

        /* Restore data which was previously stored to sector_buffer
         back to data area provided by WL_Ext_Safe_State state */
        for (int i = 0; i < this->flash_fat_sector_size_factor; i++) {
            if ((i < state.sector_base_addr_offset) || (i >= state.count + state.sector_base_addr_offset)) {
                result = this->write(state.sector_base_addr * this->flash_sector_size + i * this->fat_sector_size, &this->sector_buffer[i * this->fat_sector_size / sizeof(uint32_t)], this->fat_sector_size);
                WL_EXT_RESULT_CHECK(result);
            }
        }

        // clear the buffer transaction state after the data recovery.
        result = this->erase_range(this->buff_trans_state_addr, this->flash_sector_size);
    } else if (state.sector_restore_sign == WL_EXT_SAFE_OK) {
        ESP_LOGW(TAG, "%s: discarding invalid transaction state, sector_base_addr = 0x%08" PRIx32 ", sector_base_addr_offset = %" PRIu32 ", count = %" PRIu32,
                 __func__, state.sector_base_addr, state.sector_base_addr_offset, state.count);
        result = this->erase_range(this->buff_trans_state_addr, this->flash_sector_size);
    }
    return result;
}

/**
 * @brief Crash-safe partial-sector erase using a write-ahead log protocol.
 *
 * When virtual sectors (e.g. 512 bytes) are smaller than physical sectors (typically 4096 bytes),
 * erasing one virtual sector requires erasing the entire physical sector. The other virtual
 * sectors sharing that physical sector must be preserved. This function makes
 * that operation safe against power loss using three phases:
 *
 *   Before Phase 1: if a previous call failed after writing its transaction state
 *   (transaction_pending), finish that transaction with recover() first, while its
 *   dump is still intact.
 *
 *   Phase 1 - PREPARE:
 *     a) Read surviving virtual sectors into RAM (sector_buffer)
 *     b) Persist sector_buffer to dump_addr (erase + write)
 *     c) Write WL_Ext_Safe_State with sector_restore_sign = WL_EXT_SAFE_OK (erase + write)
 *        -> After this point, power loss triggers recovery via recover(), as long as
 *           the record was written completely (see recover())
 *
 *   Phase 2 - EXECUTE:
 *     a) Erase the entire physical sector
 *     b) Write back surviving virtual sectors from sector_buffer
 *
 *   Phase 3 - COMMIT:
 *     a) Erase the transaction state sector (clears sector_restore_sign)
 *        -> After this, no recovery is needed
 *
 * The loop condition (i < pre_check_start) || (i >= count + pre_check_start)
 * selects virtual sectors OUTSIDE the erase range — these are the ones to preserve.
 */
esp_err_t WL_Ext_Safe::erase_sector_fit(uint32_t first_erase_sector, uint32_t count)
{
    esp_err_t result = ESP_OK;

    // Compute which physical sector contains the virtual sector, and the offset within it
    uint32_t flash_sector_base_addr = first_erase_sector / this->flash_fat_sector_size_factor;
    uint32_t pre_check_start = first_erase_sector % this->flash_fat_sector_size_factor;

    // A previous call failed after its transaction state may have been written. Finish that
    // transaction while its dump is still intact; overwriting the dump first would make a
    // recovery after power loss restore this call's data into the previous target sector.
    if (this->transaction_pending) {
        result = this->recover();
        WL_EXT_RESULT_CHECK(result);
        this->transaction_pending = false;
    }

    // --- Phase 1a: Read surviving virtual sectors into RAM ---
    ESP_LOGV(TAG, "%s first_erase_sector=0x%08" PRIx32 ", count = %" PRIu32, __func__, first_erase_sector, count);
    for (int i = 0; i < this->flash_fat_sector_size_factor; i++) {
        if ((i < pre_check_start) || (i >= count + pre_check_start)) {
            result = this->read(flash_sector_base_addr * this->flash_sector_size + i * this->fat_sector_size,
                                &this->sector_buffer[i * this->fat_sector_size / sizeof(uint32_t)],
                                this->fat_sector_size);
            WL_EXT_RESULT_CHECK(result);
        }
    }

    // --- Phase 1b: Persist backup to dump sector ---
    result = this->erase_sector(this->dump_addr / this->flash_sector_size);
    WL_EXT_RESULT_CHECK(result);
    result = this->write(this->dump_addr, this->sector_buffer, this->flash_sector_size);
    WL_EXT_RESULT_CHECK(result);

    // --- Phase 1c: Write transaction state (marks recovery as needed) ---
    WL_Ext_Safe_State state;
    state.sector_restore_sign = WL_EXT_SAFE_OK;
    state.sector_base_addr = flash_sector_base_addr;
    state.sector_base_addr_offset = pre_check_start;
    state.count = count;

    result = this->erase_sector(this->buff_trans_state_addr / this->flash_sector_size);
    WL_EXT_RESULT_CHECK(result);
    // Even a failed write may have programmed the marker
    this->transaction_pending = true;
    result = this->write(this->buff_trans_state_addr + 0, &state, sizeof(WL_Ext_Safe_State));
    WL_EXT_RESULT_CHECK(result);

    // --- Phase 2a: Erase the full physical sector ---
    result = this->erase_sector(flash_sector_base_addr);
    WL_EXT_RESULT_CHECK(result);

    // --- Phase 2b: Restore surviving virtual sectors from RAM ---
    for (int i = 0; i < this->flash_fat_sector_size_factor; i++) {
        if ((i < pre_check_start) || (i >= count + pre_check_start)) {
            result = this->write(flash_sector_base_addr * this->flash_sector_size + i * this->fat_sector_size,
                                 &this->sector_buffer[i * this->fat_sector_size / sizeof(uint32_t)],
                                 this->fat_sector_size);
            WL_EXT_RESULT_CHECK(result);
        }
    }

    // --- Phase 3: Clear transaction state (commit) ---
    result = this->erase_sector(this->buff_trans_state_addr / this->flash_sector_size);
    WL_EXT_RESULT_CHECK(result);
    this->transaction_pending = false;

    return ESP_OK;
}
