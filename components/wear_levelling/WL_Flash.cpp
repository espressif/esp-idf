/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include "esp_random.h"
#include "esp_log.h"
#include "WL_Flash.h"
#include <stdlib.h>
#include "crc32.h"
#include <string.h>
#include <stddef.h>
#include <inttypes.h>

static const char *TAG = "wl_flash";

// Seed value for CRC32 calculations used throughout WL state management.
// All CRCs (config, state validation, pos update records) use this constant.
#ifndef WL_CFG_CRC_CONST
#define WL_CFG_CRC_CONST UINT32_MAX
#endif // WL_CFG_CRC_CONST

// Early-return macro: logs an error and returns the result if it's not ESP_OK.
#define WL_RESULT_CHECK(result) \
    if (result != ESP_OK) { \
        ESP_LOGE(TAG,"%s(%d): result = 0x%08" PRIx32, __FUNCTION__, __LINE__, (uint32_t) result); \
        return (result); \
    }

// wl_state_t must be a multiple of 32 bytes (flash encryption unit size) so that
// the state header occupies whole encryption blocks and the pos update records
// appended right after it start on a block boundary.
#ifndef _MSC_VER // MSVS has different format for this define
static_assert(sizeof(wl_state_t) % 32 == 0, "wl_state_t structure size must be multiple of flash encryption unit size");
#endif // _MSC_VER


WL_Flash::WL_Flash()
{
}

WL_Flash::~WL_Flash()
{
    free(this->temp_buff);
}

// Configures the WL layer: validates parameters, computes the flash layout,
// and allocates the temporary copy buffer.
//
// Layout (offsets within the underlying Flash_Access, i.e. the esp_partition
// or the whole BDL device; wl_partition_start_addr is 0 in both callers):
//
//   Partition start                                                    Partition end
//   |                                                                            |
//   |<--- user data pages (N+1 incl. dummy) --->|<-state1->|<-state2->|<- cfg ->|
//   ^                                           ^          ^          ^
//   wl_partition_start_addr               addr_state1  addr_state2  addr_cfg
//
// flash_size = (usable_pages - 1) * wl_page_size
//   where usable_pages = (partition_size - 2*state_size - cfg_size) / wl_page_size
//   and the "-1" reserves space for the dummy sector. If wl_page_size is larger
//   than flash_sector_size, a remainder smaller than one page before addr_state1
//   stays unused.
esp_err_t WL_Flash::config(wl_config_t *cfg, Flash_Access *partition)
{
    ESP_LOGV(TAG, "%s partition_start_addr=0x%08" PRIx32 ", wl_partition_size=0x%08" PRIx32 ", wl_page_size=0x%08" PRIx32 ", flash_sector_size=0x%08" PRIx32 ", wl_update_rate=0x%08" PRIx32 ", wl_pos_update_record_size=0x%08" PRIx32 ", version=0x%08" PRIx32 ", wl_temp_buff_size=0x%08" PRIx32 , __func__,
             (uint32_t) cfg->wl_partition_start_addr,
             cfg->wl_partition_size,
             cfg->wl_page_size,
             cfg->flash_sector_size,
             cfg->wl_update_rate,
             cfg->wl_pos_update_record_size,
             cfg->version,
             (uint32_t) cfg->wl_temp_buff_size);

    // Compute CRC for the config struct (covers all fields except crc32 itself)
    cfg->crc32 = crc32::crc32_le(WL_CFG_CRC_CONST, (const unsigned char *)cfg, offsetof(wl_config_t, crc32));
    esp_err_t result = ESP_OK;
    memcpy(&this->cfg, cfg, sizeof(wl_config_t));
    // Ensure temp buffer is at least as large as one pos update record
    if (this->cfg.wl_temp_buff_size < this->cfg.wl_pos_update_record_size) {
        this->cfg.wl_temp_buff_size = this->cfg.wl_pos_update_record_size;
    }
    this->configured = false;
    if (cfg == NULL) {
        result = ESP_ERR_INVALID_ARG;
    }
    this->partition = partition;
    if (partition == NULL) {
        result = ESP_ERR_INVALID_ARG;
    }
    if ((this->cfg.flash_sector_size % this->cfg.wl_temp_buff_size) != 0) {
        result = ESP_ERR_INVALID_ARG;
    }
    // wl_page_size must be at least flash_sector_size
    if (this->cfg.wl_page_size < this->cfg.flash_sector_size) {
        result = ESP_ERR_INVALID_ARG;
    }
    WL_RESULT_CHECK(result);

    // Compute state sector size: must hold wl_state_t header + one pos update
    // record per flash sector in the partition. Round up to flash sector boundary.
    this->state_size = this->cfg.flash_sector_size;
    if (this->state_size < (sizeof(wl_state_t) + (this->cfg.wl_partition_size / this->cfg.flash_sector_size)*this->cfg.wl_pos_update_record_size)) {
        this->state_size = ((sizeof(wl_state_t) + (this->cfg.wl_partition_size / this->cfg.flash_sector_size) * this->cfg.wl_pos_update_record_size) + this->cfg.flash_sector_size - 1) / this->cfg.flash_sector_size;
        this->state_size = this->state_size * this->cfg.flash_sector_size;
    }
    // Config sector size: round up sizeof(wl_config_t) to flash sector boundary
    this->cfg_size = (sizeof(wl_config_t) + this->cfg.flash_sector_size - 1) / this->cfg.flash_sector_size;
    this->cfg_size = cfg_size * this->cfg.flash_sector_size;

    // Compute addresses: state1, state2, and cfg are allocated at the END of the partition
    this->addr_cfg = this->cfg.wl_partition_start_addr + this->cfg.wl_partition_size - this->cfg_size;
    this->addr_state1 = this->cfg.wl_partition_start_addr + this->cfg.wl_partition_size - this->state_size * 2 - this->cfg_size;
    this->addr_state2 = this->cfg.wl_partition_start_addr + this->cfg.wl_partition_size - this->state_size * 1 - this->cfg_size;

    // Usable flash size: total partition minus overhead (2x state + cfg + 1 dummy page)
    ptrdiff_t flash_sz = ((this->cfg.wl_partition_size - this->state_size * 2 - this->cfg_size) / this->cfg.wl_page_size - 1) * this->cfg.wl_page_size; // -1 remove dummy block
    this->flash_size = ((this->cfg.wl_partition_size - this->state_size * 2 - this->cfg_size) / this->cfg.wl_page_size - 1) * this->cfg.wl_page_size; // -1 remove dummy block

    ESP_LOGD(TAG, "%s - config result: state_size=0x%08" PRIx32 ", cfg_size=0x%08" PRIx32 ", addr_cfg=0x%08" PRIx32 ", addr_state1=0x%08" PRIx32 ", addr_state2=0x%08" PRIx32 ", flash_size=0x%08" PRIx32, __func__,
             (uint32_t) this->state_size,
             (uint32_t) this->cfg_size,
             (uint32_t) this->addr_cfg,
             (uint32_t) this->addr_state1,
             (uint32_t) this->addr_state2,
             (uint32_t) this->flash_size
            );
    if (flash_sz <= 0) {
        result = ESP_ERR_INVALID_ARG;
    }
    WL_RESULT_CHECK(result);

    // Allocate temp buffer used for data copy during dummy sector rotation and for pos update records
    this->temp_buff = (uint8_t *)malloc(this->cfg.wl_temp_buff_size);
    if (this->temp_buff == NULL) {
        result = ESP_ERR_NO_MEM;
    }
    WL_RESULT_CHECK(result);
    this->configured = true;
    return ESP_OK;
}

