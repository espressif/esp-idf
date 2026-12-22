/*
 * SPDX-FileCopyrightText: 2022-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "esp_log.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include <unity.h>
#include <spi_flash_mmap.h>
#include <esp_attr.h>
#include <esp_partition.h>
#include <esp_flash_encrypt.h>
#include "esp_flash.h"
#include "esp_private/spi_flash_os.h"

#include "test_utils.h"


static uint32_t buffer[1024];

/* read-only region used for mmap tests, initialised in setup_mmap_tests() */
static uint32_t start;
static uint32_t end;

static spi_flash_mmap_handle_t handle1, handle2, handle3;

static esp_err_t spi_flash_read_maybe_encrypted(size_t src_addr, void *des_addr, size_t size)
{
    if (!esp_flash_encryption_enabled()) {
        return esp_flash_read(NULL, des_addr, src_addr, size);
    } else {
        return esp_flash_read_encrypted(NULL, src_addr, des_addr, size);
    }
}

static esp_err_t spi_flash_write_maybe_encrypted(size_t des_addr, const void *src_addr, size_t size)
{
    if (!esp_flash_encryption_enabled()) {
        return esp_flash_write(NULL, src_addr, des_addr, size);
    } else {
        return esp_flash_write_encrypted(NULL, des_addr, src_addr, size);
    }
}

static void setup_mmap_tests(void)
{
    if (start == 0) {
        const esp_partition_t *part = get_test_data_partition();
        start = part->address;
        end = part->address + part->size;
        printf("Test data partition @ 0x%"PRIx32" - 0x%"PRIx32"\n", start, end);
    }
    TEST_ASSERT(end > start);
    TEST_ASSERT(end - start >= 512 * 1024);

    /* clean up any mmap handles left over from failed tests */
    if (handle1) {
        spi_flash_munmap(handle1);
        handle1 = 0;
    }
    if (handle2) {
        spi_flash_munmap(handle2);
        handle2 = 0;
    }
    if (handle3) {
        spi_flash_munmap(handle3);
        handle3 = 0;
    }

    /* prepare flash contents */
    srand(0);
    for (int block = start / 0x10000; block < end / 0x10000; ++block) {
        for (int sector = 0; sector < 16; ++sector) {
            uint32_t abs_sector = (block * 16) + sector;
            uint32_t sector_offs = abs_sector * SPI_FLASH_SEC_SIZE;
            bool sector_needs_write = false;

            TEST_ESP_OK( spi_flash_read_maybe_encrypted(sector_offs, buffer, sizeof(buffer)) );

            for (uint32_t word = 0; word < 1024; ++word) {
                uint32_t val = rand();
                if (block == start / 0x10000 && sector == 0 && word == 0) {
                    printf("setup_mmap_tests(): first prepped word: 0x%08"PRIx32" (flash holds 0x%08"PRIx32")\n", val, buffer[word]);
                }
                if (buffer[word] != val) {
                    buffer[word] = val;
                    sector_needs_write = true;
                }
            }
            /* Only rewrite the sector if it has changed */
            if (sector_needs_write) {
                TEST_ESP_OK( esp_flash_erase_region(NULL, (uint16_t) abs_sector * SPI_FLASH_SEC_SIZE, SPI_FLASH_SEC_SIZE) );
                TEST_ESP_OK( spi_flash_write_maybe_encrypted(sector_offs, (const uint8_t *) buffer, sizeof(buffer)) );
            }
        }
    }
}

