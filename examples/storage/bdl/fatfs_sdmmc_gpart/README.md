| Supported Targets | ESP32 | ESP32-P4 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | --------- |

# FatFS on one slice of an SD card

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

FAT on a fixed slice of an SD card: 16 MB starting 1 MB in, or the remaining capacity when the card is smaller. `sdmmc_get_blockdev()` is the provider, `esp_blockdev_generic_partition_get()` is the middleware, and VFS FatFS is the consumer. There is no wear-levelling layer: the card already has one. The slice is a raw byte range. It is not an MBR entry, and it is not shared with a filesystem already on the card.

**Warning:** if an MBR partition or a whole-card FAT volume overlaps the slice, the example stops. A card with nothing there is formatted in that range. Back up the card first.

The example follows the same ownership rules as the [basic stack](../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /sdcard"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()"]
    part["BDL middleware<br/>generic partition<br/>esp_blockdev_generic_partition_get()"]
    sd["BDL provider<br/>SDMMC<br/>sdmmc_get_blockdev()"]
    card["SD card"]
    app --> vfs
    vfs -->|"consumes the slice"| part
    part -->|"consumes the card handle"| sd
    sd --> card
```

## When to use this example

- FAT should cover one fixed byte range of a card, and that range does not already hold a filesystem.

The ownership rules these examples share are those of the [basic stack](../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` takes the card BDL, cuts an erase-aligned slice (1 MB in, up to 16 MB), and mounts FatFS on that slice. It stops when the slice overlaps a filesystem already on the card.
2. A file is written and read back.
3. `bdl_stack_destroy()` unmounts, releases the slice and the card, and deinitializes the host.

Source: [main/fatfs_sdmmc_gpart_bdl_main.c](./main/fatfs_sdmmc_gpart_bdl_main.c)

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
I (...) example: Generic-partition slice: offset=1048576 size=16777216
I (...) example: Generic-partition BDL: disk_size=16777216 B, read=512 B, write=512 B, erase=512 B
I (...) example: FAT volume mounted at /sdcard
I (...) example: Writing /sdcard/hello.txt
I (...) example: File written
I (...) example: Reading /sdcard/hello.txt (35 B)
I (...) example: Read from file: 'Hello from FatFS over an SD slice!'
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `esp_vfs_fat_bdl_unmount()` does not release the block device.
