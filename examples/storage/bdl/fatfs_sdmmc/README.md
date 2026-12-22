| Supported Targets | ESP32 | ESP32-P4 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | --------- |

# FatFS on an SD card over BDL

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

FAT on a dedicated SD card. The card's own controller wear-levels the NAND, so this stack has no wear-levelling layer and no journal. `sdmmc_get_blockdev()` is the BDL provider and VFS FatFS is the consumer.

**Warning:** formatting is enabled. A card with no FAT filesystem is formatted in full. Back up the card first.

The example follows the same ownership rules as the [basic stack](../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /sdcard"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()"]
    sd["BDL provider<br/>SDMMC<br/>sdmmc_get_blockdev()"]
    card["SD card"]
    app --> vfs
    vfs -->|"consumes the SDMMC handle"| sd
    sd --> card
```

## When to use this example

- The card is dedicated to one FAT volume and you want that volume on the public BDL mount.

The ownership rules these examples share are those of the [basic stack](../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` initializes the SDMMC host, takes the card BDL, and mounts FatFS with `esp_vfs_fat_bdl_mount()`. The volume is formatted when it does not already contain FAT.
2. A file is written and read back through the POSIX API.
3. `bdl_stack_destroy()` unmounts the volume, releases the card BDL, and deinitializes the host.

Source: [main/fatfs_sdmmc_bdl_main.c](./main/fatfs_sdmmc_bdl_main.c)

## Requirements

- An SD card wired to the SDMMC host. Pins and bus width are in menuconfig (`Example Configuration`).
- On ESP32 the slot pins are fixed by the IO MUX. On ESP32-S3, ESP32-P4, and ESP32-S31 the GPIOs are set in menuconfig.

## How to use example

### Build and flash

```
idf.py -p PORT flash monitor
```

(Replace `PORT` with the serial port name. Exit the serial monitor with ``Ctrl-]``.)


## Example output

```
I (...) example_sd: Initializing SD card via SDMMC (slot 1)
I (...) example: SDMMC BDL: disk_size=... B, read=512 B, write=512 B, erase=512 B
I (...) example: FAT volume mounted at /sdcard
I (...) example: Writing /sdcard/hello.txt
I (...) example: File written
I (...) example: Reading /sdcard/hello.txt (30 B)
I (...) example: Read from file: 'Hello from FatFS over SD BDL!'
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `esp_vfs_fat_bdl_unmount()` does not release the block device.
