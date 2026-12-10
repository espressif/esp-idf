/*
 * SPDX-FileCopyrightText: 2026 Spike (looxonline)
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * SPDX-FileContributor: 2026 Espressif Systems (Shanghai) CO LTD
 */
#include <cstring>
#include <map>
#include <vector>

#include "catch2/catch_test_macros.hpp"
#include "catch2/generators/catch_generators.hpp"

#include "ff.h"
#include "diskio_impl.h"
#include "synthetic_disk.hpp"

namespace {

using TestDisk = fatfs_test::SyntheticDisk;

/**
 * @brief Store a 16-bit little-endian field in fixture metadata.
 * @param sector Destination sector, with at least offset + 2 bytes.
 * @param offset Byte offset of the field.
 * @param value Field value.
 */
static void put16(std::vector<BYTE> &sector, unsigned offset, uint16_t value)
{
    sector[offset] = value;
    sector[offset + 1] = value >> 8;
}

/**
 * @brief Store a 32-bit little-endian field in fixture metadata.
 * @param sector Destination sector, with at least offset + 4 bytes.
 * @param offset Byte offset of the field.
 * @param value Field value.
 */
static void put32(std::vector<BYTE> &sector, unsigned offset, uint32_t value)
{
    put16(sector, offset, value);
    put16(sector, offset + 2, value >> 16);
}

/** @brief Own disk registration and mount cleanup for one sequential Catch2 fixture. */
class PartitionTest {
public:
    /**
     * @brief Register a synthetic disk with automatic partition selection.
     * @param reserve Reserve drive zero first to exercise allocation alongside another volume.
     */
    explicit PartitionTest(bool reserve = false) : reserve_first(reserve)
    {
        REQUIRE(fatfs_test::g_disk == nullptr);
        fatfs_test::g_disk = &disk;
        if (reserve_first) {
            BYTE first;
            REQUIRE(ff_diskio_get_drive(&first) == ESP_OK);
            REQUIRE(first == 0);
            ff_diskio_register(0, &fatfs_test::g_disk_callbacks);
        }
        REQUIRE(ff_diskio_get_drive(&drive) == ESP_OK);
        ff_diskio_register(drive, &fatfs_test::g_disk_callbacks);
        VolToPart[drive] = {drive, 0};
        path[0] = '0' + drive;
        path[1] = ':';
        path[2] = '/';
#if FF_USE_DYN_BUFFER
        fs.win = win;
#endif
    }

    /** @brief Unmount, reset the mapping, release drive slots, and verify no writes occurred. */
    ~PartitionTest()
    {
        f_mount(nullptr, path, 0);
        VolToPart[drive] = {drive, 0};
        ff_diskio_unregister(drive);
        if (reserve_first) {
            ff_diskio_unregister(0);
        }
        CHECK(disk.writes == 0);
        fatfs_test::g_disk = nullptr;
    }

    /**
     * @brief Write an MBR entry, allowing deliberately malformed fields for negative tests.
     * @param index Zero-based primary partition index, from 0 through 3.
     * @param type Partition type byte.
     * @param start First logical sector address.
     * @param count Partition length in logical sectors.
     * @param boot Boot indicator byte.
     */
    void partition(unsigned index, BYTE type, uint32_t start, uint32_t count, BYTE boot = 0)
    {
        auto &mbr = disk.sector(0);
        unsigned offset = 446 + index * 16;
        memset(mbr.data() + offset, 0, 16);
        mbr[offset] = boot;
        mbr[offset + 4] = type;
        put32(mbr, offset + 8, start);
        put32(mbr, offset + 12, count);
        put16(mbr, 510, 0xaa55);
    }

