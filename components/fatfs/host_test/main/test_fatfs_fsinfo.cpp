/*
 * SPDX-FileCopyrightText: 2026 Yu Jiacheng
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "catch2/catch_test_macros.hpp"

#include "synthetic_disk.hpp"

namespace {

class FsInfoRetryFixture {
public:
    FsInfoRetryFixture()
    {
        REQUIRE(fatfs_test::g_disk == nullptr);
        disk.read_only = false;
        fatfs_test::g_disk = &disk;
        REQUIRE(ff_diskio_get_drive(&drive) == ESP_OK);
        ff_diskio_register(drive, &fatfs_test::g_disk_callbacks);
        VolToPart[drive] = {drive, 0};
        mount_path[0] = static_cast<char>('0' + drive);
        mount_path[1] = ':';
        mount_path[2] = '\0';
        file_path[0] = static_cast<char>('0' + drive);
        file_path[1] = ':';
        file_path[2] = '/';
        memcpy(file_path + 3, "fsi.bin", 8);

#if FF_USE_DYN_BUFFER
        fs.win = win;
#endif
        MKFS_PARM opt = { FM_FAT32 | FM_SFD, 2, 0, 0, 512 };
        std::vector<BYTE> work(4096);
        REQUIRE(f_mkfs(mount_path, &opt, work.data(), static_cast<UINT>(work.size())) == FR_OK);
        REQUIRE(f_mount(&fs, mount_path, 1) == FR_OK);
    }

    ~FsInfoRetryFixture()
    {
        f_mount(nullptr, mount_path, 0);
        VolToPart[drive] = {drive, 0};
        ff_diskio_unregister(drive);
        fatfs_test::g_disk = nullptr;
    }

    fatfs_test::SyntheticDisk disk;
    FATFS fs = {};
#if FF_USE_DYN_BUFFER
    BYTE win[FF_MAX_SS] = {};
#if !FF_FS_TINY
    BYTE file_buf[FF_MAX_SS] = {};
#endif
#endif
    BYTE drive = 0;
    char mount_path[3] = {};
    char file_path[16] = {};
};

} // namespace

TEST_CASE("sync_fs retries FSINFO write after transient write failure", "[fatfs][fsinfo]")
{
    FsInfoRetryFixture fix;
    FIL fp = {};
#if FF_USE_DYN_BUFFER && !FF_FS_TINY
    fp.buf = fix.file_buf;
#endif
    REQUIRE(f_open(&fp, fix.file_path, FA_CREATE_ALWAYS | FA_WRITE | FA_READ) == FR_OK);

    /* Allocate 32 KB (64 clusters of 512 B) and sync cleanly first. */
    std::vector<BYTE> chunk(32768, 0x11);
    UINT bw = 0;
    REQUIRE(f_write(&fp, chunk.data(), static_cast<UINT>(chunk.size()), &bw) == FR_OK);
    REQUIRE(bw == chunk.size());
    REQUIRE(f_sync(&fp) == FR_OK);

    const uint32_t fsinfo_lba = static_cast<uint32_t>(fix.fs.volbase + 1);

    /* Allocate another 32 KB, but fail the FSINFO sector write during f_sync(). */
    std::fill(chunk.begin(), chunk.end(), 0x22);
    REQUIRE(f_write(&fp, chunk.data(), static_cast<UINT>(chunk.size()), &bw) == FR_OK);
    REQUIRE(bw == chunk.size());

    fix.disk.sector_writes[fsinfo_lba] = 0;
    fix.disk.fail_write_lba = fsinfo_lba;
    REQUIRE(f_sync(&fp) == FR_OK);
    CHECK(fix.disk.sector_writes[fsinfo_lba] == 1);
    CHECK(fix.fs.fsi_flag == 1);

    const DWORD expected_free = fix.fs.free_clst;

    /* Overwrite 4 bytes in place (no new cluster allocation) and sync again.
     * Because fsi_flag stayed set, sync_fs() must retry writing FSINFO. */
    REQUIRE(f_lseek(&fp, 0) == FR_OK);
    BYTE patch[4] = { 0x33, 0x33, 0x33, 0x33 };
    fix.disk.sector_writes[fsinfo_lba] = 0;
    REQUIRE(f_write(&fp, patch, sizeof(patch), &bw) == FR_OK);
    REQUIRE(bw == sizeof(patch));
    REQUIRE(f_sync(&fp) == FR_OK);
    CHECK(fix.disk.sector_writes[fsinfo_lba] == 1);
    CHECK(fix.fs.fsi_flag == 0);

    /* Another in-place write + sync must NOT rewrite FSINFO now that fsi_flag is 0. */
    REQUIRE(f_lseek(&fp, 0) == FR_OK);
    fix.disk.sector_writes[fsinfo_lba] = 0;
    REQUIRE(f_write(&fp, patch, sizeof(patch), &bw) == FR_OK);
    REQUIRE(f_sync(&fp) == FR_OK);
    CHECK(fix.disk.sector_writes[fsinfo_lba] == 0);

    REQUIRE(f_close(&fp) == FR_OK);

    /* Remount fresh and verify FSINFO persisted the updated free-cluster count. */
    f_mount(nullptr, fix.mount_path, 0);
    FATFS fs_check = {};
#if FF_USE_DYN_BUFFER
    BYTE win_check[FF_MAX_SS] = {};
    fs_check.win = win_check;
#endif
    REQUIRE(f_mount(&fs_check, fix.mount_path, 1) == FR_OK);
    CHECK(fs_check.free_clst == expected_free);
    f_mount(nullptr, fix.mount_path, 0);
}
