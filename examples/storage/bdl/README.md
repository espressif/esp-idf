# Block Device Layer (BDL) examples

Examples that create storage stacks from `esp_blockdev` handles.

* [`basic`](./basic/) (`fatfs_wl_bdl`) — recommended starter stack: `esp_partition` → wear levelling → FatFS on internal SPI flash.
* [`advanced/fatfs_ext_flash`](./advanced/fatfs_ext_flash/) (`fatfs_ext_flash_bdl`) — external NOR → generic partition → wear levelling → FatFS.
* [`advanced/nvs_ext_flash`](./advanced/nvs_ext_flash/) (`nvs_ext_flash_bdl`) — external NOR → generic partition → NVS.
* For run-time MBR partitioning of a whole-disk BDL (flash or SD), see [`../generic_partition_bdl`](../generic_partition_bdl/).
* [`advanced/fatfs_sdmmc_gpart_jrnl`](./advanced/fatfs_sdmmc_gpart_jrnl/) (`fatfs_sdmmc_gpart_jrnl_bdl`) — SDMMC → generic partition → esp_jrnl → FatFS.
