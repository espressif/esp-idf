/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef _WL_Flash_H_
#define _WL_Flash_H_

#include "esp_err.h"
#include "Flash_Access.h"
#include "WL_Config.h"
#include "WL_State.h"

// Wear levelling layer for flash storage.
//
// Distributes erase cycles evenly across the partition to prevent any single
// flash sector from wearing out prematurely. Implements the Flash_Access
// interface so it can be used as a drop-in replacement for raw flash access.
// "Partition" below means the area exposed by the underlying Flash_Access
// (an esp_partition, or a whole BDL device).
//
// Inheritance:
//   Flash_Access
//       |
//       v
//   WL_Flash
//       |
//       v
//   WL_Ext_Perf
//       |
//       v
//   WL_Ext_Safe
//
// ## How wear levelling works
//
// The data area of the partition is divided into N+1 pages (wl_page_size
// each). One page is the "dummy sector" — it holds no live data and exists
// solely to receive data during rotation. All user-visible addresses are
// translated through calcAddr(), which applies an offset based on the current
// dummy sector position.
//
// updateWL() runs on every erase_sector() (and from flush()). Every wl_max_sec_erase_cycle_count
// calls (= wl_update_rate at format time), it rotates the dummy sector:
//   1. Copy data from the page AFTER the dummy sector into the dummy sector
//   2. The old data page becomes the new dummy sector (its position advances)
//   3. The completed move is recorded in the state sectors (pos update records)
//
// When the dummy sector has cycled through all positions (one full rotation),
// every page's data has moved down one physical slot. move_count is then
// incremented so that calcAddr() compensates for this one-page shift.
//
// ## Flash layout
//
//   |<--- user data pages (N+1 incl. dummy) --->|<-- state1 -->|<-- state2 -->|<-- cfg -->|
//
// State1 and state2 are redundant copies of wl_state_t + position update
// records. The config sector stores a copy of wl_config_t. All three are
// allocated at the END of the partition.
//
// ## State recovery
//
// On init(), the CRC of both state copies is checked:
//   - Both valid, same CRC: normal operation, recover dummy position from pos records
//   - Both valid, different CRC: state2 holds an older header; copy state1 -> state2
//   - One valid: recover the corrupted copy from the valid one (no recoverPos();
//     if state1 was the corrupted copy, resume at the last dummy position)
//   - Neither valid: version upgrade (updateVersion) or first format (initSections)
// If the stored version differs from the configured one, the state is
// reinitialized with initSections().
class WL_Flash : public Flash_Access
{
public :
    WL_Flash();
    ~WL_Flash() override;

    // Stores config parameters, computes flash layout addresses (state1,
    // state2, cfg), calculates usable flash_size, and allocates temp_buff.
    // 'partition' is the underlying storage (esp_partition or BDL device).
    // Must be called before init().
    virtual esp_err_t config(wl_config_t *cfg, Flash_Access *partition);

    // Reads state from flash, recovers from any interrupted operations,
    // and determines the current dummy sector position.
    virtual esp_err_t init();

    // Returns usable flash size (total partition minus state, cfg, and one dummy page).
    size_t get_flash_size() override;

    // Returns the physical flash sector size (from config).
    size_t get_sector_size() override;

    // Erases a single sector by logical index. Triggers wear levelling
    // rotation (updateWL) before performing the actual erase via the
    // underlying Flash_Access. The logical sector index is translated to a
    // physical address through calcAddr().
    esp_err_t erase_sector(size_t sector) override;

    // Erases a range of bytes. Delegates to erase_sector() for each sector in
    // the range. Callers must pass a sector-aligned range (not validated).
    esp_err_t erase_range(size_t start_address, size_t size) override;

    // Writes data to the flash. Splits writes at page boundaries (unaligned
    // head first, if the write crosses a boundary) so that each chunk is
    // independently address-translated via calcAddr(). A zero-size write is a
    // no-op.
    esp_err_t write(size_t dest_addr, const void *src, size_t size) override;

