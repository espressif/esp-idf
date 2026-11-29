/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>

#include "ff.h"
#include "diskio_impl.h"
#include "diskio_bdl.h"
#include "esp_blockdev.h"
#include "esp_blockdev/memory.h"
#include "esp_vfs_fat.h"
#include "esp_vfs.h"

#include "esp_partition.h"
#include "wear_levelling.h"
#include "diskio_wl.h"

#include <catch2/catch_test_macros.hpp>

/* ===================================================================== */
/* Test 1: FatFS directly on memory BDL (no wear-levelling)              */
/* ===================================================================== */

TEST_CASE("BDL: Create volume on memory BDL, write and read back data", "[fatfs][bdl]")
{
    static uint8_t backing[256 * 1024];
    memset(backing, 0xFF, sizeof(backing));

    const esp_blockdev_geometry_t geometry = {
        .disk_size = sizeof(backing),
        .read_size  = 1,
        .write_size = 1,
        .erase_size = 4096,
        .recommended_write_size = 0,
        .recommended_read_size  = 0,
        .recommended_erase_size = 0,
    };

    esp_blockdev_handle_t mem_dev = NULL;
    REQUIRE(esp_blockdev_memory_get_from_buffer(backing, sizeof(backing),
                                                &geometry, false, &mem_dev) == ESP_OK);

    BYTE pdrv;
    REQUIRE(ff_diskio_get_drive(&pdrv) == ESP_OK);
    REQUIRE(ff_diskio_register_bdl(pdrv, mem_dev) == ESP_OK);

    char drv[3] = {(char)('0' + pdrv), ':', 0};
    LBA_t part_list[] = {100, 0, 0, 0};
    BYTE work_area[FF_MAX_SS];

    REQUIRE(f_fdisk(pdrv, part_list, work_area) == FR_OK);
    const MKFS_PARM opt = {(BYTE)(FM_ANY | FM_SFD), 0, 0, 128, 0};
    REQUIRE(f_mkfs(drv, &opt, work_area, sizeof(work_area)) == FR_OK);

    FATFS fs = {};
#if FF_USE_DYN_BUFFER
    static BYTE win[FF_MAX_SS];
    fs.win = win;
#endif
    REQUIRE(f_mount(&fs, drv, 1) == FR_OK);

    FIL file = {};
#if !FF_FS_TINY && FF_USE_DYN_BUFFER
    static BYTE file_buf[FF_MAX_SS];
    file.buf = file_buf;
#endif
    UINT bw;
    REQUIRE(f_open(&file, "test.txt", FA_OPEN_ALWAYS | FA_READ | FA_WRITE) == FR_OK);

    uint32_t data_size = 1000;
    char *data = (char *)malloc(data_size);
    char *read_buf = (char *)malloc(data_size);
    for (uint32_t i = 0; i < data_size; i += sizeof(i)) {
        *((uint32_t *)(data + i)) = i;
    }

    REQUIRE(f_write(&file, data, data_size, &bw) == FR_OK);
    REQUIRE(bw == data_size);

    REQUIRE(f_lseek(&file, 0) == FR_OK);
    REQUIRE(f_read(&file, read_buf, data_size, &bw) == FR_OK);
    REQUIRE(bw == data_size);
    REQUIRE(memcmp(data, read_buf, data_size) == 0);

    REQUIRE(f_close(&file) == FR_OK);
    REQUIRE(f_mount(0, drv, 0) == FR_OK);

    free(read_buf);
    free(data);
    ff_diskio_unregister(pdrv);
    ff_diskio_clear_pdrv_bdl(mem_dev);
    mem_dev->ops->release(mem_dev);
}

/* ===================================================================== */
/* Test 2: FatFS BDL diskio driver registration and geometry             */
/* ===================================================================== */

