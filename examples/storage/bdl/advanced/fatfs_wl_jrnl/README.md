| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# Journaled FatFS on wear-levelled internal flash

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

The basic stack, plus `esp_jrnl` between wear levelling and FatFS. Wear levelling stays under the journal so the journal store is wear-levelled too. The file write is one transaction (`ESP_JRNL_IOCTL_TRANS_START` / `COMMIT`). A format switches the journal to direct I/O first: formatting writes more than the journal store can hold.

**Warning:** a FAT volume that was formatted to the full device, before the journal store existed, is formatted again. That includes a volume left by [bdl/basic](../../basic/) on this same `storage` partition. Back up the partition first.

The example follows the same ownership rules as the [basic stack](../../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /spiflash"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()"]
    jrnl["BDL middleware<br/>journal<br/>esp_jrnl_get_blockdev()"]
    wl["BDL middleware<br/>wear levelling<br/>wl_get_blockdev()"]
    part["BDL provider<br/>partition<br/>esp_partition_get_blockdev()"]
    flash["storage partition"]
    app --> vfs
    vfs -->|"consumes the journal handle"| jrnl
    jrnl -->|"consumes the wear-levelling handle"| wl
    wl -->|"consumes the partition handle"| part
    part --> flash
```

## When to use this example

- A FAT volume on internal flash must survive a power loss in the middle of a file update.

The ownership rules these examples share are those of the [basic stack](../../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` builds partition → wear levelling → journal, then mounts FatFS. The first mount tries the volume as it is. If the volume is larger than the journal device, or the mount fails, the journal is switched to direct I/O, the volume is formatted, and journaled I/O is restored.
2. The file write runs inside one journal transaction, then the file is read back. If the write fails, the transaction is cancelled and the volume is unmounted and mounted again: FatFS would otherwise keep the sector window and cluster counters for writes the cancel discarded.
3. `bdl_stack_destroy()` unmounts and releases the journal, the wear-levelling handle, and the partition handle.

Source: [main/fatfs_wl_jrnl_bdl_main.c](./main/fatfs_wl_jrnl_bdl_main.c)

## Requirements

- No extra hardware. Partition label `storage` (see [partitions_example.csv](./partitions_example.csv)).
- `esp_jrnl` is pinned to commit `70eab440` (see [main/idf_component.yml](./main/idf_component.yml)).

## How to use example

### Build and flash

```
idf.py -p PORT flash monitor
```

(Replace `PORT` with the serial port name. Exit the serial monitor with ``Ctrl-]``.)

To wipe the wear-levelling and FAT contents, run `idf.py erase-flash`, then flash the example again.


## Example output

```
I (...) example: Partition BDL: disk_size=1048576 B, read=1 B, write=1 B, erase=4096 B
I (...) example: WL BDL: disk_size=... B, read=1 B, write=1 B, erase=4096 B
I (...) example: Journal BDL: disk_size=... B, read=1 B, write=4096 B, erase=4096 B
I (...) example: FAT volume mounted at /spiflash
I (...) example: File written
I (...) example: Journal transaction committed
I (...) example: Read from file: 'Hello from FatFS over BDL journal!'
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `esp_vfs_fat_bdl_unmount()` does not release the block device.
