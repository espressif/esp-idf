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

#include "ff.h"
#include "diskio_impl.h"
#include "synthetic_disk.hpp"

namespace {

class SyncRetryFixture {
public:
    SyncRetryFixture()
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
        memcpy(file_path + 3, "log.bin", 8);

#if FF_USE_DYN_BUFFER
        fs.win = win;
#endif
        MKFS_PARM opt = { FM_FAT32 | FM_SFD, 2, 0, 0, 512 };
        std::vector<BYTE> work(4096);
        REQUIRE(f_mkfs(mount_path, &opt, work.data(), static_cast<UINT>(work.size())) == FR_OK);
        REQUIRE(f_mount(&fs, mount_path, 1) == FR_OK);
    }

    ~SyncRetryFixture()
    {
        f_mount(nullptr, mount_path, 0);
        VolToPart[drive] = {drive, 0};
        ff_diskio_unregister(drive);
        fatfs_test::g_disk = nullptr;
    }

    void write_initial_and_append(FIL &fp)
    {
#if FF_USE_DYN_BUFFER && !FF_FS_TINY
        fp.buf = file_buf;
#endif
        std::vector<BYTE> chunk(32768, 0xAA);
        UINT bw = 0;
        REQUIRE(f_open(&fp, file_path, FA_CREATE_ALWAYS | FA_WRITE | FA_READ) == FR_OK);
        REQUIRE(f_write(&fp, chunk.data(), static_cast<UINT>(chunk.size()), &bw) == FR_OK);
        REQUIRE(bw == chunk.size());
        REQUIRE(f_sync(&fp) == FR_OK);

        std::fill(chunk.begin(), chunk.end(), 0xBB);
        REQUIRE(f_write(&fp, chunk.data(), static_cast<UINT>(chunk.size()), &bw) == FR_OK);
        REQUIRE(bw == chunk.size());
    }

    void verify_persisted_file(uint32_t expected_size)
    {
        /* Unmount without syncing to simulate power loss, then remount fresh. */
        f_mount(nullptr, mount_path, 0);

        FATFS fs_check = {};
#if FF_USE_DYN_BUFFER
        BYTE win_check[FF_MAX_SS] = {};
        fs_check.win = win_check;
#endif
        REQUIRE(f_mount(&fs_check, mount_path, 1) == FR_OK);

        FILINFO fno = {};
        REQUIRE(f_stat(file_path, &fno) == FR_OK);
        CHECK(fno.fsize == expected_size);

        FIL fp_check = {};
#if FF_USE_DYN_BUFFER && !FF_FS_TINY
        BYTE file_buf_check[FF_MAX_SS] = {};
        fp_check.buf = file_buf_check;
#endif
        REQUIRE(f_open(&fp_check, file_path, FA_READ) == FR_OK);
        std::vector<BYTE> buf(expected_size);
        UINT br = 0;
        REQUIRE(f_read(&fp_check, buf.data(), expected_size, &br) == FR_OK);
        REQUIRE(br == expected_size);
        REQUIRE(f_close(&fp_check) == FR_OK);
        f_mount(nullptr, mount_path, 0);

        bool content_ok = true;
        for (uint32_t i = 0; i < 32768 && content_ok; ++i) {
            if (buf[i] != 0xAA) {
                content_ok = false;
            }
        }
        for (uint32_t i = 32768; i < expected_size && content_ok; ++i) {
            if (buf[i] != 0xBB) {
                content_ok = false;
            }
        }
        CHECK(content_ok);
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

TEST_CASE("f_sync retries after directory sector write failure", "[fatfs][sync]")
{
    SyncRetryFixture fix;
    FIL fp = {};
    fix.write_initial_and_append(fp);

    fix.disk.writes = 0;
    fix.disk.fail_write_lba = static_cast<uint32_t>(fp.dir_sect);
    REQUIRE(f_sync(&fp) == FR_DISK_ERR);

    /* Retry with no intervening write must flush the pending directory update. */
    fix.disk.writes = 0;
    REQUIRE(f_sync(&fp) == FR_OK);
    CHECK(fix.disk.writes > 0);

    /* Once sync succeeds, FA_MODIFIED is cleared so another f_sync is a no-op. */
    fix.disk.writes = 0;
    REQUIRE(f_sync(&fp) == FR_OK);
    CHECK(fix.disk.writes == 0);

    fix.verify_persisted_file(65536);
}

TEST_CASE("f_close flushes directory entry after a failed f_sync", "[fatfs][sync]")
{
    SyncRetryFixture fix;
    FIL fp = {};
    fix.write_initial_and_append(fp);

    fix.disk.writes = 0;
    fix.disk.fail_write_lba = static_cast<uint32_t>(fp.dir_sect);
    REQUIRE(f_sync(&fp) == FR_DISK_ERR);

    fix.disk.writes = 0;
    REQUIRE(f_close(&fp) == FR_OK);
    CHECK(fix.disk.writes > 0);

    fix.verify_persisted_file(65536);
}

TEST_CASE("f_sync retries CTRL_SYNC after a failed device flush", "[fatfs][sync]")
{
    SyncRetryFixture fix;
    FIL fp = {};
    fix.write_initial_and_append(fp);

    fix.disk.ctrl_syncs = 0;
    fix.disk.fail_ctrl_sync_once = true;
    REQUIRE(f_sync(&fp) == FR_DISK_ERR);

    fix.disk.ctrl_syncs = 0;
    REQUIRE(f_sync(&fp) == FR_OK);
    CHECK(fix.disk.ctrl_syncs > 0);

    fix.verify_persisted_file(65536);
}