TEST_CASE("Can get correct data in existing mapped region", "[spi_flash][mmap]")
{
    setup_mmap_tests();

    printf("Mapping %"PRIx32" (+%"PRIx32")\n", start, end - start);
    const void *ptr1;
    TEST_ESP_OK( spi_flash_mmap(start, end - start, SPI_FLASH_MMAP_DATA, &ptr1, &handle1) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle1, ptr1);

    /* Remap in the previously mapped region itself */
    uint32_t new_start = start + CONFIG_MMU_PAGE_SIZE;
    printf("Mapping %"PRIx32" (+%"PRIx32")\n", new_start, end - new_start);
    const void *ptr2;
    TEST_ESP_OK( spi_flash_mmap(new_start, end - new_start, SPI_FLASH_MMAP_DATA, &ptr2, &handle2) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle2, ptr2);

    const void *src1 = (void *) ((uint32_t) ptr1 + CONFIG_MMU_PAGE_SIZE);
    const void *src2 = ptr2;
    /* Memory contents should be identical - as the region is same */
    TEST_ASSERT_EQUAL(0, memcmp(src1, src2, end - new_start));

    spi_flash_munmap(handle1);
    handle1 = 0;
    spi_flash_munmap(handle2);
    handle2 = 0;
    TEST_ASSERT_EQUAL_PTR(NULL, spi_flash_phys2cache(start, SPI_FLASH_MMAP_DATA));
}

TEST_CASE("Can mmap into data address space", "[spi_flash][mmap]")
{
    esp_err_t ret = ESP_FAIL;
    setup_mmap_tests();

    printf("Mapping %"PRIx32" (+%"PRIx32")\n", start, end - start);
    const void *ptr1;
    TEST_ESP_OK( spi_flash_mmap(start, end - start, SPI_FLASH_MMAP_DATA, &ptr1, &handle1) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle1, ptr1);

    srand(0);
    const uint32_t *data = (const uint32_t *) ptr1;
    for (int block = 0; block < (end - start) / 0x10000; ++block) {
        printf("block %d\n", block);
        for (int sector = 0; sector < 16; ++sector) {
            printf("sector %d\n", sector);
            for (uint32_t word = 0; word < 1024; ++word) {
                TEST_ASSERT_EQUAL_HEX32(rand(), data[(block * 16 + sector) * 1024 + word]);
            }
        }
    }
    printf("Mapping %"PRIx32" (+%x)\n", start - 0x10000, 0x20000);
    const void *ptr2;
    TEST_ESP_OK( spi_flash_mmap(start - 0x10000, 0x20000, SPI_FLASH_MMAP_DATA, &ptr2, &handle2) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle2, ptr2);

    TEST_ASSERT_EQUAL_HEX32(start - 0x10000, spi_flash_cache2phys(ptr2));

    TEST_ASSERT_EQUAL_PTR(ptr2, spi_flash_phys2cache(start - 0x10000, SPI_FLASH_MMAP_DATA));

    printf("Mapping %"PRIx32" (+%x)\n", start, 0x10000);
    const void *ptr3;
    ret = spi_flash_mmap(start, 0x10000, SPI_FLASH_MMAP_DATA, &ptr3, &handle3);
    printf("ret: 0x%x\n", ret);
    TEST_ASSERT(ret == ESP_OK);
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle3, ptr3);

    TEST_ASSERT_EQUAL_HEX32(start, spi_flash_cache2phys(ptr3));
    TEST_ASSERT_EQUAL_PTR(ptr3, spi_flash_phys2cache(start, SPI_FLASH_MMAP_DATA));
    TEST_ASSERT_EQUAL_PTR((intptr_t)ptr3 + 0x4444, spi_flash_phys2cache(start + 0x4444, SPI_FLASH_MMAP_DATA));

    printf("Unmapping handle1\n");
    spi_flash_munmap(handle1);
    handle1 = 0;

    printf("Unmapping handle2\n");
    spi_flash_munmap(handle2);
    handle2 = 0;

    printf("Unmapping handle3\n");
    spi_flash_munmap(handle3);
    handle3 = 0;

    printf("start corresponding vaddr: 0x%x\n", (int)spi_flash_phys2cache(start, SPI_FLASH_MMAP_DATA));
    TEST_ASSERT_EQUAL_PTR(NULL, spi_flash_phys2cache(start, SPI_FLASH_MMAP_DATA));
}

