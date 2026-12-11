| Supported Targets | ESP32 | ESP32-P4 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | --------- |

# Journaled FatFS on one slice of an SD card

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

A raw 16 MB slice of an SD card, starting 1 MB in, plus `esp_jrnl` on that slice. The slice is not an MBR entry and it is not shared with a filesystem already on the card. The journal covers the slice only. Formatting uses direct I/O, and the file write is one transaction.

**Warning:** if an MBR partition or a whole-card FAT volume overlaps the slice, the example stops. Otherwise a filesystem on the slice that is larger than the journal device is formatted, which replaces it. Back up the card first.

The example follows the same ownership rules as the [basic stack](../../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /sdcard"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()"]
    jrnl["BDL middleware<br/>journal<br/>esp_jrnl_get_blockdev()"]
    part["BDL middleware<br/>generic partition<br/>esp_blockdev_generic_partition_get()"]
    sd["BDL provider<br/>SDMMC<br/>sdmmc_get_blockdev()"]
    app --> vfs
    vfs -->|"consumes the journal handle"| jrnl
    jrnl -->|"consumes the slice"| part
    part -->|"consumes the card handle"| sd
```

## When to use this example

- One fixed byte range of a card holds files that must survive a reset during an update, and that range does not already hold a filesystem.

The ownership rules these examples share are those of the [basic stack](../../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` takes the card, cuts the slice, puts a journal on the slice, and mounts FatFS. It stops when the slice overlaps a filesystem already on the card. A filesystem on the slice that is larger than the journal device is formatted in direct I/O.
2. The file write runs inside one journal transaction. If the write fails, the transaction is cancelled and the volume is unmounted and mounted again: FatFS would otherwise keep the sector window and cluster counters for writes the cancel discarded.
3. `bdl_stack_destroy()` releases the journal, the slice, and the card.

Source: [main/fatfs_sdmmc_gpart_jrnl_bdl_main.c](./main/fatfs_sdmmc_gpart_jrnl_bdl_main.c)

## Requirements

- An SD card wired to the SDMMC host. Pins and bus width are in menuconfig (`Example Configuration`).
- On ESP32 the slot pins are fixed by the IO MUX. On ESP32-S3, ESP32-P4, and ESP32-S31 the GPIOs are set in menuconfig.
- `esp_jrnl` is pinned to commit `70eab440` (see [main/idf_component.yml](./main/idf_component.yml)).

## How to use example

### Build and flash

```
idf.py -p PORT flash monitor
```

(Replace `PORT` with the serial port name. Exit the serial monitor with ``Ctrl-]``.)


## Example output

```
I (...) example: Generic-partition slice: offset=1048576 size=16777216
I (...) example: Journal BDL: disk_size=... B, read=512 B, write=512 B, erase=512 B
I (...) example: FAT volume mounted at /sdcard
I (...) example: Journal transaction committed
I (...) example: Read from file: 'Hello from journaled FatFS on an SD slice!'
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `esp_vfs_fat_bdl_unmount()` does not release the block device.
