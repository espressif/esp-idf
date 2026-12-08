/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef _WL_Ext_Safe_H_
#define _WL_Ext_Safe_H_

#include "Partition.h"
#include "WL_Flash.h"
#include "WL_Ext_Cfg.h"
#include "WL_Ext_Perf.h"

// WL_Ext_Safe extends WL_Ext_Perf with crash-safe partial-sector erase.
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
// When virtual sectors (512 bytes) are smaller than physical sectors (typically 4096 bytes),
// erasing a virtual sector requires erasing the entire physical sector that contains it.
// WL_Ext_Perf buffers the other virtual sectors in RAM and restores them after erase,
// but a power loss during this process loses that data.
//
// WL_Ext_Safe adds a write-ahead log: before erasing, it persists the buffer to
// a dedicated dump sector and writes a transaction state marker. On power
// loss, init() (i.e. the next mount) detects the marker and replays the restore
// from the dump sector, as long as the transaction record itself was written and
// cleared completely (see recover()). Both sectors are the last two flash-sector-sized blocks
// of the WL address space, so they are wear-levelled like user data.
// This costs 2 flash sectors (8 KB with 4096-byte sectors) and, for every erase that covers only part
// of a physical sector, 3 extra sector erases and 2 extra writes.
class WL_Ext_Safe : public WL_Ext_Perf
{
public:
    WL_Ext_Safe();
    ~WL_Ext_Safe() override;

    // Reserves 2 extra flash sectors (dump + transaction state) at the end of usable space.
    // Fails with ESP_ERR_INVALID_ARG if no sector would be left for user data.
    esp_err_t config(WL_Config_s *cfg, Partition *partition) override;

    // Initializes the parent class, then checks for and recovers any incomplete transaction.
    esp_err_t init() override;

    // Returns usable flash size, excluding the 2 reserved sectors (dump + transaction state).
    size_t get_flash_size() override;

protected:
    // Crash-safe partial-sector erase using a write-ahead log.
    // Backs up surviving virtual sectors to the dump sector, records transaction state,
    // erases the physical sector, restores surviving data, then clears the transaction state.
    esp_err_t erase_sector_fit(uint32_t start_sector, uint32_t count) override;

    // WL address of the backup (dump) sector. Before a partial-sector erase,
    // sector_buffer (holding the virtual sectors to preserve) is copied here so
    // they can be restored if power is lost mid-operation.
    uint32_t dump_addr;

    // WL address of the transaction state sector. Stores a WL_Ext_Safe_State struct
    // that indicates whether a recovery is pending. When erased (all 0xFF), no transaction
    // is in progress. When sector_restore_sign == WL_EXT_SAFE_OK, recovery is needed.
    uint32_t buff_trans_state_addr;

    // Set while a transaction state may be on flash but its erase_sector_fit() has not
    // completed, e.g. because a flash operation failed. The next erase_sector_fit()
    // must finish that transaction before it overwrites the dump sector.
    bool transaction_pending = false;

    // Called from init() (i.e. on mount), and from erase_sector_fit() while a previous
    // transaction is pending: replays a valid pending transaction from the dump sector,
    // or discards a record whose fields are out of range.
    esp_err_t recover();
};

#endif // _WL_Ext_Safe_H_