    /**
     * @brief Create minimal FAT metadata and one small text file without formatting or disk writes.
     *
     * Uses two FAT copies and one sector per cluster. The supplied volume size must
     * fit the selected FAT type; only sectors needed for mounting and reading are stored.
     * @param start Volume boot sector address.
     * @param count Total sectors in the volume, including metadata.
     * @param fat_bits FAT entry width: 12, 16, or 32.
     * @param name Eleven-byte, space-padded short filename for the root directory entry.
     * @return Logical sector address of the root directory.
     */
    uint32_t volume(uint32_t start, uint32_t count, unsigned fat_bits = 32, const char *name = "FOUND   TXT")
    {
        const unsigned size = disk.sector_size;
        const unsigned reserved = fat_bits == 32 ? 32 : 1;
        const unsigned root_sectors = fat_bits == 32 ? 0 : (512 * 32) / size;
        const unsigned fat_sectors = fat_bits == 32 ? (count - reserved + 2 + size / 4 + 1) / (size / 4 + 2)
                                     : ((count + 2) * fat_bits / 8 + size - 1) / size;
        const uint32_t root = start + reserved + 2 * fat_sectors;
        const uint32_t data = root + root_sectors;
        const uint32_t file_sector = fat_bits == 32 ? data + 1 : data;
        auto &boot = disk.sector(start);
        boot[0] = 0xeb;
        boot[1] = 0x58;
        boot[2] = 0x90;
        put16(boot, 11, size);
        boot[13] = 1;
        put16(boot, 14, reserved);
        boot[16] = 2;
        boot[21] = 0xf8;
        put32(boot, 28, start);
        put16(boot, 510, 0xaa55);
        if (fat_bits == 32) {
            put32(boot, 32, count);
            put32(boot, 36, fat_sectors);
            put32(boot, 44, 2);
            put16(boot, 48, 1);
            memcpy(boot.data() + 82, "FAT32   ", 8);
        } else {
            put16(boot, 17, 512);
            put16(boot, 19, count);
            put16(boot, 22, fat_sectors);
        }
        for (unsigned copy = 0; copy < 2; ++copy) {
            auto &fat = disk.sector(start + reserved + copy * fat_sectors);
            memset(fat.data(), 0xff, 16);
            fat[0] = 0xf8;
        }
        auto &dir = disk.sector(root);
        memcpy(dir.data(), name, 11);
        dir[11] = AM_ARC;
        put16(dir, 26, fat_bits == 32 ? 3 : 2);
        constexpr char text[] = "Lorem ipsum\n";
        put32(dir, 28, sizeof(text) - 1);
        memcpy(disk.sector(file_sector).data(), text, sizeof(text) - 1);
        return root;
    }

    /** @brief Verify the root contains only FOUND.TXT and read its expected complete contents. */
    void read_file()
    {
        FF_DIR dir = {};
        FILINFO info = {};
        REQUIRE(f_opendir(&dir, path) == FR_OK);
        REQUIRE(f_readdir(&dir, &info) == FR_OK);
        CHECK(strcmp(info.fname, "FOUND.TXT") == 0);
        REQUIRE(f_readdir(&dir, &info) == FR_OK);
        CHECK(info.fname[0] == '\0');
        REQUIRE(f_closedir(&dir) == FR_OK);
        char filename[] = "0:/FOUND.TXT";
        filename[0] = path[0];
        FIL file = {};
#if !FF_FS_TINY && FF_USE_DYN_BUFFER
        BYTE file_buf[FF_MAX_SS];
        file.buf = file_buf;
#endif
        REQUIRE(f_open(&file, filename, FA_READ) == FR_OK);
        char buffer[32] = {};
        UINT received;
        REQUIRE(f_read(&file, buffer, sizeof(buffer), &received) == FR_OK);
        CHECK(received == strlen("Lorem ipsum\n"));
        CHECK(strcmp(buffer, "Lorem ipsum\n") == 0);
        REQUIRE(f_close(&file) == FR_OK);
    }

    TestDisk disk;                     /**< Synthetic media owned by this fixture. */
    FATFS fs = {};                     /**< Filesystem object retained until unmount. */
#if FF_USE_DYN_BUFFER
    BYTE win[FF_MAX_SS];               /**< Sector window used when FatFs buffers are dynamic. */
#endif
    BYTE drive = FF_DRV_NOT_USED;       /**< Physical and logical drive allocated to this fixture. */
    char path[4] = {};                 /**< Null-terminated root path, such as 0:/. */
    bool reserve_first;                /**< Whether drive zero must also be released. */
};

} // namespace

TEST_CASE("FAT partition table takes precedence over a stale sector-zero VBR", "[fatfs][partition]")
{
    const unsigned sector_size = GENERATE(512, 4096);
    const bool reserve_first = GENERATE(false, true);
    PartitionTest test(reserve_first);
    test.disk.sector_size = sector_size;
    const uint32_t stale_root = test.volume(0, test.disk.sector_count, 32, "STALE   TXT");
    const uint32_t root = test.volume(32, test.disk.sector_count - 32);
    test.partition(0, 0x0c, 32, test.disk.sector_count - 32);
    REQUIRE(f_mount(&test.fs, test.path, 1) == FR_OK);
    CHECK(test.fs.volbase == 32);
    CHECK(test.fs.database == root);
    test.read_file();
    CHECK(test.disk.reads[stale_root] == 0);
    CHECK(test.disk.capacity_queries == 1);

    // Reinsertion of an unpartitioned volume on the same logical drive.
    REQUIRE(f_mount(nullptr, test.path, 0) == FR_OK);
    test.disk.sectors.clear();
    test.volume(0, test.disk.sector_count);
    REQUIRE(f_mount(&test.fs, test.path, 1) == FR_OK);
    CHECK(test.fs.volbase == 0);
    test.read_file();
    CHECK(VolToPart[test.drive].pt == 0);
}

