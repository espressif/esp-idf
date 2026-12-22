| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# NVS on an IDF partition over BDL

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Purpose

NVS on the `nvs` partition, reached through a block device instead of `nvs_flash_init()`. NVS is the BDL consumer: `nvs_flash_init_partition_bdl()` takes the partition handle and does not return another one. NVS wear-levels internally, so this stack has no wear-levelling layer and no journal. A journal would also change `write_size`, which NVS does not accept.

The example follows the same ownership rules as the [basic stack](../basic/): one struct holds
the handles this example created, `bdl_stack_create()` builds them bottom-up, and
`bdl_stack_destroy()` releases them top-down. A handle does not point at the layer below it.

```mermaid
flowchart TB
    app["Application<br/>nvs_set_i32 / nvs_get_i32"]
    nvs["BDL consumer<br/>NVS<br/>nvs_flash_init_partition_bdl()"]
    part["BDL provider<br/>partition<br/>esp_partition_get_blockdev()"]
    flash["nvs partition<br/>internal SPI flash"]
    app --> nvs
    nvs -->|"consumes the partition handle"| part
    part --> flash
```

## When to use this example

- Settings live in an IDF partition and the rest of the application already talks to that partition as a block device.

The ownership rules these examples share are those of the [basic stack](../basic/).

## What this example demonstrates

`app_main()` is three steps: create the stack, run the storage operation, destroy the stack.

1. `bdl_stack_create()` takes the `nvs` partition BDL and calls `nvs_flash_init_partition_bdl()`. If the partition has no empty pages, the example erases it through the block device and retries.
2. The example writes `restart_counter` and reads it back.
3. `bdl_stack_destroy()` deinitializes that NVS label and releases the partition handle. Deinit does not release the block device.

Source: [main/nvs_partition_bdl_main.c](./main/nvs_partition_bdl_main.c)

## Requirements

- No extra hardware. The default partition table already has an `nvs` partition.
- `CONFIG_NVS_BDL_STACK` is enabled in [sdkconfig.defaults](./sdkconfig.defaults).

## How to use example

### Build and flash

```
idf.py -p PORT flash monitor
```

(Replace `PORT` with the serial port name. Exit the serial monitor with ``Ctrl-]``.)

The on-target test erases the `nvs` partition before boot so a previous run cannot fail the first init.


## Example output

```
I (...) example: Partition BDL: disk_size=24576 B, read=1 B, write=1 B, erase=4096 B
I (...) example: NVS initialized
I (...) example: Wrote restart_counter=1
I (...) example: Read restart_counter=1
I (...) example: BDL stack destroyed
```

## Notes

* Each `*_get_blockdev()` returns a handle the caller owns. Releasing the top handle does not
  release the layers below it, which is why `bdl_stack_destroy()` walks the handles it stored.
* `nvs_flash_deinit_partition()` does not release the block device.
