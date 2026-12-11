# Block Device Layer (BDL) examples
* [`fatfs_sdmmc`](./fatfs_sdmmc/) (`fatfs_sdmmc_bdl`) — SDMMC → FatFS, a dedicated card used as one volume.

Examples that create storage stacks from `esp_blockdev` handles.
* [`fatfs_sdmmc_gpart`](./fatfs_sdmmc_gpart/) (`fatfs_sdmmc_gpart_bdl`) — SDMMC → generic partition → FatFS, one raw slice of an SD card.

* [`basic`](./basic/) (`fatfs_wl_bdl`) — recommended starter stack: `esp_partition` → wear levelling → FatFS on internal SPI flash.
* [`nvs_partition`](./nvs_partition/) (`nvs_partition_bdl`) — esp_partition → NVS. No journal; NVS already wear-levels.
* [`advanced/fatfs_ext_flash`](./advanced/fatfs_ext_flash/) (`fatfs_ext_flash_bdl`) — external NOR → generic partition → wear levelling → FatFS.
* [`advanced/fatfs_wl_jrnl`](./advanced/fatfs_wl_jrnl/) (`fatfs_wl_jrnl_bdl`) — esp_partition → wear levelling → esp_jrnl → FatFS.
* [`advanced/nvs_ext_flash`](./advanced/nvs_ext_flash/) (`nvs_ext_flash_bdl`) — external NOR → generic partition → NVS.
* [`advanced/fatfs_sdmmc_jrnl`](./advanced/fatfs_sdmmc_jrnl/) (`fatfs_sdmmc_jrnl_bdl`) — SDMMC → esp_jrnl → FatFS.
* For run-time MBR partitioning of a whole-disk BDL (flash or SD), see [`../generic_partition_bdl`](../generic_partition_bdl/).
* [`advanced/fatfs_sdmmc_gpart_jrnl`](./advanced/fatfs_sdmmc_gpart_jrnl/) (`fatfs_sdmmc_gpart_jrnl_bdl`) — SDMMC → generic partition → esp_jrnl → FatFS.