#if !CONFIG_SPI_FLASH_ROM_IMPL //flash mmap API in ROM does not support mmap into instruction address
TEST_CASE("Can mmap into instruction address space", "[spi_flash][mmap]")
{
    setup_mmap_tests();

    printf("Mapping %"PRIx32" (+%"PRIx32")\n", start, end - start);
    spi_flash_mmap_handle_t handle1;
    const void *ptr1;
    TEST_ESP_OK( spi_flash_mmap(start, end - start, SPI_FLASH_MMAP_INST, &ptr1, &handle1) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle1, ptr1);

    srand(0);
    const uint32_t *data = (const uint32_t *) ptr1;
    for (int block = 0; block < (end - start) / 0x10000; ++block) {
        for (int sector = 0; sector < 16; ++sector) {
            for (uint32_t word = 0; word < 1024; ++word) {
                TEST_ASSERT_EQUAL_UINT32(rand(), data[(block * 16 + sector) * 1024 + word]);
            }
        }
    }
    printf("Mapping %"PRIx32" (+%x)\n", start - 0x10000, 0x20000);
    spi_flash_mmap_handle_t handle2;
    const void *ptr2;
    TEST_ESP_OK( spi_flash_mmap(start - 0x10000, 0x20000, SPI_FLASH_MMAP_INST, &ptr2, &handle2) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle2, ptr2);

    TEST_ASSERT_EQUAL_HEX32(start - 0x10000, spi_flash_cache2phys(ptr2));
    TEST_ASSERT_EQUAL_PTR(ptr2, spi_flash_phys2cache(start - 0x10000, SPI_FLASH_MMAP_INST));

    printf("Mapping %"PRIx32" (+%x)\n", start, 0x10000);
    spi_flash_mmap_handle_t handle3;
    const void *ptr3;
    TEST_ESP_OK( spi_flash_mmap(start, 0x10000, SPI_FLASH_MMAP_INST, &ptr3, &handle3) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle3, ptr3);

    TEST_ASSERT_EQUAL_HEX32(start, spi_flash_cache2phys(ptr3));
    TEST_ASSERT_EQUAL_PTR(ptr3, spi_flash_phys2cache(start, SPI_FLASH_MMAP_INST));

    printf("Unmapping handle1\n");
    spi_flash_munmap(handle1);

    printf("Unmapping handle2\n");
    spi_flash_munmap(handle2);

    printf("Unmapping handle3\n");
    spi_flash_munmap(handle3);
}
#endif // !CONFIG_SPI_FLASH_ROM_IMPL

TEST_CASE("Can mmap unordered pages into contiguous memory", "[spi_flash][mmap]")
{
    int nopages;
    int *pages;
    int startpage;

    setup_mmap_tests();
    nopages = (end - start) / SPI_FLASH_MMU_PAGE_SIZE;
    pages = alloca(sizeof(int) * nopages);

    startpage = start / SPI_FLASH_MMU_PAGE_SIZE;

    //make inverse mapping: virt 0 -> page (nopages-1), virt 1 -> page (nopages-2), ...
    for (int i = 0; i < nopages; i++) {
        pages[i] = startpage + (nopages - 1) - i;
        printf("Offset %x page %d\n", i * SPI_FLASH_MMU_PAGE_SIZE, pages[i]);
    }

    printf("Attempting mapping of unordered pages to contiguous memory area\n");

    spi_flash_mmap_handle_t handle1;
    const void *ptr1;
    TEST_ESP_OK( spi_flash_mmap_pages(pages, nopages, SPI_FLASH_MMAP_DATA, &ptr1, &handle1) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle1, ptr1);

#if (CONFIG_MMU_PAGE_SIZE == 0x10000)
    uint32_t words_per_sector = 1024;
#elif (CONFIG_MMU_PAGE_SIZE == 0x8000)
    uint32_t words_per_sector = 512;
#elif (CONFIG_MMU_PAGE_SIZE == 0x4000)
    uint32_t words_per_sector = 256;
#else
    uint32_t words_per_sector = 128;
#endif

    srand(0);
    const uint32_t *data = (const uint32_t *) ptr1;
    for (int block = 0; block < 1; ++block) {
        for (int sector = 0; sector < 16; ++sector) {
            for (uint32_t word = 0; word < words_per_sector; ++word) {
                TEST_ASSERT_EQUAL_UINT32(rand(), data[(((nopages - 1) - block) * 16 + sector) * words_per_sector + word]);
            }
        }
    }

    printf("Unmapping handle1\n");
    spi_flash_munmap(handle1);
}