    // Reads data from the flash. Splits reads at page boundaries (unaligned
    // head first, if the read crosses a boundary) so that each chunk is
    // independently address-translated via calcAddr(). A zero-size read is a
    // no-op.
    esp_err_t read(size_t src_addr, void *dest, size_t size) override;

    // Forces a dummy sector rotation by setting the erase cycle counter to
    // max-1, so the increment in updateWL() reaches the threshold.
    esp_err_t flush() override;

    Flash_Access *get_part();
    wl_config_t *get_cfg();

protected:
    bool configured = false;    // true after config() succeeds
    bool initialized = false;   // true after init() succeeds
    wl_state_t state;           // current WL state (dummy pos, counters, etc.)
    wl_config_t cfg;            // copy of the configuration passed to config()
    Flash_Access *partition = NULL; // underlying storage (esp_partition or BDL device)

    size_t addr_cfg;            // offset of the config sector within the underlying Flash_Access
    size_t addr_state1;         // offset of state copy 1 within the underlying Flash_Access
    size_t addr_state2;         // offset of state copy 2 within the underlying Flash_Access
    size_t index_state1;        // (unused in current implementation)
    size_t index_state2;        // (unused in current implementation)

    size_t flash_size;          // usable flash size for user data (partition minus overhead)
    uint32_t state_size;        // size of one state copy in bytes (rounded up to whole flash sectors)
    uint32_t cfg_size;          // size of the config sector in bytes (rounded up to flash sector)
    uint8_t *temp_buff = NULL;  // temporary buffer (wl_temp_buff_size bytes) for data copy during rotation and pos records
    size_t dummy_addr;          // scratch: offset of the page being filled during an updateWL() rotation (stale afterwards)
    uint32_t pos_data[4];       // (unused in current implementation)

    // Initializes state for a fresh/new partition: sets dummy_sec_pos to 0,
    // computes max_sec_erase_cycle_count, writes state to both state sectors,
    // and writes config to the config sector.
    esp_err_t initSections();

    // Core wear levelling operation. Called on every erase_sector() and from
    // flush(). Increments the erase cycle counter. When it reaches max, rotates
    // the dummy sector: copies data from [pos+1] to [pos], records the completed
    // move as record[pos] in both state sectors, and advances pos. When pos wraps
    // around, increments move_count (so calcAddr() compensates for the shifted
    // data) and rewrites both state headers.
    esp_err_t updateWL();

    // Binary-searches the position update records in state1 to find the
    // current dummy sector position. Each record is validated via OkBuffSet();
    // valid records form a prefix, and the first invalid record indicates
    // the dummy position.
    esp_err_t recoverPos();

    // Translates a logical (user-visible) address to an offset relative to
    // wl_partition_start_addr. Compensates for move_count and skips over the
    // dummy sector.
    // Formula: result = (flash_size - move_count * page_size + addr) % flash_size,
    // then add page_size if result >= wl_dummy_sec_pos * page_size.
    size_t calcAddr(size_t addr);

    // Dispatches to version-specific updaters (currently only V1->V2).
    // Returns ESP_FAIL if no valid old-version state is found, or a flash
    // access error.
    esp_err_t updateVersion();

    // Migrates state from V1 format to V2. V1 stored the CRC in the
    // wl_device_id field; V2 uses a separate crc32 field and covers more
    // of the state structure.
    esp_err_t updateV1_V2();

    // Fills temp_buff with 4 CRC values derived from (wl_device_id + n*4 + i).
    // Used to write position update records — each record is a CRC-based
    // marker that indicates "the move away from position n has completed".
    void fillOkBuff(int n);

    // Checks whether temp_buff contains valid CRC values for position n.
    // Returns true if the record matches (position n was recorded), false
    // if not. The first n that returns false is the current dummy position.
    bool OkBuffSet(int n);
};

#endif // _WL_Flash_H_
