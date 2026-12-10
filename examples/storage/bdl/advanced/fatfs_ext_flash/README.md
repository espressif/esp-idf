| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# FatFS on external NOR flash over BDL

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

FAT on a second SPI NOR chip. `esp_flash_get_blockdev()` is the provider. A generic-partition slice selects 1 MiB at the start of the chip, or the whole chip when it is smaller than 1 MiB, so one stack covers both. Wear levelling sits on that slice because FAT rewrites the same metadata sectors. VFS FatFS consumes the wear-levelling handle.

The example follows the same ownership rules as the [basic stack](../../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /extflash"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()"]
    wl["BDL middleware<br/>wear levelling<br/>wl_get_blockdev()"]
    part["BDL middleware<br/>generic partition<br/>esp_blockdev_generic_partition_get()"]
    flashb["BDL provider<br/>esp_flash<br/>esp_flash_get_blockdev()"]
    chip["External SPI NOR"]
    app --> vfs
    vfs -->|"consumes the wear-levelling handle"| wl
    wl -->|"consumes the slice"| part
    part -->|"consumes the chip handle"| flashb
    flashb --> chip
```

## When to use this example

- The FAT volume lives on an external NOR chip, either on a slice of a larger chip or on the whole chip when the chip is small.

The ownership rules these examples share are those of the [basic stack](../../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` initializes the external chip, slices it, wear-levels the slice, and mounts FatFS.
2. A file is written and read back.
3. `bdl_stack_destroy()` unmounts, releases the three handles, and frees the SPI bus.

Source: [main/fatfs_ext_flash_bdl_main.c](./main/fatfs_ext_flash_bdl_main.c)

## Requirements

- An SPI NOR chip on the default SPI host IOMUX pins (see [main/example_ext_flash.c](./main/example_ext_flash.c)). DIO mode uses MOSI, MISO, SCLK, and CS. Connect or pull up WP and HD as well.

## How to use example

### Build and flash

```
idf.py -p PORT flash monitor
```

(Replace `PORT` with the serial port name. Exit the serial monitor with ``Ctrl-]``.)


## Example output

```
I (...) example_ext: Initialized external flash, size=... KB, ID=0x...
I (...) example: Flash BDL: disk_size=... B, read=1 B, write=1 B, erase=4096 B
I (...) example: Generic-partition slice: offset=0 size=1048576
I (...) example: Generic-partition BDL: disk_size=1048576 B, read=1 B, write=1 B, erase=4096 B
I (...) example: WL BDL: disk_size=... B, read=1 B, write=1 B, erase=4096 B
I (...) example: FAT volume mounted at /extflash
I (...) example: Writing /extflash/hello.txt
I (...) example: File written
I (...) example: Reading /extflash/hello.txt (39 B)
I (...) example: Read from file: 'Hello from FatFS over extra flash BDL!'
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `esp_vfs_fat_bdl_unmount()` does not release the block device.