// Initializes the WL layer by reading state from flash and recovering from
// any interrupted operations.
//
// State recovery decision tree (based on CRC validity of state1 and state2):
//
//   Both CRCs valid?
//   ├─ Yes: same version as config?
//   │  ├─ No: reinitialize (initSections)
//   │  └─ Yes: CRC1 == CRC2?
//   │     ├─ Yes: normal boot, just recover dummy position
//   │     └─ No: state2 holds an older header — copy state1 to state2
//   ├─ Neither valid: try version upgrade (V1->V2), else fresh init
//   └─ One valid: recover the corrupted copy from the valid one
//
// In the first two cases, recoverPos() then searches the position update
// records to find the current dummy sector position. The "one valid" case does
// not call recoverPos() (see the comments there).
esp_err_t WL_Flash::init()
{
    esp_err_t result = ESP_OK;
    if (this->configured == false) {
        ESP_LOGW(TAG, "WL_Flash: not configured, call config() first");
        return ESP_ERR_INVALID_STATE;
    }
    // If flow will be interrupted by error, then this flag will be false
    this->initialized = false;
    // Read both state copies from flash
    this->partition->read(this->addr_state1, &this->state, sizeof(wl_state_t));
    wl_state_t sa_copy;
    wl_state_t *state_copy = &sa_copy;
    result = this->partition->read(this->addr_state2, state_copy, sizeof(wl_state_t));
    WL_RESULT_CHECK(result);

    // V2 CRC covers all fields up to (but not including) crc32
    int check_size = WL_STATE_CRC_LEN_V2;
    // Compute CRCs for both state copies
    uint32_t crc1 = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)&this->state, check_size);
    uint32_t crc2 = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)state_copy, check_size);

    ESP_LOGD(TAG, "%s - config ID=%" PRIu32 ", stored ID=%" PRIu32 ", wl_sec_erase_cycle_count=%" PRIu32 ", wl_block_size=%" PRIu32 ", wl_max_sec_erase_cycle_count=%" PRIu32 ", wl_dummy_sec_pos=%" PRIu32 ", wl_dummy_sec_move_count=0x%8.8" PRIX32,
             __func__,
             this->cfg.version,
             this->state.version,
             this->state.wl_sec_erase_cycle_count,
             this->state.wl_block_size,
             this->state.wl_max_sec_erase_cycle_count,
             this->state.wl_dummy_sec_pos,
             this->state.wl_dummy_sec_move_count);

    ESP_LOGD(TAG, "%s starts: crc1= 0x%08" PRIx32 ", crc2 = 0x%08" PRIx32 ", this->state.crc= 0x%08" PRIx32 ", state_copy->crc= 0x%08" PRIx32 ", version=%" PRIu32 ", read_version=%" PRIu32, __func__, crc1, crc2, this->state.crc32, state_copy->crc32, this->cfg.version, this->state.version);
    if ((crc1 == this->state.crc32) && (crc2 == state_copy->crc32)) {
        // --- Case 1: Both state copies have valid CRC ---
        if (this->state.version != this->cfg.version) {
            // Config version changed — reinitialize everything
            result = this->initSections();
            WL_RESULT_CHECK(result);
            result = this->recoverPos();
            WL_RESULT_CHECK(result);
        } else {
            if (crc1 != crc2) {
                // Both valid but different: state2 still holds an older, complete
                // header (e.g. power was lost after state1 was rewritten but before
                // state2 was). state1 is authoritative — copy its header and valid
                // pos records to state2.
                result = this->partition->erase_range(this->addr_state2, this->state_size);
                WL_RESULT_CHECK(result);
                result = this->partition->write(this->addr_state2, &this->state, sizeof(wl_state_t));
                WL_RESULT_CHECK(result);

                // Copy all position update records from state1 to state2
                for (size_t i = 0; i < ((this->cfg.wl_partition_size / this->cfg.flash_sector_size)); i++) {
                    bool pos_bits;
                    result = this->partition->read(this->addr_state1 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
                    WL_RESULT_CHECK(result);
                    pos_bits = this->OkBuffSet(i);
                    if (pos_bits == true) {
                        //this->fillOkBuff(i);
                        result = this->partition->write(this->addr_state2 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
                        WL_RESULT_CHECK(result);
                    }
                }
            }
            // Both states are now in sync — recover the dummy sector position
            ESP_LOGD(TAG, "%s: crc1=0x%08" PRIx32 ", crc2 = 0x%08" PRIx32 ", result= 0x%08" PRIx32 , __func__, crc1, crc2, (uint32_t)result);
            result = this->recoverPos();
            WL_RESULT_CHECK(result);
        }
    } else if ((crc1 != this->state.crc32) && (crc2 != state_copy->crc32)) {
        // --- Case 2: Neither state copy has valid CRC ---
        // Blank flash (all 0xFF), unrelated data, both copies corrupted, or a V1
        // layout. Try the V1->V2 migration; if it reports ESP_FAIL (no V1 state
        // found), format with initSections(). recoverPos() runs in both cases.
        // Note: errors other than ESP_FAIL from updateVersion() are not propagated.
        ESP_LOGD(TAG, "%s: try to update version - crc1= 0x%08" PRIx32 ", crc2 = 0x%08" PRIx32 ", result= 0x%08" PRIx32 , __func__, (uint32_t)crc1, (uint32_t)crc2, (uint32_t)result);
        result = this->updateVersion();
        if (result == ESP_FAIL) {
            ESP_LOGD(TAG, "%s: init flash sections", __func__);
            result = this->initSections();
            WL_RESULT_CHECK(result);
        }
        result = this->recoverPos();
        WL_RESULT_CHECK(result);
    } else {
        // --- Case 3: Exactly one state copy has valid CRC ---
        // Recover the corrupted copy from the valid one.
        if (crc1 == this->state.crc32) {
            // state1 is valid, state2 is corrupted — rebuild state2 from state1
            result = this->partition->erase_range(this->addr_state2, this->state_size);
            WL_RESULT_CHECK(result);
            result = this->partition->write(this->addr_state2, &this->state, sizeof(wl_state_t));
            WL_RESULT_CHECK(result);

            // Copy position update records from state1 to state2
            for (size_t i = 0; i < ((this->cfg.wl_partition_size / this->cfg.flash_sector_size)); i++) {
                bool pos_bits;
                result = this->partition->read(this->addr_state1 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
                WL_RESULT_CHECK(result);
                pos_bits = this->OkBuffSet(i);
                if (pos_bits == true) {
                    result = this->partition->write(this->addr_state2 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
                    WL_RESULT_CHECK(result);
                }
            }
            result = this->partition->read(this->addr_state2, &this->state, sizeof(wl_state_t));
            WL_RESULT_CHECK(result);
        } else {
            // state2 is valid, state1 is corrupted — rebuild state1 from state2
            result = this->partition->erase_range(this->addr_state1, this->state_size);
            WL_RESULT_CHECK(result);
            result = this->partition->write(this->addr_state1, state_copy, sizeof(wl_state_t));
            WL_RESULT_CHECK(result);

            // Copy position update records from state2 to state1
            for (size_t i = 0; i < ((this->cfg.wl_partition_size / this->cfg.flash_sector_size)); i++) {
                bool pos_bits;
                result = this->partition->read(this->addr_state2 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);

                WL_RESULT_CHECK(result);
                pos_bits = this->OkBuffSet(i);
                if (pos_bits == true) {
                    result = this->partition->write(this->addr_state1 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
                    WL_RESULT_CHECK(result);
                }
            }
            result = this->partition->read(this->addr_state1, &this->state, sizeof(wl_state_t));
            WL_RESULT_CHECK(result);
            // Resume at the last position. recoverPos() is NOT called on this path,
            // so this is the final dummy position. Typically reached when power was
            // lost while updateWL() was rewriting state1 on wrap-around: state2 then
            // holds the pre-wrap header with all pos records valid, and the next
            // rotation repeats the final copy and the wrap.
            this->state.wl_dummy_sec_pos = this->state.wl_part_max_sec_pos - 1;
        }
        // Both copies recovered. If config version changed, reinitialize.
        if (this->state.version != this->cfg.version) {
            result = this->initSections();
            WL_RESULT_CHECK(result);
        }
    }
    if (result != ESP_OK) {
        this->initialized = false;
        ESP_LOGE(TAG, "%s: returned 0x%08" PRIx32 , __func__, (uint32_t)result);
        return result;
    }
    this->initialized = true;
    ESP_LOGD(TAG, "%s - wl_dummy_sec_move_count= 0x%08" PRIx32 , __func__, (uint32_t)this->state.wl_dummy_sec_move_count);
    return ESP_OK;
}

// Determines the current dummy sector position from the position update
// records in state1. Each record is a CRC-based marker written by updateWL()
// when the dummy sector advances. The first position whose record does NOT
// validate (OkBuffSet returns false) is the current dummy sector position.
//
// The records form a prefix: positions 0..N-1 have valid records, positions
// N.. do not — so the dummy sector is at position N, found by binary search.
esp_err_t WL_Flash::recoverPos()
{
    esp_err_t result = ESP_OK;
    ESP_LOGV(TAG, "%s start", __func__);
    // Records are written in order and erased all at once on wrap-around, so valid
    // records always form a prefix - use binary search instead of a slow linear scan.
    size_t lo = 0;                                  // all records before lo are valid
    size_t hi = this->state.wl_part_max_sec_pos;    // all records from hi on are invalid
    while (lo < hi) {
        size_t i = lo + (hi - lo) / 2;
        bool pos_bits;
        result = this->partition->read(this->addr_state1 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
        WL_RESULT_CHECK(result);
        pos_bits = this->OkBuffSet(i);
        ESP_LOGV(TAG, "%s - check pos: result=0x%08" PRIx32 ", position= %" PRIu32 ", pos_bits= 0x%08" PRIx32 , __func__, (uint32_t) result, (uint32_t) i, (uint32_t) pos_bits);
        if (pos_bits) {
            lo = i + 1;
        } else {
            hi = i;
        }
    }

    this->state.wl_dummy_sec_pos = lo; // first invalid record, or wl_part_max_sec_pos if all are valid
    // All records valid: the last move finished but the wrap-around state rewrite
    // did not. Resume at the last position; the next updateWL() repeats that copy
    // and wraps.
    if (this->state.wl_dummy_sec_pos == this->state.wl_part_max_sec_pos && this->state.wl_dummy_sec_pos != 0) {
        this->state.wl_dummy_sec_pos--;
    }
    ESP_LOGD(TAG, "%s - this->state.wl_dummy_sec_pos= 0x%08" PRIx32 ", position= 0x%08" PRIx32 ", result= 0x%08" PRIx32 ", wl_part_max_sec_pos= 0x%08" PRIx32 , __func__, (uint32_t)this->state.wl_dummy_sec_pos, (uint32_t)lo, (uint32_t)result, (uint32_t)this->state.wl_part_max_sec_pos);
    ESP_LOGV(TAG, "%s done", __func__);
    return result;
}

// First-time initialization for a new or reformatted partition.
// Resets all counters, generates a random device ID, computes the maximum
// erase cycle count, and writes the fresh state to both state sectors
// and the config to the config sector.
esp_err_t WL_Flash::initSections()
{
    esp_err_t result = ESP_OK;
    this->state.wl_dummy_sec_pos = 0;
    this->state.wl_sec_erase_cycle_count = 0;
    this->state.wl_dummy_sec_move_count = 0;
    // Erase cycles before the dummy sector rotates. Effectively always equal to
    // wl_update_rate: the geometry-based product below is overwritten when
    // wl_update_rate != 0, and is 0 when it is 0 (meaning: rotate on every erase).
    this->state.wl_max_sec_erase_cycle_count = this->flash_size / this->state_size * this->cfg.wl_update_rate;
    if (this->cfg.wl_update_rate != 0) {
        this->state.wl_max_sec_erase_cycle_count = this->cfg.wl_update_rate;
    }
    this->state.version = this->cfg.version;
    this->state.wl_block_size = this->cfg.wl_page_size;
    this->state.wl_device_id = esp_random();
    memset(this->state.reserved, 0, sizeof(this->state.reserved));

    // Total number of positions the dummy sector can occupy (user pages + 1 dummy)
    this->state.wl_part_max_sec_pos = 1 + this->flash_size / this->cfg.wl_page_size;

    this->state.crc32 = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)&this->state, WL_STATE_CRC_LEN_V2);

    // Write state to both copies (redundant for crash safety)
    result = this->partition->erase_range(this->addr_state1, this->state_size);
    WL_RESULT_CHECK(result);
    result = this->partition->write(this->addr_state1, &this->state, sizeof(wl_state_t));
    WL_RESULT_CHECK(result);
    result = this->partition->erase_range(this->addr_state2, this->state_size);
    WL_RESULT_CHECK(result);
    result = this->partition->write(this->addr_state2, &this->state, sizeof(wl_state_t));
    WL_RESULT_CHECK(result);

    // Persist a copy of the config (informational; current code never reads it back)
    result = this->partition->erase_range(this->addr_cfg, this->cfg_size);
    WL_RESULT_CHECK(result);
    result = this->partition->write(this->addr_cfg, &this->cfg, sizeof(wl_config_t));
    WL_RESULT_CHECK(result);

    ESP_LOGD(TAG, "%s - this->state->wl_max_sec_erase_cycle_count= 0x%08" PRIx32 ", this->state->wl_part_max_sec_pos= 0x%08" PRIx32 , __func__, this->state.wl_max_sec_erase_cycle_count, this->state.wl_part_max_sec_pos);
    ESP_LOGD(TAG, "%s - result= 0x%08x" , __func__, result);
    return result;
}

// Version migration dispatcher. Tries each known migration path in order.
// Currently only supports V1 -> V2. Returns ESP_OK if migration succeeded,
// ESP_FAIL if no valid old-version state was found, or a flash access error.
esp_err_t WL_Flash::updateVersion()
{
    esp_err_t result = ESP_OK;

    result = this->updateV1_V2();
    if (result == ESP_OK) {
        return result;
    }
    // check next version
    return result;
}

// Migrates state from V1 to V2 format.
//
// V1 differences:
//   - CRC was stored in the wl_device_id field (no separate crc32 field)
//   - CRC covered fewer bytes (WL_STATE_CRC_LEN_V1 vs WL_STATE_CRC_LEN_V2)
//   - Position records were checked by their first byte only (0xFF = unwritten)
//
// Migration process:
//   1. Verify that both state copies have valid V1 CRCs and version == 1
//   2. Scan V1 pos records to find current dummy position
//   3. Rewrite state with V2 format (new CRC, random device_id)
//   4. Rewrite pos records using V2 format (CRC-based markers via fillOkBuff)
//   5. Write to both state copies
esp_err_t WL_Flash::updateV1_V2()
{
    esp_err_t result = ESP_OK;
    ESP_LOGV(TAG, "%s start", __func__);
    // V1 used a shorter CRC range
    int check_size = WL_STATE_CRC_LEN_V1;
    uint32_t crc1 = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)&this->state, check_size);
    wl_state_t sa_copy;
    wl_state_t *state_copy = &sa_copy;
    result = this->partition->read(this->addr_state2, state_copy, sizeof(wl_state_t));
    WL_RESULT_CHECK(result);
    uint32_t crc2 = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)state_copy, check_size);

    // In V1, CRC was stored in the wl_device_id field
    uint32_t v1_crc1 = this->state.wl_device_id;
    uint32_t v1_crc2 = state_copy->wl_device_id;

    ESP_LOGD(TAG, "%s - process crc1=0x%08" PRIx32 ", crc2=0x%08" PRIx32 ", v1_crc1=0x%08" PRIx32 ", v1_crc2=0x%08" PRIx32 ", version=%" PRIu32, __func__, crc1, crc2, v1_crc1, v1_crc2, this->state.version);

    // Verify this is genuinely a V1 state: both CRCs match, both stored as device_id, both version == 1
    if ((crc1 == v1_crc1) && (crc2 == v1_crc2) && (v1_crc1 == v1_crc2) && (this->state.version == 1) && (state_copy->version == 1)) {
        ESP_LOGI(TAG, "%s Update from V1 to V2, crc=0x%08" PRIx32 ", ", __func__, crc1);

        // Scan V1 pos records: check the first byte of each record slot (0xFF = unwritten)
        uint32_t pos = 0;
        for (size_t i = 0; i < this->state.wl_part_max_sec_pos; i++) {
            uint8_t pos_bits;
            result = this->partition->read(this->addr_state1 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, &pos_bits, 1);
            WL_RESULT_CHECK(result);
            ESP_LOGV(TAG, "%s- result= 0x%08" PRIx32 ", pos= %" PRIu32 ", pos_bits= 0x%08" PRIx32 , __func__, (uint32_t) result, (uint32_t) pos, (uint32_t) pos_bits);
            pos = i;
            if (pos_bits == 0xff) {
                break; // 0xFF = erased flash = no record written = current position
            }
        }
        ESP_LOGI(TAG, "%s wl_part_max_sec_pos=%" PRIu32 ", pos=%" PRIu32 ", state.ver=%" PRIu32 ", state2.ver=%" PRIu32, __func__, (uint32_t) this->state.wl_part_max_sec_pos, (uint32_t) pos, (uint32_t) this->state.version, (uint32_t) state_copy->version);
        if (pos == this->state.wl_part_max_sec_pos && pos != 0) {
            pos--;
        }
        WL_RESULT_CHECK(result);

        // Upgrade state to V2: new version, new random device_id, V2 CRC
        this->state.version = 2;
        this->state.wl_dummy_sec_pos = 0;
        this->state.wl_device_id = esp_random();
        memset(this->state.reserved, 0, sizeof(this->state.reserved));
        this->state.crc32 = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)&this->state, WL_STATE_CRC_LEN_V2);

        // Write new V2 state to state1
        result = this->partition->erase_range(this->addr_state1, this->state_size);
        WL_RESULT_CHECK(result);
        result = this->partition->write(this->addr_state1, &this->state, sizeof(wl_state_t));
        WL_RESULT_CHECK(result);

        // Rewrite pos records in V2 format (CRC-based markers) for state1
        memset(this->temp_buff, 0, this->cfg.wl_pos_update_record_size);
        for (uint32_t i = 0 ; i <= pos; i++) {
            this->fillOkBuff(i);
            result = this->partition->write(this->addr_state1 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
            WL_RESULT_CHECK(result);
        }

        // Write state copy to state2
        result = this->partition->erase_range(this->addr_state2, this->state_size);
        WL_RESULT_CHECK(result);
        result = this->partition->write(this->addr_state2, &this->state, sizeof(wl_state_t));
        WL_RESULT_CHECK(result);
        ESP_LOGD(TAG, "%s - wl_dummy_sec_move_count= 0x%08" PRIx32 ", pos= 0x%08" PRIx32 , __func__, this->state.wl_dummy_sec_move_count, this->state.wl_dummy_sec_pos);

        // Rewrite pos records in V2 format for state2
        memset(this->temp_buff, 0, this->cfg.wl_pos_update_record_size);
        for (uint32_t i = 0 ; i <= pos; i++) {
            this->fillOkBuff(i);
            result = this->partition->write(this->addr_state2 + sizeof(wl_state_t) + i * this->cfg.wl_pos_update_record_size, this->temp_buff, this->cfg.wl_pos_update_record_size);
            WL_RESULT_CHECK(result);
        }
        this->state.wl_dummy_sec_pos = pos;
        return result;
    }

    return ESP_FAIL;
}

