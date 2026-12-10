| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# Journaled FatFS on external NOR flash

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

The external-NOR stack, plus `esp_jrnl` above wear levelling. The journal store is wear-levelled. The slice is 1 MiB, or the whole chip when the chip is smaller. The chip must be at least 512 KiB: the journal store alone is 32 erase blocks, and wear levelling keeps state of its own. Formatting uses direct I/O, and the file write is one transaction.

**Warning:** a FAT volume formatted to the full wear-levelled slice, before the journal store existed, is formatted again. That includes a volume left by `fatfs_ext_flash` on this same slice.

The example follows the same ownership rules as the [basic stack](../../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /extflash"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()"]
    jrnl["BDL middleware<br/>journal<br/>esp_jrnl_get_blockdev()"]
    wl["BDL middleware<br/>wear levelling<br/>wl_get_blockdev()"]
    part["BDL middleware<br/>generic partition"]
    flashb["BDL provider<br/>esp_flash"]
    app --> vfs
    vfs -->|"consumes the journal handle"| jrnl
    jrnl -->|"consumes the wear-levelling handle"| wl
    wl --> part
    part --> flashb
```

## When to use this example

- Files on a second NOR chip must survive a power loss during an update.

The ownership rules these examples share are those of the [basic stack](../../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` initializes the chip, slices it, wear-levels the slice, journals that handle, and mounts FatFS. A volume larger than the journal device, or a missing filesystem, is formatted in direct I/O.
2. The file write runs inside one journal transaction. If the write fails, the transaction is cancelled and the volume is unmounted and mounted again: FatFS would otherwise keep the sector window and cluster counters for writes the cancel discarded.
3. `bdl_stack_destroy()` releases the journal, wear levelling, the slice, the chip handle, and the SPI bus.

Source: [main/fatfs_ext_flash_jrnl_bdl_main.c](./main/fatfs_ext_flash_jrnl_bdl_main.c)

## Requirements

- An SPI NOR chip on the default SPI host IOMUX pins (see [main/example_ext_flash.c](./main/example_ext_flash.c)).
- `esp_jrnl` is pinned to commit `70eab440` (see [main/idf_component.yml](./main/idf_component.yml)).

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
I (...) example: Journal BDL: disk_size=... B, read=1 B, write=4096 B, erase=4096 B
I (...) example: FAT volume mounted at /extflash
I (...) example: Starting a journal transaction
I (...) example: Writing /extflash/hello.txt
I (...) example: File written
I (...) example: Journal transaction committed
I (...) example: Reading /extflash/hello.txt (43 B)
I (...) example: Read from file: 'Hello from journaled FatFS on extra flash!'
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `esp_vfs_fat_bdl_unmount()` does not release the block device.
