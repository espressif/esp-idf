/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef _WL_Ext_Perf_H_
#define _WL_Ext_Perf_H_

#include "Partition.h"
#include "WL_Flash.h"
#include "WL_Ext_Cfg.h"

// WL_Ext_Perf extends WL_Flash to support virtual sectors smaller than physical sectors.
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
// WL_Flash operates on full physical sectors (flash_sector_size: the erase size of the
// partition, typically 4096 bytes). When 512-byte virtual
// sectors are used, multiple virtual sectors share one physical sector. Erasing
// a single virtual sector requires erasing the entire physical sector, so the
// other virtual sectors' data must be preserved.
//
// WL_Ext_Perf handles this by buffering the surviving virtual sectors in RAM,
// erasing the physical sector, then writing them back. This is fast but NOT
// crash-safe: if power is lost between the erase and the restore, the buffered
// data is lost and the filesystem on top may become corrupted.
//
// For crash-safe operation, use WL_Ext_Safe which extends this class with a
// write-ahead log backed by flash.
class WL_Ext_Perf : public WL_Flash
{
public:
    WL_Ext_Perf();
    ~WL_Ext_Perf() override;

    // Reads virtual/physical sector sizes from config, computes the size factor,
    // and allocates sector_buffer for temporary storage during erase.
    esp_err_t config(WL_Config_s *cfg, Partition *partition) override;

    // Delegates to WL_Flash::init().
    esp_err_t init() override;

    // Returns usable flash size (same as WL_Flash; no additional overhead).
    size_t get_flash_size() override;

    // Returns the virtual sector size (e.g. 512 bytes), not the physical sector size.
    size_t get_sector_size() override;

    // Erases a flash-sector-sized WL sector by index. Delegates to WL_Flash::erase_sector().
    esp_err_t erase_sector(size_t sector) override;

    // Erases a range of virtual sectors. Handles three cases: partial physical sector at
    // the start (pre), full physical sectors in the middle (rest), and partial physical
    // sector at the end (post). Pre/post use erase_sector_fit() to preserve data.
    esp_err_t erase_range(size_t start_address, size_t size) override;

protected:
    uint32_t flash_sector_size;     // physical sector size (typically 4096 bytes)
    uint32_t fat_sector_size;       // virtual sector size (512 bytes with the Kconfig options; 4096 uses plain WL_Flash)

    // Ratio of flash_sector_size to fat_sector_size (e.g. 4096/512 = 8).
    // Used to determine how many virtual sectors fit in one physical sector.
    uint32_t flash_fat_sector_size_factor;

    // Heap-allocated buffer (flash_sector_size bytes) for temporarily holding
    // surviving virtual sectors during a partial-sector erase operation.
    uint32_t *sector_buffer;

    // Erases 'count' consecutive virtual sectors starting at 'start_sector',
    // all within the same physical sector. Buffers surviving virtual sectors in RAM,
    // erases the physical sector, then writes them back.
    // NOT crash-safe: power loss during this operation may lose the preserved
    // virtual sectors and corrupt the filesystem on top.
    // Overridden by WL_Ext_Safe to add write-ahead logging.
    virtual esp_err_t erase_sector_fit(uint32_t start_sector, uint32_t count);

};

#endif // _WL_Ext_Perf_H_