// Fills the first 16 bytes of temp_buff with a 4-word CRC-based marker for
// position n. Word i is CRC32(device_id + n*4 + i), creating a position-specific
// pattern that can be verified later by OkBuffSet(). device_id is randomized on
// every format, which makes it unlikely that leftover data validates as a record.
// Assumes wl_pos_update_record_size == 16 (the default).
void WL_Flash::fillOkBuff(int n)
{
    uint32_t *buff = (uint32_t *)this->temp_buff;

    for (int i = 0 ; i < 4 ; i++) {
        buff[i] = this->state.wl_device_id + n * 4 + i;
        buff[i] = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)&buff[i], sizeof(uint32_t));
    }
}

// Validates whether temp_buff contains the expected CRC marker for position n.
// Returns true if all 4 words match (position n has been recorded), false if
// any word differs (this position has not been recorded — i.e., erased flash
// 0xFFFFFFFF or corrupted data). Used by recoverPos() to find the current
// dummy sector position.
bool WL_Flash::OkBuffSet(int n)
{
    bool result = true;
    uint32_t *data_buff = (uint32_t *)this->temp_buff;
    for (int i = 0 ; i < 4 ; i++) {
        uint32_t data = this->state.wl_device_id + n * 4 + i;
        uint32_t crc = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)&data, sizeof(uint32_t));
        if (crc != data_buff[i]) {
            result = false;
        }
    }
    return result;
}