TEST_CASE("Ordinary partitioned and whole-device FAT volumes still mount", "[fatfs][partition]")
{
    const unsigned fat_bits = GENERATE(12, 16, 32);
    const bool partitioned = GENERATE(false, true);
    PartitionTest test;
    const uint32_t count = fat_bits == 12 ? 3072 : fat_bits == 16 ? 32768 : 131040;
    const uint32_t start = partitioned ? 32 : 0;
    test.volume(start, count, fat_bits);
    if (partitioned) {
        test.partition(0, fat_bits == 12 ? 0x01 : fat_bits == 16 ? 0x06 : 0x0c, start, count, 0x80);
    } else {
        // Real FAT boot code is allowed in the bytes occupied by an MBR table.
        memset(test.disk.sector(0).data() + 446, 0xa5, 64);
    }
    REQUIRE(f_mount(&test.fs, test.path, 1) == FR_OK);
    CHECK(test.fs.volbase == start);
    test.read_file();
    CHECK(test.disk.capacity_queries == 0);
}

TEST_CASE("Only a coherent in-bounds MBR overrides a whole-device FAT VBR", "[fatfs][partition]")
{
    PartitionTest test;
    test.volume(0, test.disk.sector_count);
    test.partition(0, 0x0c, 32, 65536);
    SECTION("Invalid boot indicator") {
        test.disk.sector(0)[446] = 0x01;
    }
    SECTION("Zero start") {
        test.partition(0, 0x0c, 0, 65536);
    }
    SECTION("Zero size") {
        test.partition(0, 0x0c, 32, 0);
    }
    SECTION("Empty entry with nonzero size") {
        test.partition(0, 0, 32, 65536);
    }
    SECTION("Overlapping entries") {
        test.partition(1, 0x83, 1024, 2048);
    }
    SECTION("Wrapped last LBA") {
        test.partition(0, 0x0c, 0xfffffff0, 64);
    }
    SECTION("One sector beyond the device") {
        test.partition(0, 0x0c, 32, test.disk.sector_count - 31);
    }
    SECTION("Device capacity is unknown") {
        test.disk.capacity_result = RES_ERROR;
    }
    REQUIRE(f_mount(&test.fs, test.path, 1) == FR_OK);
    CHECK(test.fs.volbase == 0);
    test.read_file();
}

TEST_CASE("Stale VBR is not a fallback after identifying a valid MBR", "[fatfs][partition]")
{
    PartitionTest test;
    test.volume(0, test.disk.sector_count, 32, "STALE   TXT");
    test.volume(32, test.disk.sector_count - 32);
    test.partition(0, 0x0c, 32, test.disk.sector_count - 32);
    FRESULT expected = FR_DISK_ERR;
    SECTION("Sector zero read fails") {
        test.disk.failed_read = 0;
    }
    SECTION("Partition boot sector read fails") {
        test.disk.failed_read = 32;
    }
    SECTION("Partition has no filesystem") {
        test.disk.sector(32).assign(test.disk.sector_size, 0);
        expected = FR_NO_FILESYSTEM;
    }
    REQUIRE(f_mount(&test.fs, test.path, 1) == expected);
    CHECK(test.fs.fs_type == 0);

    // A failed mount must not prevent the same media from being mounted again.
    REQUIRE(f_mount(nullptr, test.path, 0) == FR_OK);
    test.disk.failed_read = UINT32_MAX;
    test.disk.capacity_result = RES_OK;
    test.volume(32, test.disk.sector_count - 32);
    REQUIRE(f_mount(&test.fs, test.path, 1) == FR_OK);
    CHECK(test.fs.volbase == 32);
    test.read_file();
}

TEST_CASE("Disk error on a partition stops the automatic search", "[fatfs][partition]")
{
    PartitionTest test;
    test.disk.sector_count = 262144;
    test.partition(0, 0x0c, 32, 100000);
    test.partition(1, 0x0c, 130000, 100000);
    test.volume(32, 100000);
    test.volume(130000, 100000);
    test.disk.failed_read = 32;
    REQUIRE(f_mount(&test.fs, test.path, 1) == FR_DISK_ERR);
    CHECK(test.disk.reads[130000] == 0); // The second partition must not be probed.
}

TEST_CASE("Automatic and explicit selection across multiple primary partitions", "[fatfs][partition]")
{
    const bool explicit_partition = GENERATE(false, true);
    PartitionTest test;
    test.disk.sector_count = 262144;
    test.volume(0, test.disk.sector_count, 32, "STALE   TXT");
    test.partition(0, 0x83, 32, 16384); // No FAT filesystem in the first partition.
    test.partition(1, 0x0c, 20000, 100000, 0x80);
    test.partition(2, 0x0c, 130000, 100000);
    test.volume(20000, 100000);
    test.volume(130000, 100000);
    if (explicit_partition) {
        VolToPart[test.drive].pt = 3;
    }
    REQUIRE(f_mount(&test.fs, test.path, 1) == FR_OK);
    CHECK(test.fs.volbase == (explicit_partition ? 130000 : 20000));
    test.read_file();
}