TEST_CASE("BDL: Geometry is correctly reported via ioctl", "[fatfs][bdl]")
{
    static uint8_t backing[128 * 1024];
    memset(backing, 0xFF, sizeof(backing));

    const esp_blockdev_geometry_t geometry = {
        .disk_size = sizeof(backing),
        .read_size  = 1,
        .write_size = 1,
        .erase_size = 512,
        .recommended_write_size = 0,
        .recommended_read_size  = 0,
        .recommended_erase_size = 0,
    };

    esp_blockdev_handle_t mem_dev = NULL;
    REQUIRE(esp_blockdev_memory_get_from_buffer(backing, sizeof(backing),
                                                &geometry, false, &mem_dev) == ESP_OK);

    BYTE pdrv;
    REQUIRE(ff_diskio_get_drive(&pdrv) == ESP_OK);
    REQUIRE(ff_diskio_register_bdl(pdrv, mem_dev) == ESP_OK);

    WORD sec_size = 0;
    REQUIRE(ff_disk_ioctl(pdrv, GET_SECTOR_SIZE, &sec_size) == RES_OK);
    REQUIRE(sec_size == 512);

    DWORD sec_count = 0;
    REQUIRE(ff_disk_ioctl(pdrv, GET_SECTOR_COUNT, &sec_count) == RES_OK);
    REQUIRE(sec_count == sizeof(backing) / 512);

    REQUIRE(ff_disk_ioctl(pdrv, CTRL_SYNC, NULL) == RES_OK);

    ff_diskio_unregister(pdrv);
    ff_diskio_clear_pdrv_bdl(mem_dev);
    mem_dev->ops->release(mem_dev);
}

/* ===================================================================== */
/* Test 3: FatFS BDL pdrv lookup functions                               */
/* ===================================================================== */

TEST_CASE("BDL: pdrv lookup and clear", "[fatfs][bdl]")
{
    static uint8_t backing[64 * 1024];
    memset(backing, 0xFF, sizeof(backing));

    const esp_blockdev_geometry_t geometry = {
        .disk_size = sizeof(backing),
        .read_size  = 1,
        .write_size = 1,
        .erase_size = 4096,
        .recommended_write_size = 0,
        .recommended_read_size  = 0,
        .recommended_erase_size = 0,
    };

    esp_blockdev_handle_t mem_dev = NULL;
    REQUIRE(esp_blockdev_memory_get_from_buffer(backing, sizeof(backing),
                                                &geometry, false, &mem_dev) == ESP_OK);

    REQUIRE(ff_diskio_get_pdrv_bdl(mem_dev) == 0xff);

    BYTE pdrv;
    REQUIRE(ff_diskio_get_drive(&pdrv) == ESP_OK);
    REQUIRE(ff_diskio_register_bdl(pdrv, mem_dev) == ESP_OK);

    REQUIRE(ff_diskio_get_pdrv_bdl(mem_dev) == pdrv);

    ff_diskio_clear_pdrv_bdl(mem_dev);
    REQUIRE(ff_diskio_get_pdrv_bdl(mem_dev) == 0xff);

    ff_diskio_unregister(pdrv);
    mem_dev->ops->release(mem_dev);
}

/* ===================================================================== */
/* Test 4: FatFS BDL VFS mount/unmount via esp_vfs_fat_bdl_mount()       */
/* ===================================================================== */

TEST_CASE("BDL VFS: mount, write and read via POSIX API", "[fatfs][bdl][vfs]")
{
    static uint8_t backing[256 * 1024];
    memset(backing, 0xFF, sizeof(backing));

    const esp_blockdev_geometry_t geometry = {
        .disk_size = sizeof(backing),
        .read_size  = 1,
        .write_size = 1,
        .erase_size = 4096,
        .recommended_write_size = 0,
        .recommended_read_size  = 0,
        .recommended_erase_size = 0,
    };

    esp_blockdev_handle_t mem_dev = NULL;
    REQUIRE(esp_blockdev_memory_get_from_buffer(backing, sizeof(backing),
                                                &geometry, false, &mem_dev) == ESP_OK);

    esp_vfs_fat_mount_config_t mount_config = VFS_FAT_MOUNT_DEFAULT_CONFIG();
    mount_config.format_if_mount_failed = true;
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", mem_dev, &mount_config) == ESP_OK);

    const char *test_str = "BDL FatFS test data!\n";
    const char *filename = "/bdl/hello.txt";

    int fd = open(filename, O_CREAT | O_RDWR, 0777);
    REQUIRE(fd != -1);
    ssize_t sz = write(fd, test_str, strlen(test_str));
    REQUIRE(sz == (ssize_t)strlen(test_str));
    REQUIRE(0 == close(fd));

    fd = open(filename, O_RDONLY);
    REQUIRE(fd != -1);
    char buf[64] = {};
    sz = read(fd, buf, sizeof(buf));
    REQUIRE(sz == (ssize_t)strlen(test_str));
    REQUIRE(0 == memcmp(buf, test_str, strlen(test_str)));
    REQUIRE(0 == close(fd));

    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", mem_dev) == ESP_OK);
    mem_dev->ops->release(mem_dev);
}