// Core wear levelling rotation, called on every erase_sector() and from flush().
//
// Increments the erase cycle counter. If it hasn't reached the threshold
// (wl_max_sec_erase_cycle_count), returns immediately — no rotation needed.
//
// When the threshold is reached, the dummy sector rotates:
//
//   Physical slots, labelled with the logical page (Lx) they hold:
//
//   Before:  | L0 | L1 | DUMMY | L2 | L3 |
//                        pos=2
//
//   Step 1:  Copy slot 3 (pos+1, holds L2) into slot 2 (DUMMY)
//   Step 2:  Slot 3 becomes the new dummy sector
//
//   After:   | L0 | L1 | L2 | DUMMY | L3 |
//                             pos=3
//
// Completion of the move away from pos is recorded by writing a CRC-based
// marker (fillOkBuff) as record[pos] in both state copies. This is append-only
// — no erase needed until pos wraps around. The current dummy position is the
// index of the first missing record.
//
// When pos wraps around (reaches wl_part_max_sec_pos):
//   - pos resets to 0
//   - over the full cycle every page's data moved down one slot (slot 0's data
//     ended up in the last slot); move_count increments so calcAddr()
//     compensates for this one-page shift
//   - move_count is kept modulo N (= wl_part_max_sec_pos - 1 user pages)
//   - both state copies are erased (clearing all pos records) and the new
//     header is written, state1 first, then state2
esp_err_t WL_Flash::updateWL()
{
    esp_err_t result = ESP_OK;
    this->state.wl_sec_erase_cycle_count++;
    if (this->state.wl_sec_erase_cycle_count < this->state.wl_max_sec_erase_cycle_count) {
        return result; // Threshold not reached — no rotation needed
    }
    // --- Rotation triggered ---
    this->state.wl_sec_erase_cycle_count = 0;
    ESP_LOGV(TAG, "%s - wl_sec_erase_cycle_count= 0x%08" PRIx32 ", pos= 0x%08" PRIx32 , __func__, this->state.wl_sec_erase_cycle_count, this->state.wl_dummy_sec_pos);
    // Determine source: the page AFTER the current dummy sector (wraps around)
    size_t data_addr = this->state.wl_dummy_sec_pos + 1;
    if (data_addr >= this->state.wl_part_max_sec_pos) {
        data_addr = 0;
    }
    data_addr = this->cfg.wl_partition_start_addr + data_addr * this->cfg.wl_page_size;
    this->dummy_addr = this->cfg.wl_partition_start_addr + this->state.wl_dummy_sec_pos * this->cfg.wl_page_size;
    // Step 1: Erase the dummy sector to prepare it as the copy destination
    result = this->partition->erase_range(this->dummy_addr, this->cfg.wl_page_size);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "%s - erase wl dummy sector result= 0x%08x" , __func__, result);
        this->state.wl_sec_erase_cycle_count = this->state.wl_max_sec_erase_cycle_count - 1; // retry next time
        return result;
    }

    // Step 2: Copy data from the page after dummy into the (now empty) dummy sector.
    // This frees the source page to become the new dummy.
    size_t copy_count = this->cfg.wl_page_size / this->cfg.wl_temp_buff_size;
    for (size_t i = 0; i < copy_count; i++) {
        result = this->partition->read(data_addr + i * this->cfg.wl_temp_buff_size, this->temp_buff, this->cfg.wl_temp_buff_size);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "%s - not possible to read buffer, will try next time, result= 0x%08x" , __func__, result);
            this->state.wl_sec_erase_cycle_count = this->state.wl_max_sec_erase_cycle_count - 1; // retry next time
            return result;
        }
        result = this->partition->write(this->dummy_addr + i * this->cfg.wl_temp_buff_size, this->temp_buff, this->cfg.wl_temp_buff_size);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "%s - not possible to write buffer, will try next time, result= 0x%08x" , __func__, result);
            this->state.wl_sec_erase_cycle_count = this->state.wl_max_sec_erase_cycle_count - 1; // retry next time
            return result;
        }
    }
    // Step 3: Mark the move away from pos as complete by appending record[pos]
    // to both state copies. This is append-only (no erase needed).
    uint32_t byte_pos = this->state.wl_dummy_sec_pos * this->cfg.wl_pos_update_record_size;
    this->fillOkBuff(this->state.wl_dummy_sec_pos);
    result |= this->partition->write(this->addr_state1 + sizeof(wl_state_t) + byte_pos, this->temp_buff, this->cfg.wl_pos_update_record_size);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "%s - update position 1 result= 0x%08x" , __func__, result);
        this->state.wl_sec_erase_cycle_count = this->state.wl_max_sec_erase_cycle_count - 1; // retry next time
        return result;
    }
    this->fillOkBuff(this->state.wl_dummy_sec_pos);
    result |= this->partition->write(this->addr_state2 + sizeof(wl_state_t) + byte_pos, this->temp_buff, this->cfg.wl_pos_update_record_size);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "%s - update position 2 result= 0x%08x" , __func__, result);
        this->state.wl_sec_erase_cycle_count = this->state.wl_max_sec_erase_cycle_count - 1; // retry next time
        return result;
    }

    // Advance the dummy sector position
    this->state.wl_dummy_sec_pos++;
    if (this->state.wl_dummy_sec_pos >= this->state.wl_part_max_sec_pos) {
        // Dummy has cycled through all positions — one full rotation complete
        this->state.wl_dummy_sec_pos = 0;
        // Every page's data has moved down one slot over this cycle; increment
        // move_count so calcAddr() compensates for the one-page shift
        this->state.wl_dummy_sec_move_count++;
        if (this->state.wl_dummy_sec_move_count >= (this->state.wl_part_max_sec_pos - 1)) {
            this->state.wl_dummy_sec_move_count = 0;
        }
        // Full rotation: rewrite both state sectors (erase needed to reset pos records)
        this->state.crc32 = crc32::crc32_le(WL_CFG_CRC_CONST, (uint8_t *)&this->state, WL_STATE_CRC_LEN_V2);

        result = this->partition->erase_range(this->addr_state1, this->state_size);
        WL_RESULT_CHECK(result);
        result = this->partition->write(this->addr_state1, &this->state, sizeof(wl_state_t));
        WL_RESULT_CHECK(result);
        result = this->partition->erase_range(this->addr_state2, this->state_size);
        WL_RESULT_CHECK(result);
        result = this->partition->write(this->addr_state2, &this->state, sizeof(wl_state_t));
        WL_RESULT_CHECK(result);
        ESP_LOGD(TAG, "%s - wl_dummy_sec_move_count= 0x%08" PRIx32 ", wl_dummy_sec_pos= 0x%08" PRIx32 ", ", __func__, this->state.wl_dummy_sec_move_count, this->state.wl_dummy_sec_pos);
    }
    if (result == ESP_OK) {
        ESP_LOGV(TAG, "%s - result= 0x%08x" , __func__, result);
    } else {
        ESP_LOGE(TAG, "%s - result= 0x%08x" , __func__, result);
    }
    return result;
}

