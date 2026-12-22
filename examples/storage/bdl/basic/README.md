| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# FatFS + wear levelling over BDL (basic stack)

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

Recommended BDL-native way to put a read-write FAT volume on an internal SPI
flash partition. The storage stack is created from `esp_blockdev` handles
only, and FatFS is mounted on the top handle with `esp_vfs_fat_bdl_mount()`.
Sector and cluster sizes are derived from the BDL geometry, not from
`CONFIG_WL_SECTOR_SIZE` or any other component-specific option.

This example stacks three BDL roles. The partition handle is the BDL provider:
it is the bottom of the stack and only exposes the `storage` partition. Wear
levelling is the BDL middleware: `wl_get_blockdev()` consumes the partition
handle and exposes a new one. VFS FatFS is the BDL consumer:
`esp_vfs_fat_bdl_mount()` takes that wear-levelling handle, registers the
volume with VFS, and exposes no block-device handle of its own. Application
code then uses POSIX calls on `/spiflash`. Wear levelling is required on NOR
flash: FAT rewrites the same metadata sectors, and without it those erase
blocks would wear out. A different bottom (SD, RAM, journal, …) is a different
`bdl_stack_create()` body; the BDL consumer stays the same.

```mermaid
flowchart TB
    app["Application<br/>POSIX calls on /spiflash"]
    vfs["BDL consumer<br/>VFS FatFS<br/>esp_vfs_fat_bdl_mount()<br/>no block-device handle upward"]
    wl["BDL middleware<br/>wear levelling<br/>wl_get_blockdev()"]
    part["BDL provider<br/>partition<br/>esp_partition_get_blockdev()"]
    flash["storage partition<br/>internal SPI flash"]
    app --> vfs
    vfs -->|"consumes the wear-levelling handle"| wl
    wl -->|"consumes the partition handle"| part
    part --> flash
```

**Important:** `wl_get_blockdev()` creates a standalone wear-levelling engine.
Do not call it twice on the same medium, and do not mix it with `wl_mount()`
on that medium — there is currently no existence check, and overlapping
instances can corrupt WL metadata.

## When to use this example

- You are creating a BDL stack yourself and need the get, mount, unmount
  and release order for partition + WL + FatFS.
- You want a FAT volume whose geometry follows the storage device rather than
  a Kconfig option.

Use a different example when you need:

- the shortest first FATFS demo (legacy mount API) → [fatfs/getting_started](../../fatfs/getting_started/)
- a whole SD card as one FAT volume → [fatfs_sdmmc](../fatfs_sdmmc/)
- richer POSIX file/directory operations → [fatfs/fs_operations](../../fatfs/fs_operations/)
- FAT on one raw slice of an SD card → [fatfs_sdmmc_gpart](../fatfs_sdmmc_gpart/)
- run-time MBR slices on flash or SD → [generic_partition_bdl](../../generic_partition_bdl/)
- NVS on an IDF partition through BDL → [nvs_partition](../nvs_partition/)
- FATFS on an external SPI flash chip → [fatfs/ext_flash](../../fatfs/ext_flash/)
- the same stack with a power-loss journal → [fatfs_wl_jrnl](../advanced/fatfs_wl_jrnl/)
- FAT on a second NOR chip → [fatfs_ext_flash](../advanced/fatfs_ext_flash/)
- a journaled whole-card volume → [fatfs_sdmmc_jrnl](../advanced/fatfs_sdmmc_jrnl/)
- NVS on a slice of external NOR → [nvs_ext_flash](../advanced/nvs_ext_flash/)
- a journaled slice of an SD card → [fatfs_sdmmc_gpart_jrnl](../advanced/fatfs_sdmmc_gpart_jrnl/)

## What this example demonstrates

`app_main()` is three steps: create the stack, run file operations, destroy the
stack.

1. `bdl_stack_create()` creates the stack bottom-up — partition BDL, then WL
   BDL, then the FAT volume via `esp_vfs_fat_bdl_mount()`. The volume is
   formatted on the first run because `format_if_mount_failed` is set. If any
   step fails, the layers already created are released before returning.
2. A file is written and read back through the POSIX API, and its contents are
   compared with what was written.
3. `bdl_stack_destroy()` mirrors the creation in reverse: unmount the volume,
   then release the WL and partition handles.

Source: [main/fatfs_wl_bdl_main.c](./main/fatfs_wl_bdl_main.c)

## Recommended pattern: model your own stack

BDL deliberately keeps no linkage between layers — one instance can take part
in several stacks, so a handle cannot say what sits below it. Creating a stack
therefore means taking ownership of it, and the recommended way is the one this
example follows:

1. Declare a type whose fields are the layers you create, bottom first. Here
   that is `bdl_stack_t` holding `partition_dev` and `wl_dev`.
2. Create the stack in one function, bottom-up, finishing with the consumer
   (the FatFS mount). If a step fails, release the layers already created and
   return the stack empty — never hand back a partially created stack.
3. Destroy it in one function that mirrors the creation in reverse, and clear
   the struct so a destroyed stack cannot be used by mistake.

Keeping both directions in a matching pair is what makes the ownership obvious:
every layer the creator adds has exactly one counterpart in the destructor.

## Requirements

- No extra hardware; any common board with enough internal flash for the
  example partition table (typically 4 MB).
- Partition label: `storage` (see [partitions_example.csv](./partitions_example.csv)).

## How to use example

### Build and flash

```
idf.py -p PORT flash monitor
```

(Replace `PORT` with the serial port name. Exit the serial monitor with ``Ctrl-]``.)

To wipe the wear-levelling / FAT contents and start clean, run `idf.py erase-flash`,
then flash the example again.

## Example output

```
I (1491) example: Partition BDL: disk_size=1048576 B, read=1 B, write=1 B, erase=4096 B
I (1571) example: WL BDL: disk_size=1024000 B, read=1 B, write=1 B, erase=4096 B
W (1581) vfs_fat_bdl: f_mount failed (13), formatting...
I (1581) vfs_fat_bdl: Formatting FATFS partition, allocation unit size=4096
I (3501) vfs_fat_bdl: Mounting again
I (3511) example: FAT volume mounted at /spiflash
I (3511) example: Writing /spiflash/hello.txt
I (5441) example: File written
I (5441) example: Reading /spiflash/hello.txt (27 B)
I (5451) example: Read from file: 'Hello from FatFS over BDL!'
I (7211) example: BDL stack destroyed
```

The `f_mount failed (...), formatting...` warning appears on the first run (or
after `erase-flash`) only, when the volume does not contain a filesystem yet.

## Notes
- journaled FAT on a second NOR chip → [fatfs_ext_flash_jrnl](../advanced/fatfs_ext_flash_jrnl/)

* Each `*_get_blockdev()` returns a handle the caller owns. One BDL instance can
  take part in several stacks, so a handle carries no link to the layer below
  it — that is why `bdl_stack_t` records the layers this example created, and
  why releasing the top handle does not release the rest.
* `esp_vfs_fat_bdl_unmount()` takes the mount point and the same BDL handle
  that was mounted there. A different handle is refused, and the call does not
  release the BDL stack. Mount and stack lifetimes stay independent on purpose.
* The same mount call works with any BDL device. This example uses partition +
  WL because that is the correct bottom for on-chip NOR flash; an SD card would
  skip WL and start from `sdmmc_get_blockdev()`.
