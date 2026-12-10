/*
 * SPDX-FileCopyrightText: 2026 Spike (looxonline)
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * SPDX-FileContributor: 2026 Yu Jiacheng
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

#include "ff.h"
#include "diskio_impl.h"

namespace fatfs_test {

/** @brief Sparse synthetic disk with injectable read/write/sync failures. */
struct SyntheticDisk {
    std::vector<BYTE> &sector(uint32_t lba)
    {
        auto &bytes = sectors[lba];
        bytes.resize(sector_size);
        return bytes;
    }

    unsigned sector_size = 512;
    uint32_t sector_count = 131072;
    bool read_only = true;
    uint32_t failed_read = UINT32_MAX;
    uint32_t fail_write_lba = UINT32_MAX;
    bool fail_ctrl_sync_once = false;
    DRESULT capacity_result = RES_OK;
    unsigned writes = 0;
    unsigned ctrl_syncs = 0;
    unsigned capacity_queries = 0;
    std::map<uint32_t, std::vector<BYTE>> sectors;
    std::map<uint32_t, unsigned> reads;
    std::map<uint32_t, unsigned> sector_writes;
};

/** Active fixture for disk callbacks; Catch2 executes these cases sequentially. */
inline SyntheticDisk *g_disk = nullptr;

inline DSTATUS disk_ready(BYTE)
{
    return 0;
}

inline DRESULT read_disk(BYTE, BYTE *buffer, uint32_t start, UINT count)
{
    if (start >= g_disk->sector_count || count > g_disk->sector_count - start) {
        return RES_PARERR;
    }
    for (UINT i = 0; i < count; ++i) {
        uint32_t lba = start + i;
        ++g_disk->reads[lba];
        if (lba == g_disk->failed_read) {
            return RES_ERROR;
        }
        auto entry = g_disk->sectors.find(lba);
        if (entry == g_disk->sectors.end()) {
            memset(buffer, 0, g_disk->sector_size);
        } else {
            memcpy(buffer, entry->second.data(), g_disk->sector_size);
        }
        buffer += g_disk->sector_size;
    }
    return RES_OK;
}

inline DRESULT write_disk(BYTE, const BYTE *buffer, uint32_t start, UINT count)
{
    ++g_disk->writes;
    if (g_disk->read_only) {
        return RES_WRPRT;
    }
    if (start >= g_disk->sector_count || count > g_disk->sector_count - start) {
        return RES_PARERR;
    }
    for (UINT i = 0; i < count; ++i) {
        ++g_disk->sector_writes[start + i];
    }
    if (g_disk->fail_write_lba >= start && g_disk->fail_write_lba < start + count) {
        g_disk->fail_write_lba = UINT32_MAX;
        return RES_ERROR;
    }
    for (UINT i = 0; i < count; ++i) {
        auto &slot = g_disk->sectors[start + i];
        slot.resize(g_disk->sector_size);
        memcpy(slot.data(), buffer, g_disk->sector_size);
        buffer += g_disk->sector_size;
    }
    return RES_OK;
}

inline DRESULT control_disk(BYTE, BYTE command, void *buffer)
{
    if (command == GET_SECTOR_SIZE) {
        *static_cast<WORD *>(buffer) = g_disk->sector_size;
        return RES_OK;
    }
    if (command == GET_SECTOR_COUNT) {
        ++g_disk->capacity_queries;
        *static_cast<LBA_t *>(buffer) = g_disk->sector_count;
        return g_disk->capacity_result;
    }
    if (!g_disk->read_only) {
        if (command == CTRL_SYNC) {
            ++g_disk->ctrl_syncs;
            if (g_disk->fail_ctrl_sync_once) {
                g_disk->fail_ctrl_sync_once = false;
                return RES_ERROR;
            }
            return RES_OK;
        }
        if (command == GET_BLOCK_SIZE) {
            *static_cast<DWORD *>(buffer) = 1;
            return RES_OK;
        }
    }
    return RES_PARERR;
}

inline const ff_diskio_impl_t g_disk_callbacks = {
    disk_ready, disk_ready, read_disk, write_disk, control_disk
};

} // namespace fatfs_test
