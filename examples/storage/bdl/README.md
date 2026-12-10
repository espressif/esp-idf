# Block Device Layer (BDL) examples

Examples that create storage stacks from `esp_blockdev` handles.

* [`basic`](./basic/) (`fatfs_wl_bdl`) — recommended starter stack: `esp_partition` → wear levelling → FatFS on internal SPI flash.
* [`fatfs_sdmmc`](./fatfs_sdmmc/) (`fatfs_sdmmc_bdl`) — SDMMC → FatFS, a dedicated card used as one volume.
* [`advanced/nvs_ext_flash`](./advanced/nvs_ext_flash/) (`nvs_ext_flash_bdl`) — external NOR → generic partition → NVS.
* For run-time MBR partitioning of a whole-disk BDL (flash or SD), see [`../generic_partition_bdl`](../generic_partition_bdl/).
