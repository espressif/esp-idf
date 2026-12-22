| Supported Targets | ESP32 | ESP32-P4 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | --------- |

# Journaled FatFS on an SD card

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

The whole-card stack, plus `esp_jrnl` between the card and FatFS. The card does not need wear levelling. The file write is one transaction. Formatting uses direct I/O.

**Warning:** the card is formatted when it has no FAT filesystem, or when that filesystem is larger than the journal device. A card that is already FAT-formatted is the usual case, and this example replaces that filesystem. Back up the card first.

The example follows the same ownership rules as the [basic stack](../../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /sdcard"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()"]
    jrnl["BDL middleware<br/>journal<br/>esp_jrnl_get_blockdev()"]
    sd["BDL provider<br/>SDMMC<br/>sdmmc_get_blockdev()"]
    card["SD card"]
    app --> vfs
    vfs -->|"consumes the journal handle"| jrnl
    jrnl -->|"consumes the card handle"| sd
    sd --> card
```

## When to use this example

- Logs or other files on a dedicated card must survive a reset during the update.

The ownership rules these examples share are those of the [basic stack](../../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` takes the card BDL, puts a journal on it, and mounts FatFS. A missing filesystem, or one larger than the journal device, is formatted in direct I/O.
2. The file write runs inside one journal transaction, then the file is read back. If the write fails, the transaction is cancelled and the volume is unmounted and mounted again: FatFS would otherwise keep the sector window and cluster counters for writes the cancel discarded.
3. `bdl_stack_destroy()` unmounts, releases the journal and the card, and deinitializes the host.

Source: [main/fatfs_sdmmc_jrnl_bdl_main.c](./main/fatfs_sdmmc_jrnl_bdl_main.c)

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
I (...) example: SDMMC BDL: disk_size=... B, read=512 B, write=512 B, erase=512 B
I (...) example: Journal BDL: disk_size=... B, read=512 B, write=512 B, erase=512 B
I (...) example: FAT volume mounted at /sdcard
I (...) example: Journal transaction committed
I (...) example: Read from file: 'Hello from journaled FatFS on SD!'
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `esp_vfs_fat_bdl_unmount()` does not release the block device.
