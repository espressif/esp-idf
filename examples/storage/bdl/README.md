# Block Device Layer (BDL) examples

Examples that create storage stacks from `esp_blockdev` handles.

* [`basic`](./basic/) (`fatfs_wl_bdl`) — recommended starter stack: `esp_partition` → wear levelling → FatFS on internal SPI flash.
* [`nvs_partition`](./nvs_partition/) (`nvs_partition_bdl`) — esp_partition → NVS. No journal; NVS already wear-levels.
* For run-time MBR partitioning of a whole-disk BDL (flash or SD), see [`../generic_partition_bdl`](../generic_partition_bdl/).
