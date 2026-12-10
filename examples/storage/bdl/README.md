# Block Device Layer (BDL) examples

Examples that create storage stacks from `esp_blockdev` handles.

* [`basic`](./basic/) (`fatfs_wl_bdl`) — recommended starter stack: `esp_partition` → wear levelling → FatFS on internal SPI flash.
* [`advanced/fatfs_wl_jrnl`](./advanced/fatfs_wl_jrnl/) (`fatfs_wl_jrnl_bdl`) — esp_partition → wear levelling → esp_jrnl → FatFS.
* For run-time MBR partitioning of a whole-disk BDL (flash or SD), see [`../generic_partition_bdl`](../generic_partition_bdl/).
