# Storage Examples

Storage and management of user and system data in module’s flash and on external memory / devices.
This directory contains a range of examples ESP-IDF projects. These are intended to demonstrate the storage features, and to provide code that you can copy and adapt into your own projects.

# Example Layout

The examples are grouped into sub-directories by category. Each category directory contains one or more example projects:

* `fatfs/getting_started` — minimal FATFS on internal SPI flash (mount / write / read / unmount). Wear levelling is used via `esp_vfs_fat_spiflash_mount_rw_wl`.
* `bdl/fatfs_sdmmc` (`fatfs_sdmmc_bdl`) — FatFS on a whole SD card through BDL.
* `fatfs/fs_operations` — broader FATFS file and directory operations.
* `bdl/fatfs_sdmmc_gpart` (`fatfs_sdmmc_gpart_bdl`) — FatFS on one raw slice of an SD card.
* `fatfs/ext_flash` — FATFS on an external SPI flash chip.
* `bdl/nvs_partition` (`nvs_partition_bdl`) — NVS on an IDF partition through BDL.
* `fatfs/fatfsgen` — build-time FATFS image generation.
* `bdl/basic` (`fatfs_wl_bdl`) — basic BDL stack for FAT on a wear-levelled SPI flash partition (`esp_partition` → WL → FatFS).
* `bdl/advanced/fatfs_ext_flash` (`fatfs_ext_flash_bdl`) — FatFS on external NOR, whole chip or a 1 MiB slice.
* `bdl/advanced/nvs_ext_flash` (`nvs_ext_flash_bdl`) — NVS on a slice of external NOR.
* `wear_levelling` — wear levelling + FATFS lifecycle (mount, write/read, format, verify, rewrite). Not a duplicate of `fatfs/getting_started`; use that for the minimal first demo.
* `bdl/advanced/fatfs_wl_jrnl` (`fatfs_wl_jrnl_bdl`) — journaled FatFS on a wear-levelled internal-flash partition.
* `littlefs` — LittleFS on flash (wear management is built into LittleFS; not the wear_levelling component).
* `bdl/advanced/fatfs_ext_flash_jrnl` (`fatfs_ext_flash_jrnl_bdl`) — journaled FatFS on external NOR.
* `custom_flash_driver` — implement a custom flash chip driver by overriding the default driver.
* `emmc` — use an eMMC chip with an ESP device.
* `bdl/advanced/fatfs_sdmmc_jrnl` (`fatfs_sdmmc_jrnl_bdl`) — journaled FatFS on a whole SD card.
* `nvs/nvs_bootloader` — read NVS data from bootloader code.
* `nvs/nvs_rw_blob` — read/write an integer and a blob in NVS across restarts.
* `nvs/nvs_rw_value` — read/write a single integer in NVS.
* `nvs/nvs_rw_value_cxx` — same as `nvs/nvs_rw_value` using the C++ NVS handle API.
* `nvs/nvs_console` — interactive NVS console.
* `nvs/nvs_statistics` — NVS used/available entry statistics.
* `nvs/nvs_iteration` — iterate NVS entries by type/namespace.
* `nvs/nvsgen` — NVS partition / image generation helpers.
* `partition_api` — partition API examples.
* `parttool` — common host-side partition tool operations.
* `sd_card` — SD card examples.
* `bdl/advanced/fatfs_sdmmc_gpart_jrnl` (`fatfs_sdmmc_gpart_jrnl_bdl`) — journaled FatFS on one SD card slice.
* `semihost_vfs` — semihosting VFS driver.
* `spiffs` — SPIFFS on flash.
* `spiffsgen` — build-time SPIFFS image generation with spiffsgen.py.
* `spi_nand_flash/littlefs` LittleFS on external SPI NAND Flash via the Block Device Layer (BDL).
* `perf_benchmark` — storage performance benchmarking.

# More

See the [README.md](../README.md) file in the upper level [examples](../) directory for more information about examples.