// Translates a logical (user-visible) address to an offset relative to
// wl_partition_start_addr (callers add the start address).
//
// Two transformations are applied:
//   1. Compensate for move_count: subtract (move_count * page_size), modulo
//      flash_size. Each completed dummy cycle shifts all data down one page.
//   2. Skip the dummy sector: if the result falls at or after the dummy
//      sector's offset (wl_dummy_sec_pos * page_size), add one page_size.
size_t WL_Flash::calcAddr(size_t addr)
{
    size_t result = (this->flash_size - this->state.wl_dummy_sec_move_count * this->cfg.wl_page_size + addr) % this->flash_size;
    size_t dummy_addr = this->state.wl_dummy_sec_pos * this->cfg.wl_page_size;
    if (result < dummy_addr) {
        // Address is before dummy — no adjustment needed
    } else {
        result += this->cfg.wl_page_size;
    }
    ESP_LOGV(TAG, "%s - addr= 0x%08" PRIx32 " -> result= 0x%08" PRIx32 ", dummy_addr= 0x%08" PRIx32 , __func__, (uint32_t) addr, (uint32_t) result, (uint32_t)dummy_addr);
    return result;
}


size_t WL_Flash::get_flash_size()
{
    if (!this->configured) {
        return 0;
    }
    return this->flash_size;
}

