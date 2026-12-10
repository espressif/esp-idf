| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# NVS on a slice of external NOR flash

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

Settings on a 24 KB slice of an external NOR chip. `esp_flash_get_blockdev()` exposes the chip, `esp_blockdev_generic_partition_get()` cuts the slice, and `nvs_flash_init_partition_bdl()` consumes it. NVS needs `read_size` and `write_size` of 1 byte, so this stack has no wear-levelling layer and no journal. NVS wear-levels the slice itself.

The example follows the same ownership rules as the [basic stack](../../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>nvs_set_i32 / nvs_get_i32"]
    nvs["BDL consumer<br/>NVS<br/>nvs_flash_init_partition_bdl()"]
    part["BDL middleware<br/>generic partition<br/>esp_blockdev_generic_partition_get()"]
    flashb["BDL provider<br/>esp_flash<br/>esp_flash_get_blockdev()"]
    chip["External SPI NOR"]
    app --> nvs
    nvs -->|"consumes the slice"| part
    part -->|"consumes the chip handle"| flashb
    flashb --> chip
```

## When to use this example

- Settings should live on a slice of an external NOR chip, not in the internal `nvs` partition.

The ownership rules these examples share are those of the [basic stack](../../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` initializes the chip, takes a 24 KB slice, and initializes NVS on it. A partition with no empty pages is erased through the block device and initialized again.
2. The example writes `restart_counter` and reads it back.
3. `bdl_stack_destroy()` deinitializes the `nvs_ext` label, releases both handles, and frees the SPI bus.

Source: [main/nvs_ext_flash_bdl_main.c](./main/nvs_ext_flash_bdl_main.c)

## Requirements

- An SPI NOR chip on the default SPI host IOMUX pins (see [main/example_ext_flash.c](./main/example_ext_flash.c)). The chip must be at least 24 KB, with a 4 KB erase size (or a smaller erase size that divides 4 KB).
- `CONFIG_NVS_BDL_STACK` is enabled in [sdkconfig.defaults](./sdkconfig.defaults).

## How to use example

### Build and flash

```
idf.py -p PORT flash monitor
```

(Replace `PORT` with the serial port name. Exit the serial monitor with ``Ctrl-]``.)


## Example output

```
I (...) example: Flash BDL: disk_size=... B, read=1 B, write=1 B, erase=4096 B
I (...) example: Generic-partition slice: offset=0 size=24576
I (...) example: NVS initialized
I (...) example: Wrote restart_counter=1
I (...) example: Read restart_counter=1
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `nvs_flash_deinit_partition()` does not release the block device.
