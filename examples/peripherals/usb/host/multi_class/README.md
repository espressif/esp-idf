| Supported Targets | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | -------- | -------- | -------- | -------- | --------- |

# USB Multi Class Example

(See the README.md file in the upper level `examples` directory for more information about examples.)

Due to current software limitation, the USB host stack does not support Transaction Translator (TT) in external HUBs, so every device on the bus has to be Full or Low speed.

This example uses the [USB Host Library API](https://docs.espressif.com/projects/esp-usb/en/latest/esp32s2/usb_host.html) with HID, MSC, and CDC-ACM host drivers. It installs the USB Host Library, mounts a FAT MSC drive, and logs each keyboard character on the console. The character is appended to `/usb0/keyboard.txt` only when that file already exists. One boot keyboard, one mass-storage drive, and one CDC-ACM or FTDI terminal are opened. A second device of the same class is left unopened. Any other HID interface is left unclaimed. The terminal accepts one command per line:

| Command | What it does |
| ------- | ------------ |
| `help [command]` | Lists the commands below, or the one named command. |
| `status` | Prints the SCSI capacity, sector size, sector count, PID, VID, and the product, manufacturer, and serial strings of the mounted drive. |
| `ls` | Prints each name in the root of `/usb0`. An empty root prints `/usb0/`. |
| `create [file]` | Creates an empty `/usb0/<file>` when that file is absent. Without `file`, creates `/usb0/keyboard.txt`. |
| `read [file]` | Sends the first line of `/usb0/<file>`. Without `file`, reads `/usb0/keyboard.txt`. |
| `delete [file]` | Removes `/usb0/<file>`. Without `file`, removes `/usb0/keyboard.txt`. |
| `format` | Formats the mounted drive as one FAT volume through `msc_host_vfs_format()`. The partition table is not kept. `status` still prints the SCSI capacity of the drive. |

The host is installed with `fsls_only` set. A high-speed controller stays at full-speed, and a full-speed controller ignores the flag, so the hub and the devices behind it share one full-speed link.

The client-event mode is the Kconfig choice in `sdkconfig.defaults`: `CONFIG_USB_HOST_CLIENT_EVENT_HANDLING_ALL_CLIENTS`. One task calls `usb_host_common_clients_handle_events()`. That function is only declared in the all-clients build. Device open and close run on the application task. The class callbacks only enqueue the event, because an open that waits for a USB transfer cannot run on the task that dispatches that transfer. A keyboard report is copied into that same queue. After the event loop stops, the class task uninstalls HID, MSC, and CDC. The driver headers require that uninstall on the same task that installed them and called `usb_host_common_clients_handle_events()`.

Press the BOOT button to close open devices, power off the root port, uninstall the three class drivers, and uninstall the USB Host Library.

The quit GPIO is configurable in `Example Configuration` as `APP Quit button GPIO pin`.

By default, the example uses the download-strap GPIO named in [establish-serial-connection.rst](https://github.com/espressif/esp-idf/blob/master/docs/en/get-started/establish-serial-connection.rst) (`IDF_TARGET_STRAP_GPIO`):

| Target | Default quit GPIO |
| ------ | ----------------- |
| ESP32-S2, ESP32-S3 | GPIO0 |
| ESP32-P4 | GPIO35 |
| ESP32-S31 | GPIO61 |
| ESP32-H4 | GPIO0 |

ESP32-H4 is not in that substitution list. The guide still prints `[NEEDS TO BE UPDATED]` for it, so this example keeps GPIO0 there until the guide names the strap pin.

One host channel stays allocated for endpoint 0 of every enumerated device, and one more channel stays allocated for each endpoint of an interface a driver claims. The hub driver also keeps a channel for the hub's status interrupt IN. The counts below are what this example holds while a hub, a keyboard, a mass-storage drive, and a CDC-ACM or FTDI adapter are open together. Channel totals for the chips are the DWC_OTG host-channel configuration: `components/esp_hal_usb/README.md` lists ESP32-S2, ESP32-S3, ESP32-H4, and the ESP32-P4 full-speed controller at 8, and the ESP32-S31 and ESP32-P4 high-speed controller at 16.

| Device | Channels held |
| ------ | ------------- |
| Hub | 2. Endpoint 0 and the status interrupt IN. |
| Keyboard | 2 when the claimed HID interface has one IN endpoint. Endpoint 0 plus that endpoint. |
| Mass storage | 3 when the claimed MSC interface has the bulk IN and bulk OUT the driver reads. Endpoint 0 plus those two endpoints. |
| CDC-ACM | 4 for a communications interface plus a data interface of two bulk endpoints. Endpoint 0, the notification endpoint, and the two data endpoints. |
| FTDI | 3 when the claimed interface has bulk IN and bulk OUT. Endpoint 0 plus those two endpoints. |

A hub, a keyboard, a drive, and a CDC-ACM adapter hold 11 channels. The same set with an FTDI adapter holds 10.

| Target | Host channels |
| ------ | ------------- |
| ESP32-S2 | 8 |
| ESP32-S3 | 8 |
| ESP32-H4 | 8 |
| ESP32-P4 | 16 on the high-speed controller this example selects. The full-speed controller has 8. |
| ESP32-S31 | 16 |

ESP32-S2, ESP32-S3, and ESP32-H4 have 8 channels, short of the 10 or 11 this set holds. ESP32-P4's high-speed controller and ESP32-S31 have 16.

The CDC-ACM driver is notified of every new USB device. The callback enqueues the device when the descriptors identify a CDC-compliant function, either through a communications-class interface (`USB_CLASS_COMM`) or through an Interface Association Descriptor (IAD), and also when the VID is FTDI. The queued connect carries the address, interface, VID, and PID. The RX callback queues one command line on CR or LF. A mass-storage device is left closed.

## How to use example

### Hardware Required

* Development board with USB-OTG support.
* Follow instruction in [examples/peripherals/usb/README.md](../../README.md) for specific hardware setup.

### Configure the project

```
idf.py menuconfig
```

Under **Example Configuration**:

* **APP Quit button GPIO pin** - GPIO pin number used for the BOOT/quit action. Change this when the board button or test wiring does not use the target default listed above.

### Build and Flash

Build, flash, and run monitor:

```
idf.py -p PORT flash monitor
```

### Command terminal

`idf.py monitor` is the console log. Commands are typed on the serial port of the USB-UART crossed to the adapter that logged `CDC opened`. `ftdi_vcp_open()` sets that FTDI link to 115200 8N1 and leaves flow control off, so open the crossed port at the same rate with DTR and RTS held off. `PORT` here is that second serial device, a different node from the console port. `python` below is the interpreter from `. ./export.sh`: that environment provides `serial.tools.miniterm`.

```
python -m serial.tools.miniterm PORT 115200 --dtr 0 --rts 0 --echo
```

Type one command from the table above and press Enter. When the CDC device opens, the terminal prints `multi_class example connected. Type help.` Quit this terminal with `Ctrl+]`.

## Example Output

Startup logs:

```
I (305) main_task: Started on CPU0
I (315) main_task: Calling app_main()
I (315) multi_class: USB multi_class example
I (325) multi_class: USB Host Library installed with peripheral map 0x1 fsls_only=1
I (335) multi_class: Installing HID driver
I (345) multi_class: Installing MSC driver
I (355) multi_class: Installing CDC driver
I (365) multi_class: Class drivers installed, entering shared client-event loop
I (375) multi_class: Press BOOT to close devices and uninstall the USB host
```

Connect logs:

```
I (2145) multi_class: HID opened: addr=2 iface=0 proto=1 sub_class=1
I (5320) multi_class: MSC mounted: addr=3 path=/usb0
I (8740) multi_class: CDC opened: addr=4 vid=0x0403
```

Disconnect logs:

```
I (12240) multi_class: HID closed
I (14510) multi_class: MSC closed
```