size_t WL_Flash::get_sector_size()
{
    if (!this->configured) {
        return 0;
    }
    return this->cfg.flash_sector_size;
}

// Erases a single logical sector. First triggers wear levelling rotation
// (updateWL), then translates the logical sector address to physical via
// calcAddr() and erases the physical sector through the underlying
// Flash_Access (partition or BDL device).
esp_err_t WL_Flash::erase_sector(size_t sector)
{
    esp_err_t result = ESP_OK;
    if (!this->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGD(TAG, "%s - sector= 0x%08" PRIx32 , __func__, (uint32_t) sector);
    result = this->updateWL();
    WL_RESULT_CHECK(result);
    size_t virt_addr = this->calcAddr(sector * this->cfg.flash_sector_size);
    result = this->partition->erase_sector((this->cfg.wl_partition_start_addr + virt_addr) / this->cfg.flash_sector_size);
    WL_RESULT_CHECK(result);
    return result;
}

// Erases a byte range by converting it to sector erase operations. The start is
// rounded down and the size rounded up to flash_sector_size independently;
// alignment is not validated, so callers must pass a sector-aligned range.
// Each sector erase goes through erase_sector() which handles address
// translation and wear levelling.
esp_err_t WL_Flash::erase_range(size_t start_address, size_t size)
{
    esp_err_t result = ESP_OK;
    if (!this->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGD(TAG, "%s - start_address= 0x%08" PRIx32 ", size= 0x%08" PRIx32 , __func__, (uint32_t) start_address, (uint32_t) size);
    size_t erase_count = (size + this->cfg.flash_sector_size - 1) / this->cfg.flash_sector_size;
    size_t start_sector = start_address / this->cfg.flash_sector_size;
    for (size_t i = 0; i < erase_count; i++) {
        result = this->erase_sector(start_sector + i);
        WL_RESULT_CHECK(result);
    }
    ESP_LOGV(TAG, "%s - result= 0x%08x" , __func__, result);
    return result;
}

// Writes data to flash. Because address translation (calcAddr) may map
// different pages to non-contiguous physical locations, writes are split
// at page boundaries: if dest_addr is unaligned and the write crosses a page
// boundary, the head up to that boundary is written first; then each
// page-sized chunk is independently translated, and the last chunk handles
// the remainder. A zero-size write (on an initialized instance) is a no-op.
esp_err_t WL_Flash::write(size_t dest_addr, const void *src, size_t size)
{
    esp_err_t result = ESP_OK;
    if (!this->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (size == 0) {
        // size==0: (size-1) unsigned underflow would OOB the caller buffer.
        return ESP_OK;
    }
    ESP_LOGD(TAG, "%s - dest_addr= 0x%08" PRIx32 ", size= 0x%08" PRIx32 , __func__, (uint32_t) dest_addr, (uint32_t) size);
    // Logical WL pages are not physically contiguous (dummy sector), so an
    // unaligned request crossing a page boundary must write its head separately.
    size_t head = this->cfg.wl_page_size - (dest_addr % this->cfg.wl_page_size);
    // Peel only if unaligned and crossing the boundary; strict '>' keeps size >= 1 below.
    if (head < this->cfg.wl_page_size && size > head) {
        size_t virt_addr_head = this->calcAddr(dest_addr);
        result = this->partition->write(this->cfg.wl_partition_start_addr + virt_addr_head, src, head);
        WL_RESULT_CHECK(result);
        dest_addr += head;
        src = &((const uint8_t *)src)[head];
        size -= head;
    }
    uint32_t count = (size - 1) / this->cfg.wl_page_size;
    for (size_t i = 0; i < count; i++) {
        size_t virt_addr = this->calcAddr(dest_addr + i * this->cfg.wl_page_size);
        result = this->partition->write(this->cfg.wl_partition_start_addr + virt_addr, &((uint8_t *)src)[i * this->cfg.wl_page_size], this->cfg.wl_page_size);
        WL_RESULT_CHECK(result);
    }
    size_t virt_addr_last = this->calcAddr(dest_addr + count * this->cfg.wl_page_size);
    result = this->partition->write(this->cfg.wl_partition_start_addr + virt_addr_last, &((uint8_t *)src)[count * this->cfg.wl_page_size], size - count * this->cfg.wl_page_size);
    WL_RESULT_CHECK(result);
    return result;
}

// Reads data from flash. Like write(), splits at page boundaries (unaligned
// head first, if the read crosses a boundary) so each chunk is independently
// address-translated via calcAddr(). A zero-size read (on an initialized
// instance) is a no-op.
esp_err_t WL_Flash::read(size_t src_addr, void *dest, size_t size)
{
    esp_err_t result = ESP_OK;
    if (!this->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (size == 0) {
        // Same size==0 guard as write(); avoid (size-1) underflow below.
        return ESP_OK;
    }
    ESP_LOGD(TAG, "%s - src_addr= 0x%08" PRIx32 ", size= 0x%08" PRIx32 , __func__, (uint32_t) src_addr, (uint32_t) size);
    // Same unaligned-head split as write().
    size_t head = this->cfg.wl_page_size - (src_addr % this->cfg.wl_page_size);
    // Peel only if unaligned and crossing the boundary; strict '>' keeps size >= 1 below.
    if (head < this->cfg.wl_page_size && size > head) {
        size_t virt_addr_head = this->calcAddr(src_addr);
        result = this->partition->read(this->cfg.wl_partition_start_addr + virt_addr_head, dest, head);
        WL_RESULT_CHECK(result);
        src_addr += head;
        dest = &((uint8_t *)dest)[head];
        size -= head;
    }
    uint32_t count = (size - 1) / this->cfg.wl_page_size;
    for (size_t i = 0; i < count; i++) {
        size_t virt_addr = this->calcAddr(src_addr + i * this->cfg.wl_page_size);
        ESP_LOGV(TAG, "%s - real_addr= 0x%08" PRIx32 ", size= 0x%08" PRIx32 , __func__, (uint32_t) (this->cfg.wl_partition_start_addr + virt_addr), (uint32_t) size);
        result = this->partition->read(this->cfg.wl_partition_start_addr + virt_addr, &((uint8_t *)dest)[i * this->cfg.wl_page_size], this->cfg.wl_page_size);
        WL_RESULT_CHECK(result);
    }
    size_t virt_addr_last = this->calcAddr(src_addr + count * this->cfg.wl_page_size);
    result = this->partition->read(this->cfg.wl_partition_start_addr + virt_addr_last, &((uint8_t *)dest)[count * this->cfg.wl_page_size], size - count * this->cfg.wl_page_size);
    WL_RESULT_CHECK(result);
    return result;
}

Flash_Access *WL_Flash::get_part()
{
    return this->partition;
}
wl_config_t *WL_Flash::get_cfg()
{
    return &this->cfg;
}

// Force rotation by setting erase count to max-1, then calling updateWL()
// which will increment it to max and trigger the rotation.
esp_err_t WL_Flash::flush()
{
    esp_err_t result = ESP_OK;
    this->state.wl_sec_erase_cycle_count = this->state.wl_max_sec_erase_cycle_count - 1;
    result = this->updateWL();
    ESP_LOGD(TAG, "%s - result= 0x%08x, wl_dummy_sec_move_count= 0x%08" PRIx32, __func__, result, this->state.wl_dummy_sec_move_count);
    return result;
}