/* ===================================================================== */
/* Test 5: FatFS BDL on partition (via WL legacy path for reference)     */
/* Uses the classic WL path alongside BDL to show they coexist.          */
/* ===================================================================== */

TEST_CASE("BDL and legacy WL coexist on different drives", "[fatfs][bdl]")
{
    static uint8_t backing[256 * 1024];
    memset(backing, 0xFF, sizeof(backing));

    const esp_blockdev_geometry_t geometry = {
        .disk_size = sizeof(backing),
        .read_size  = 1,
        .write_size = 1,
        .erase_size = 4096,
        .recommended_write_size = 0,
        .recommended_read_size  = 0,
        .recommended_erase_size = 0,
    };

    esp_blockdev_handle_t mem_dev = NULL;
    REQUIRE(esp_blockdev_memory_get_from_buffer(backing, sizeof(backing),
                                                &geometry, false, &mem_dev) == ESP_OK);

    const esp_partition_t *partition = esp_partition_find_first(
            ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    REQUIRE(partition != NULL);

    wl_handle_t wl_handle;
    REQUIRE(wl_mount(partition, &wl_handle) == ESP_OK);

    BYTE pdrv_wl;
    REQUIRE(ff_diskio_get_drive(&pdrv_wl) == ESP_OK);
    REQUIRE(ff_diskio_register_wl_partition(pdrv_wl, wl_handle) == ESP_OK);

    BYTE pdrv_bdl;
    REQUIRE(ff_diskio_get_drive(&pdrv_bdl) == ESP_OK);
    REQUIRE(ff_diskio_register_bdl(pdrv_bdl, mem_dev) == ESP_OK);

    REQUIRE(pdrv_wl != pdrv_bdl);

    WORD sec_size_wl = 0;
    REQUIRE(ff_disk_ioctl(pdrv_wl, GET_SECTOR_SIZE, &sec_size_wl) == RES_OK);

    WORD sec_size_bdl = 0;
    REQUIRE(ff_disk_ioctl(pdrv_bdl, GET_SECTOR_SIZE, &sec_size_bdl) == RES_OK);
    REQUIRE(sec_size_bdl == 4096);

    ff_diskio_unregister(pdrv_bdl);
    ff_diskio_clear_pdrv_bdl(mem_dev);
    ff_diskio_unregister(pdrv_wl);
    ff_diskio_clear_pdrv_wl(wl_handle);
    REQUIRE(wl_unmount(wl_handle) == ESP_OK);
    mem_dev->ops->release(mem_dev);
}

/* ===================================================================== */
/* Test 6: esp_vfs_fat_bdl_mount() parameter and state checks            */
/* ===================================================================== */

static esp_blockdev_handle_t make_mem_dev(uint8_t *backing, size_t size, bool read_only)
{
    const esp_blockdev_geometry_t geometry = {
        .disk_size = size,
        .read_size  = 1,
        .write_size = 1,
        .erase_size = 4096,
        .recommended_write_size = 0,
        .recommended_read_size  = 0,
        .recommended_erase_size = 0,
    };

    esp_blockdev_handle_t dev = NULL;
    REQUIRE(esp_blockdev_memory_get_from_buffer(backing, size, &geometry, read_only, &dev) == ESP_OK);
    return dev;
}

TEST_CASE("BDL VFS: mount and unmount argument and state checks", "[fatfs][bdl][vfs]")
{
    static uint8_t backing[256 * 1024];
    memset(backing, 0xFF, sizeof(backing));
    esp_blockdev_handle_t mem_dev = make_mem_dev(backing, sizeof(backing), false);

    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = 5,
    };

    REQUIRE(esp_vfs_fat_bdl_mount(NULL, mem_dev, &mount_config) == ESP_ERR_INVALID_ARG);
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", ESP_BLOCKDEV_HANDLE_INVALID, &mount_config) == ESP_ERR_INVALID_ARG);
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", mem_dev, NULL) == ESP_ERR_INVALID_ARG);

    esp_vfs_fat_mount_config_t conflicting = mount_config;
    conflicting.read_only = true;
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", mem_dev, &conflicting) == ESP_ERR_INVALID_ARG);

    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", mem_dev) == ESP_ERR_INVALID_STATE);

    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", mem_dev, &mount_config) == ESP_OK);
    /* the same device cannot be mounted twice */
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl2", mem_dev, &mount_config) == ESP_ERR_INVALID_STATE);
    /* a path that was never mounted is refused */
    REQUIRE(esp_vfs_fat_bdl_unmount(NULL, mem_dev) == ESP_ERR_INVALID_ARG);
    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", ESP_BLOCKDEV_HANDLE_INVALID) == ESP_ERR_INVALID_ARG);
    REQUIRE(esp_vfs_fat_bdl_unmount("/other", mem_dev) == ESP_ERR_INVALID_STATE);
    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", mem_dev) == ESP_OK);

    /* unmount released everything, so the device can be mounted again */
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", mem_dev, &mount_config) == ESP_OK);
    esp_blockdev_t other_dev = {};
    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", &other_dev) == ESP_ERR_INVALID_STATE);
    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", mem_dev) == ESP_OK);

    mem_dev->ops->release(mem_dev);
}

