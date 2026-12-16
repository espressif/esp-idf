| Supported Targets | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | -------- | -------- | -------- | -------- | --------- |

# USB TWAI Adapter Example

This example turns an ESP chip into a USB-CAN adapter that speaks the `gs_usb` wire protocol. After flashing, the board forwards frames between USB and the TWAI bus. CAN FD is enabled on chips that support TWAI FD.

How you use it on the host depends on the VID/PID set in menuconfig:

- A pair the Linux `gs_usb` driver claims (`1d50:606f`, `1209:2323`, `1cd2:606f`, `16d0:10b8`, `16d0:0f30`, `1209:ca01`) makes the kernel bind the device and create a SocketCAN interface such as `can0`. [can-utils](https://github.com/linux-can/can-utils) (`ip`, `candump`, `cansend`) is the usual way to bring that interface up and exchange frames. See [Use with SocketCAN](#use-with-socketcan).
- Any other pair, including the default Espressif `303a:4020`, is left unbound, so no `can0` appears. Use the [WebGS-USB](https://espressif.github.io/esp-twai-components/latest/tools/web_gsusb/) tool. See [Use from a browser](#use-from-a-browser).

## Hardware Required

- An ESP development board with USB device support and TWAI support.
- A TWAI FD capable chip is required for CAN FD operation.
- A TWAI transceiver, such as SN65HVD230 or TJA1050.
- A USB cable and jumper wires.

## Hardware Setup

Connect the ESP board to a TWAI transceiver:

```
ESP Pin       Transceiver    TWAI Bus
-------       -----------    --------
GPIO4 (TX) -> CTX
GPIO5 (RX) <- CRX
3.3V/5V    -> VCC
GND        -> GND
              TWAI_H      -> TWAI_H
              TWAI_L      -> TWAI_L
```

## Configure the Project

`idf.py menuconfig` → **USB TWAI Adapter**:

- USB vendor ID, default `0x303A` (Espressif)
- USB product ID, default `0x4020` (TinyUSB vendor-class PID)

Choose a pair from the Linux `gs_usb` table (`1d50:606f`, `1209:2323`, `1cd2:606f`, `16d0:10b8`, `16d0:0f30`, `1209:ca01`) when you want a SocketCAN node. Any other pair stays free for WebUSB; type the same two numbers into the WebGS-USB VID and PID fields.

TWAI pins stay in [usb_twai_adapter.h](main/usb_twai_adapter.h):

- TWAI TX GPIO: `GPIO4`
- TWAI RX GPIO: `GPIO5`

## Build and Flash

```bash
idf.py -p PORT flash monitor
```

## Use with SocketCAN

This path applies when the configured VID/PID is one the in-tree `gs_usb` driver recognizes. Plug the board into a Linux host on the chip's native USB device port. The kernel binds the device and creates a SocketCAN node, so the usual can-utils commands apply.

Confirm the device enumerates. `1d50:606f` is the OpenMoko candleLight ID and one of the pairs in the driver table:

```bash
lsusb
# Bus 001 Device 011: ID 1d50:606f OpenMoko, Inc. Geschwister Schneider CAN adapter
```

Then check that a CAN interface appears:

```bash
ip link show
```

Bring the interface up, then use standard SocketCAN tools:

```bash
sudo ip link set can0 up type can bitrate 500000 dbitrate 2000000 fd on
candump can0
cansend can0 123##1DEADBEEF
```

For classic CAN only, omit the FD options:

```bash
sudo ip link set can0 up type can bitrate 500000
```

Monitor CAN frame transactions:

```bash
candump can0 -ex
```

Which prints the frames you have sent or received (TX/RX shows the direction):

```
~$ candump can0 -ex
    can0  TX B -  123  [04]  DE AD BE EF
    can0  RX - -  0B7  [04]  60 88 DE 53
    can0  RX - -  09D  [16]  8B A9 E4 1E 2E 07 13 58 8B A9 E4 1E 2E 07 13 58
```

Or monitor the same traffic in Wireshark. It shows both sent frames and their echoes:

![Wireshark CAN0 capture](wireshark_can0_snap.png)

Bring the interface down when finished:

```bash
sudo ip link set can0 down
```

## Use from a browser

This path applies to every other VID/PID, including the default `303a:4020`. The kernel does not create a SocketCAN node. Use [WebGS-USB](https://espressif.github.io/esp-twai-components/latest/tools/web_gsusb/) instead.

Plug the board into the chip's native USB device port. `lsusb` shows the VID/PID from menuconfig (the defaults are `303a:4020`).

Only open [WebGS-USB](https://espressif.github.io/esp-twai-components/latest/tools/web_gsusb/) in Chromium-based browser browsers (e.g., Chrome, Edge), type that VID and PID next to `Connect` button, and connect the device.