TEST_CASE("flash_mmap invalidates just-written data", "[spi_flash][mmap]")
{
    const void *ptr1;

    const size_t test_size = 128;

    setup_mmap_tests();

    if (esp_flash_encryption_enabled()) {
        TEST_IGNORE_MESSAGE("flash encryption enabled, spi_flash_write_encrypted() test won't pass as-is");
    }

    TEST_ESP_OK( esp_flash_erase_region(NULL, start, SPI_FLASH_SEC_SIZE) );

    /* map erased test region to ptr1 */
    TEST_ESP_OK( spi_flash_mmap(start, test_size, SPI_FLASH_MMAP_DATA, &ptr1, &handle1) );
    printf("mmap_res ptr1: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle1, ptr1);

    /* verify it's all 0xFF */
    for (int i = 0; i < test_size; i++) {
        TEST_ASSERT_EQUAL_HEX(0xFF, ((uint8_t *)ptr1)[i]);
    }

    /* unmap the erased region */
    spi_flash_munmap(handle1);
    handle1 = 0;

    /* write flash region to 0xEE */
    uint8_t buf[test_size];
    memset(buf, 0xEE, test_size);
    TEST_ESP_OK( esp_flash_write(NULL, buf, start, test_size) );

    /* re-map the test region at ptr1.

       this is a fresh mmap call so should trigger a cache flush,
       ensuring we see the updated flash.
    */
    TEST_ESP_OK( spi_flash_mmap(start, test_size, SPI_FLASH_MMAP_DATA, &ptr1, &handle1) );
    printf("mmap_res ptr1 #2: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle1, ptr1);

    /* assert that ptr1 now maps to the new values on flash,
       ie contents of buf array.
    */
    TEST_ASSERT_EQUAL_HEX8_ARRAY(buf, ptr1, test_size);

    spi_flash_munmap(handle1);
    handle1 = 0;
}

TEST_CASE("flash_mmap can mmap after get enough free MMU pages", "[spi_flash][mmap]")
{
    //this test case should make flash size >= 4MB, because max size of Dcache can mapped is 4MB
    setup_mmap_tests();

    printf("Mapping %"PRIx32" (+%"PRIx32")\n", start, end - start);
    const void *ptr1;
    TEST_ESP_OK( spi_flash_mmap(start, end - start, SPI_FLASH_MMAP_DATA, &ptr1, &handle1) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle1, ptr1);

    srand(0);
    const uint32_t *data = (const uint32_t *) ptr1;
    for (int block = 0; block < (end - start) / 0x10000; ++block) {
        printf("block %d\n", block);
        for (int sector = 0; sector < 16; ++sector) {
            printf("sector %d\n", sector);
            for (uint32_t word = 0; word < 1024; ++word) {
                TEST_ASSERT_EQUAL_HEX32(rand(), data[(block * 16 + sector) * 1024 + word]);
            }
        }
    }
    uint32_t free_pages = spi_flash_mmap_get_free_pages(SPI_FLASH_MMAP_DATA);
    uint32_t flash_size;
    TEST_ESP_OK(esp_flash_get_size(NULL, &flash_size));
    uint32_t flash_pages = flash_size / SPI_FLASH_MMU_PAGE_SIZE;
    free_pages = (free_pages > flash_pages) ? flash_pages : free_pages;

    printf("Mapping %x (+%"PRIx32")\n", 0, free_pages * SPI_FLASH_MMU_PAGE_SIZE);
    const void *ptr2;
    TEST_ESP_OK( spi_flash_mmap(0, free_pages * SPI_FLASH_MMU_PAGE_SIZE, SPI_FLASH_MMAP_DATA, &ptr2, &handle2) );
    printf("mmap_res: handle=%"PRIx32" ptr=%p\n", (uint32_t)handle2, ptr2);

    printf("Unmapping handle1\n");
    spi_flash_munmap(handle1);
    handle1 = 0;

    printf("Unmapping handle2\n");
    spi_flash_munmap(handle2);
    handle2 = 0;

    TEST_ASSERT_EQUAL_PTR(NULL, spi_flash_phys2cache(start, SPI_FLASH_MMAP_DATA));
}

TEST_CASE("phys2cache/cache2phys basic checks", "[spi_flash][mmap]")
{
    uint8_t buf[64];

    /* Avoid put constant data in the sdata/sdata2 section */
    static const uint8_t constant_data[] = { 1, 2, 3, 7, 11, 16, 3, 88, 99};

    /* esp_partition_find is in IROM */
    uint32_t phys = spi_flash_cache2phys(esp_partition_find);
    TEST_ASSERT_NOT_EQUAL(SPI_FLASH_CACHE2PHYS_FAIL, phys);
#if !CONFIG_SPIRAM_FLASH_LOAD_TO_PSRAM
    /**
     * On CONFIG_SPIRAM_FLASH_LOAD_TO_PSRAM=y condition
     * spi_flash_phys2cache will return exactly the flash paddr corresponding vaddr.
     * Whereas `constant_data` is now actually on PSRAM
     */
    TEST_ASSERT_EQUAL_PTR(esp_partition_find, spi_flash_phys2cache(phys, SPI_FLASH_MMAP_INST));
#endif
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2
    TEST_ASSERT_EQUAL_PTR(NULL, spi_flash_phys2cache(phys, SPI_FLASH_MMAP_DATA));
#endif  //#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2

    /* Read the flash @ 'phys' and compare it to the data we get via regular cache access */
    spi_flash_read_maybe_encrypted(phys, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_HEX32_ARRAY((void *)esp_partition_find, buf, sizeof(buf) / sizeof(uint32_t));

    /* 'constant_data' should be in DROM */
    phys = spi_flash_cache2phys(&constant_data);
    TEST_ASSERT_NOT_EQUAL(SPI_FLASH_CACHE2PHYS_FAIL, phys);
#if !CONFIG_SPIRAM_FLASH_LOAD_TO_PSRAM
    /**
     * On CONFIG_SPIRAM_FLASH_LOAD_TO_PSRAM=y condition,
     * spi_flash_phys2cache will return exactly the flash paddr corresponding vaddr.
     * Whereas `constant_data` is now actually on PSRAM
     */
    TEST_ASSERT_EQUAL_PTR(&constant_data, spi_flash_phys2cache(phys, SPI_FLASH_MMAP_DATA));
#endif
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2
    TEST_ASSERT_EQUAL_PTR(NULL, spi_flash_phys2cache(phys, SPI_FLASH_MMAP_INST));
#endif  //#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2

    /* Read the flash @ 'phys' and compare it to the data we get via normal cache access */
    spi_flash_read_maybe_encrypted(phys, buf, sizeof(constant_data));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(constant_data, buf, sizeof(constant_data));
}

TEST_CASE("mmap consistent with phys2cache/cache2phys", "[spi_flash][mmap]")
{
    const void *ptr = NULL;
    const size_t test_size = 2 * SPI_FLASH_MMU_PAGE_SIZE;

    setup_mmap_tests();

    TEST_ASSERT_EQUAL_HEX(SPI_FLASH_CACHE2PHYS_FAIL, spi_flash_cache2phys(ptr));

    TEST_ESP_OK( spi_flash_mmap(start, test_size, SPI_FLASH_MMAP_DATA, &ptr, &handle1) );
    TEST_ASSERT_NOT_NULL(ptr);
    TEST_ASSERT_NOT_EQUAL(0, handle1);

    TEST_ASSERT_EQUAL_HEX(start, spi_flash_cache2phys(ptr));
    TEST_ASSERT_EQUAL_HEX(start + 1024, spi_flash_cache2phys((void *)((intptr_t)ptr + 1024)));
    TEST_ASSERT_EQUAL_HEX(start + 3000, spi_flash_cache2phys((void *)((intptr_t)ptr + 3000)));
    /* this pointer lands in a different MMU table entry */
    TEST_ASSERT_EQUAL_HEX(start + test_size - 4, spi_flash_cache2phys((void *)((intptr_t)ptr + test_size - 4)));

    spi_flash_munmap(handle1);
    handle1 = 0;

    esp_rom_printf("ptr; 0x%x\n", ptr);

#if !CONFIG_SPIRAM_FLASH_LOAD_TO_PSRAM
    /**
     * On CONFIG_SPIRAM_FLASH_LOAD_TO_PSRAM=y condition, this is reasonable as there are two MMUs.
     * Unmapping flash one, if it's XIP_PSRAM, we can still find it via `spi_flash_cache2phys`
     *
     * TODO, design a new API dedicated for `esp_ota_get_running_partition` usage, then here we can
     * update this `spi_flash_cache2phys` back to its normal behaviour
     */
    TEST_ASSERT_EQUAL_HEX(SPI_FLASH_CACHE2PHYS_FAIL, spi_flash_cache2phys(ptr));
#endif
}

TEST_CASE("munmap followed by mmap flushes cache", "[spi_flash][mmap]")
{
    setup_mmap_tests();

    const esp_partition_t *p = get_test_data_partition();

    const uint32_t *data;
    esp_partition_mmap_handle_t handle;
    TEST_ESP_OK( esp_partition_mmap(p, 0, SPI_FLASH_MMU_PAGE_SIZE,
                                    ESP_PARTITION_MMAP_DATA, (const void **) &data, &handle) );
    uint32_t buf[16];
    memcpy(buf, data, sizeof(buf));

    esp_partition_munmap(handle);
    TEST_ESP_OK( esp_partition_mmap(p, SPI_FLASH_MMU_PAGE_SIZE, SPI_FLASH_MMU_PAGE_SIZE,
                                    ESP_PARTITION_MMAP_DATA, (const void **) &data, &handle) );
    TEST_ASSERT_NOT_EQUAL(0, memcmp(buf, data, sizeof(buf)));
}

TEST_CASE("no stale data read post mmap and write partition", "[spi_flash][mmap]")
{
    /* Buffer size is set to 32 to allow encrypted flash writes */
    const char buf[32] = "Test buffer data for partition";
    char read_data[sizeof(buf)];
    setup_mmap_tests();

    const esp_partition_t *p = get_test_data_partition();

    const uint32_t *data;
    esp_partition_mmap_handle_t handle;
    TEST_ESP_OK(esp_partition_mmap(p, 0, SPI_FLASH_MMU_PAGE_SIZE,
                                   ESP_PARTITION_MMAP_DATA, (const void **) &data, &handle) );
    memcpy(read_data, data, sizeof(read_data));
    TEST_ESP_OK(esp_partition_erase_range(p, 0, SPI_FLASH_MMU_PAGE_SIZE));
    /* not using esp_partition_write here, since the partition in not marked as "encrypted"
       in the partition table */
    TEST_ESP_OK(spi_flash_write_maybe_encrypted(p->address + 0, buf, sizeof(buf)));
    /* This should retrigger actual flash content read */
    memcpy(read_data, data, sizeof(read_data));

    esp_partition_munmap(handle);
    TEST_ASSERT_EQUAL(0, memcmp(buf, read_data, sizeof(buf)));
#if !CONFIG_SPI_FLASH_ROM_IMPL //flash mmap API in ROM does not support mmap into instruction address
    // Repeat the test for instruction mmap part
    setup_mmap_tests();
    TEST_ESP_OK(esp_partition_mmap(p, 0, SPI_FLASH_MMU_PAGE_SIZE,
                                   ESP_PARTITION_MMAP_INST, (const void **) &data, &handle) );
    memcpy(read_data, data, sizeof(read_data));
    TEST_ESP_OK(esp_partition_erase_range(p, 0, SPI_FLASH_MMU_PAGE_SIZE));
    /* not using esp_partition_write here, since the partition in not marked as "encrypted"
       in the partition table */
    TEST_ESP_OK(spi_flash_write_maybe_encrypted(p->address + 0, buf, sizeof(buf)));
    /* This should retrigger actual flash content read */
    memcpy(read_data, data, sizeof(read_data));

    esp_partition_munmap(handle);
    TEST_ASSERT_EQUAL(0, memcmp(buf, read_data, sizeof(buf)));
#endif
}

TEST_CASE("spi_flash_cache2phys points to correct address", "[spi_flash]")
{
    //_rodata_start, which begins with appdesc, is always the first segment of the bin.
    extern int _rodata_start;
    size_t addr = spi_flash_cache2phys(&_rodata_start);

    const esp_partition_t *factory = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "factory");
    ESP_LOGI("running bin", "0x%p", (void*)addr);
    TEST_ASSERT_HEX32_WITHIN(CONFIG_MMU_PAGE_SIZE/2, factory->address + CONFIG_MMU_PAGE_SIZE/2, addr);
}

#if CONFIG_SPI_FLASH_ROM_IMPL
static DRAM_ATTR const spi_flash_guard_funcs_t *s_orig_guard_ops;
static DRAM_ATTR volatile int s_guard_start_cnt;
static DRAM_ATTR volatile int s_guard_end_cnt;

static void IRAM_ATTR test_guard_start(void)
{
    s_guard_start_cnt++;
    if (s_orig_guard_ops && s_orig_guard_ops->start) {
        s_orig_guard_ops->start();
    }
}

static void IRAM_ATTR test_guard_end(void)
{
    if (s_orig_guard_ops && s_orig_guard_ops->end) {
        s_orig_guard_ops->end();
    }
    s_guard_end_cnt++;
}

static const DRAM_ATTR spi_flash_guard_funcs_t s_test_guard_ops = {
    .start = test_guard_start,
    .end   = test_guard_end,
};

TEST_CASE("ROM spi_flash_mmap invokes registered spi_flash_guard_ops", "[spi_flash][mmap]")
{
    const esp_partition_t *part = get_test_data_partition();
    TEST_ASSERT_NOT_NULL(part);

    const spi_flash_guard_funcs_t *orig_ops = spi_flash_guard_get();
    TEST_ASSERT_NOT_NULL(orig_ops);

    s_orig_guard_ops = orig_ops;
    s_guard_start_cnt = 0;
    s_guard_end_cnt = 0;

    spi_flash_guard_set(&s_test_guard_ops);

    const void *ptr = NULL;
    spi_flash_mmap_handle_t handle = 0;
    esp_err_t err = spi_flash_mmap(part->address, CONFIG_MMU_PAGE_SIZE,
                                   SPI_FLASH_MMAP_DATA, &ptr, &handle);
    if (err == ESP_OK) {
        spi_flash_munmap(handle);
    }

    /* Always restore the original guard ops before asserting so a test failure
     * cannot leave custom hooks installed for subsequent test cases. */
    spi_flash_guard_set(orig_ops);

    TEST_ESP_OK(err);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(
        2, s_guard_start_cnt,
        "ROM spi_flash_mmap/munmap did not invoke registered spi_flash_guard_ops->start()");
    TEST_ASSERT_EQUAL_MESSAGE(
        s_guard_start_cnt, s_guard_end_cnt,
        "Mismatched spi_flash_guard_ops start/end invocations");
}
#endif // CONFIG_SPI_FLASH_ROM_IMPL

#define CONCURRENT_MMAP_READER_ROUNDS   400
#define CONCURRENT_MMAP_READER_SIZE     64

typedef struct {
    SemaphoreHandle_t start_gate;
    SemaphoreHandle_t done;
    uint32_t mmap_addr;
    uint8_t expected[CONCURRENT_MMAP_READER_SIZE];
    esp_err_t err;
    bool data_ok;
} concurrent_mmap_reader_ctx_t;

static void concurrent_mmap_reader_task(void *arg)
{
    concurrent_mmap_reader_ctx_t *ctx = (concurrent_mmap_reader_ctx_t *)arg;
    xSemaphoreTake(ctx->start_gate, portMAX_DELAY);

    for (int i = 0; i < CONCURRENT_MMAP_READER_ROUNDS; i++) {
        const void *ptr = NULL;
        spi_flash_mmap_handle_t handle = 0;
        esp_err_t err = spi_flash_mmap(ctx->mmap_addr, CONCURRENT_MMAP_READER_SIZE,
                                       SPI_FLASH_MMAP_DATA, &ptr, &handle);
        if (err != ESP_OK) {
            ctx->err = err;
            break;
        }
        if (memcmp(ptr, ctx->expected, CONCURRENT_MMAP_READER_SIZE) != 0) {
            ctx->data_ok = false;
            spi_flash_munmap(handle);
            break;
        }
        spi_flash_munmap(handle);
    }

    xSemaphoreGive(ctx->done);
    vTaskDelete(NULL);
}

TEST_CASE("flash_mmap concurrent mmap and munmap across tasks on distinct pages", "[spi_flash][mmap]")
{
    const esp_partition_t *part = get_test_data_partition();
    TEST_ASSERT_NOT_NULL(part);
    TEST_ASSERT_TRUE(part->size >= 2 * CONFIG_MMU_PAGE_SIZE);

    SemaphoreHandle_t start_gate = xSemaphoreCreateCounting(2, 0);
    TEST_ASSERT_NOT_NULL(start_gate);

    concurrent_mmap_reader_ctx_t workers[2] = {
        {
            .start_gate = start_gate,
            .done = xSemaphoreCreateBinary(),
            .mmap_addr = part->address,
            .err = ESP_OK,
            .data_ok = true,
        },
        {
            .start_gate = start_gate,
            .done = xSemaphoreCreateBinary(),
            .mmap_addr = part->address + CONFIG_MMU_PAGE_SIZE,
            .err = ESP_OK,
            .data_ok = true,
        },
    };
    TEST_ASSERT_NOT_NULL(workers[0].done);
    TEST_ASSERT_NOT_NULL(workers[1].done);

    for (int w = 0; w < 2; w++) {
        for (size_t i = 0; i < CONCURRENT_MMAP_READER_SIZE; i++) {
            workers[w].expected[i] = (uint8_t)((w ? 0x50 : 0xA0) + i);
        }
        TEST_ESP_OK(esp_flash_erase_region(NULL, workers[w].mmap_addr, SPI_FLASH_SEC_SIZE));
        TEST_ESP_OK(esp_flash_write(NULL, workers[w].expected, workers[w].mmap_addr, CONCURRENT_MMAP_READER_SIZE));
    }

#if CONFIG_FREERTOS_UNICORE
    const BaseType_t core0 = 0;
    const BaseType_t core1 = 0;
#else
    const BaseType_t core0 = 0;
    const BaseType_t core1 = 1;
#endif
    const UBaseType_t worker_prio = uxTaskPriorityGet(NULL) > 1 ? uxTaskPriorityGet(NULL) - 1 : 1;
    TEST_ASSERT_EQUAL(pdTRUE, xTaskCreatePinnedToCore(concurrent_mmap_reader_task, "mmap_r0", 4096, &workers[0], worker_prio, NULL, core0));
    TEST_ASSERT_EQUAL(pdTRUE, xTaskCreatePinnedToCore(concurrent_mmap_reader_task, "mmap_r1", 4096, &workers[1], worker_prio, NULL, core1));

    xSemaphoreGive(start_gate);
    xSemaphoreGive(start_gate);

    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(workers[0].done, pdMS_TO_TICKS(15000)));
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(workers[1].done, pdMS_TO_TICKS(15000)));
    vTaskDelay(pdMS_TO_TICKS(50));

    vSemaphoreDelete(workers[0].done);
    vSemaphoreDelete(workers[1].done);
    vSemaphoreDelete(start_gate);

    TEST_ESP_OK(workers[0].err);
    TEST_ESP_OK(workers[1].err);
    TEST_ASSERT_TRUE_MESSAGE(workers[0].data_ok, "worker 0 read corrupted mmap data");
    TEST_ASSERT_TRUE_MESSAGE(workers[1].data_ok, "worker 1 read corrupted mmap data");
}