/* ===================================================================== */
/* Test 7: a failed mount releases all resources it acquired             */
/* ===================================================================== */

TEST_CASE("BDL VFS: failed mount releases all resources", "[fatfs][bdl][vfs]")
{
    static uint8_t backing[256 * 1024];
    memset(backing, 0xFF, sizeof(backing));
    esp_blockdev_handle_t mem_dev = make_mem_dev(backing, sizeof(backing), false);

    /* a blank device without permission to format it cannot be mounted */
    esp_vfs_fat_mount_config_t no_format = {
        .format_if_mount_failed = false,
        .max_files = 5,
    };
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", mem_dev, &no_format) == ESP_FAIL);
    REQUIRE(ff_diskio_get_pdrv_bdl(mem_dev) == 0xff);

    /* the drive, the VFS path and the mount context are all free again */
    esp_vfs_fat_mount_config_t with_format = {
        .format_if_mount_failed = true,
        .max_files = 5,
    };
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", mem_dev, &with_format) == ESP_OK);

    int fd = open("/bdl/hello.txt", O_CREAT | O_RDWR, 0777);
    REQUIRE(fd != -1);
    REQUIRE(write(fd, "ok", 2) == 2);
    REQUIRE(0 == close(fd));

    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", mem_dev) == ESP_OK);
    mem_dev->ops->release(mem_dev);
}

/* ===================================================================== */
/* Test 8: a read-only BDL device is mounted read-only, never formatted  */
/* ===================================================================== */

TEST_CASE("BDL VFS: read-only device is mounted read-only", "[fatfs][bdl][vfs]")
{
    static uint8_t backing[256 * 1024];
    memset(backing, 0xFF, sizeof(backing));

    /* prepare a filesystem with one file through a writable device */
    esp_blockdev_handle_t rw_dev = make_mem_dev(backing, sizeof(backing), false);
    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = 5,
    };
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl", rw_dev, &mount_config) == ESP_OK);

    const char *test_str = "read-only data";
    int fd = open("/bdl/ro.txt", O_CREAT | O_RDWR, 0777);
    REQUIRE(fd != -1);
    REQUIRE(write(fd, test_str, strlen(test_str)) == (ssize_t)strlen(test_str));
    REQUIRE(0 == close(fd));
    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl", rw_dev) == ESP_OK);
    rw_dev->ops->release(rw_dev);

    /* mount the very same content through a read-only device;
       format_if_mount_failed must be ignored for such a device */
    esp_blockdev_handle_t ro_dev = make_mem_dev(backing, sizeof(backing), true);
    REQUIRE(esp_vfs_fat_bdl_mount("/bdl_ro", ro_dev, &mount_config) == ESP_OK);

    char buf[32] = {};
    fd = open("/bdl_ro/ro.txt", O_RDONLY);
    REQUIRE(fd != -1);
    REQUIRE(read(fd, buf, sizeof(buf) - 1) == (ssize_t)strlen(test_str));
    REQUIRE(0 == close(fd));
    REQUIRE(0 == strcmp(buf, test_str));

    /* writes are refused by the VFS read-only flag */
    REQUIRE(open("/bdl_ro/new.txt", O_CREAT | O_RDWR, 0777) == -1);

    REQUIRE(esp_vfs_fat_bdl_unmount("/bdl_ro", ro_dev) == ESP_OK);
    ro_dev->ops->release(ro_dev);
}
