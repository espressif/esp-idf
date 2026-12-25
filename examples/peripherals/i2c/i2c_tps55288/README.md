| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# I2C TPS55288 Example

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Overview

This example drives a TPS55288 buck-boost converter over I2C. Register access goes through the `tps55288` component. At boot it programs the voltage and current limit from `i2c_tps55288_main.c` and leaves the output off. A console then changes the voltage, current limit, and enable.

## How to use example

### Hardware Required

To run this example, you should have an Espressif development board based on a chip listed in supported targets as well as a TPS55288. The EN/UVLO pin must be high before the device answers on I2C. The 7-bit address is `0x74` or `0x75`, selected by the MODE pin resistor. See the [TPS55288 datasheet](https://www.ti.com/lit/ds/symlink/tps55288.pdf).

#### Pin Assignment

Run `idf.py menuconfig` and open `Example Configuration` to view or change the `SCL GPIO Num` and `SDA GPIO Num` settings for your target. The three optional switch-network GPIO settings appear only when `Board has the current-range switch network` is enabled.

```text
   ESP Board                         TPS55288
+------------------+              +------------------------------------+
|                  |              |                                    |
|              SCL +------------->| SCL                                |
|                  |              |                                    |
|              SDA +------------->| SDA                                |
|                  |              +------------------------------------+
|                  |
|                  |                 Switch Network (optional)
|                  |              +------------------------------------+
|     10 mA-1 A EN +------------->| 80 milliohm path enable            |
|                  |              |                                    |
|    1 uA-10 mA EN +------------->| 2 ohm path enable                  |
|                  |              |                                    |
|     shunt select +------------->| shunt select                       |
|                  |              |                                    |
+------------------+              +------------------------------------+
```

**Note:** The driver enables weak internal pull-ups on SDA and SCL; external pull-ups are recommended for more reliable communication.

#### Optional: Current-Range Switch Network

If your board connects the TPS55288 output straight to the load, leave `Board has the current-range switch network` disabled (the default) under `Example Configuration`; no switch GPIOs are driven at boot and you can skip the rest of this section.

Boards with an external dual-range current-sensing switch network (such as the VDDBAT test board, which enables this option via `sdkconfig.ci.factory_test_board`) insert two selectable shunt paths between `TPS55288 VOUT` and the powered module:

```text
              10 mA-1 A enable                 shunt select low
TPS55288 VOUT --- 80 milliohm (10 mA to 1 A) ---+--- module
                                                |
              1 uA-10 mA enable
TPS55288 VOUT --- 2 ohm (1 uA to 10 mA) --------+
```

When `Board has the current-range switch network` is enabled under `Example Configuration`, `10 mA to 1 A path enable GPIO` enables the 80 milliohm path, `1 uA to 10 mA path enable GPIO` enables the 2 ohm path, and `Current-range select GPIO` selects which shunt is measured. At boot, the example drives the 10 mA to 1 A path enable high and the 1 uA to 10 mA path enable and current-range select low, powering the module through the 10 mA to 1 A path. On ESP32 and ESP32-H4, the default switch GPIOs overlap with SPI flash or PSRAM pins, so leave the switch network disabled on those chips unless reassigned.

### Build and Flash

Enter `idf.py -p PORT flash monitor` to build, flash and monitor the project.

(To exit the serial monitor, type ``Ctrl-]``.)

See the [Getting Started Guide](https://docs.espressif.com/projects/esp-idf/en/latest/get-started/index.html) for full steps to configure and use ESP-IDF to build projects.

### Console Commands

The prompt is `tps55288>`. Type `help` to list the commands.

| Command | Description |
| --- | --- |
| `output <on\|off>` | Enable or disable the converter output. The output stays off until `output on`. |
| `vout <mV>` | Set the output voltage, 800–21260 mV in 20 mV steps. This matches the default internal feedback (`VOUT = 0.8 V + REF * 20 mV`). |
| `ilimit <mA>` | Set the output current limit. With the default 10 mΩ sense resistor the range is 0–6350 mA in 50 mA steps. Change `Sense resistor (mOhm)` under `Example Configuration` for another board. The step is `500 / R(mΩ)` mA. |
| `status` | Read STATUS. The log shows SCP, OCP, OVP, and the switching mode (`boost`, `buck`, `buck-boost`, or `not switching`). Reading this register clears the fault flags. |
| `reg <addr> [value]` | Debug only. Read one register `0x00`–`0x07`, or write it when `value` is given. Use `vout`, `ilimit`, `output`, and `status` for normal control. |
| `help` | List the commands. |

```bash
tps55288> output on
tps55288> vout 2000
tps55288> ilimit 500
tps55288> status
tps55288> output off
```

## Example Output

```bash
I (318) example: Module supply path on, GPIO10
I (328) example: I2C initialized successfully
I (338) example: STATUS=0x03 SCP=0 OCP=0 OVP=0 mode=not switching
I (348) tps55288: Output disabled
I (358) tps55288: VOUT target 3300 mV, REF=0x07D
I (368) tps55288: IOUT limit 500 mA

Commands: help, status, vout <mV>, ilimit <mA>, output <on|off>, reg <addr> [value]

tps55288> output on
I (5120) tps55288: Output enabled
tps55288> vout 2000
I (6340) tps55288: VOUT target 2000 mV, REF=0x03C
tps55288> status
I (7410) example: STATUS=0x01 SCP=0 OCP=0 OVP=0 mode=buck
```

## Troubleshooting

(For any technical queries, please open an [issue](https://github.com/espressif/esp-idf/issues) on GitHub. We will get back to you as soon as possible.)
