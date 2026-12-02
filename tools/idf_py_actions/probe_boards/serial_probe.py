# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Identify the chip behind one serial port with the esptool ROM loader protocol."""

import io
import sys
from contextlib import redirect_stderr
from contextlib import redirect_stdout
from contextlib import suppress

from esp_pylib.constants import ESP_ROM_BAUD
from esp_pylib.constants import ESPRESSIF_VID
from esp_pylib.constants import USB_JTAG_SERIAL_PID
from esptool.cmds import detect_chip
from esptool.loader import ESPLoader
from esptool.targets import CHIP_DEFS
from serial.tools.list_ports_common import ListPortInfo

TINYUSB_PID = 0x4001
# ESP USB Bridge, e.g. ESP-Prog-2: a UART bridge to another chip, not the chip's own USB
ESP_USB_BRIDGE_PID = 0x1002
USB_MODE_TYPES = {'USB-Serial/JTAG': 'usj', 'USB-OTG': 'otg'}


class ProbeError(Exception):
    pass


def identify(port: ListPortInfo, connect_attempts: int) -> tuple[str, str | None, str]:
    """Return the target, base MAC and connection type of the chip behind the port, or raise ProbeError.

    esptool's progress output goes to stderr, so that stdout carries only the report.
    """
    otg = port.vid == ESPRESSIF_VID and port.pid not in (USB_JTAG_SERIAL_PID, ESP_USB_BRIDGE_PID)
    if otg:
        # A ROM already in download mode answers without a reset and is left there; anything else fails silently
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()), suppress(Exception):
            esp = detect_chip(port.device, ESP_ROM_BAUD, connect_mode='no-reset', connect_attempts=1)
            return _read_identity(esp, reset=False)
    with redirect_stdout(sys.stderr):
        try:
            esp = detect_chip(
                port.device, ESP_ROM_BAUD, connect_mode='default-reset', connect_attempts=connect_attempts
            )
            return _read_identity(esp, reset=True)
        except Exception as e:
            # Only the first line: esptool appends a troubleshooting footer
            lines = str(e).strip().splitlines()
            error = lines[0].strip() if lines else type(e).__name__
            raise ProbeError(f'{error.rstrip(".")}. {_otg_hint(port.pid)}' if otg else error) from e


def _read_identity(esp: ESPLoader, reset: bool) -> tuple[str, str | None, str]:
    try:
        try:
            mac = ':'.join(f'{b:02x}' for b in esp.read_mac())
        except Exception:  # e.g. secure download mode
            mac = None
        return esp.CHIP_NAME.lower().replace('-', ''), mac, USB_MODE_TYPES.get(esp.get_usb_mode(), 'uart')
    finally:
        # The identity is read: a failing reset or close (native USB re-enumerates) changes nothing
        if reset:
            with suppress(Exception):
                esp.hard_reset()
        with suppress(Exception):
            esp._port.close()


def _otg_hint(pid: int) -> str:
    # A ROM in download mode enumerates with its chip ID as the USB PID
    rom = next((chip.CHIP_NAME for chip in CHIP_DEFS.values() if chip.IMAGE_CHIP_ID == pid), None)
    if rom:
        return f'The device is {rom} in download mode.'
    if pid == TINYUSB_PID:
        return "The device is an application's USB serial (TinyUSB). Put the chip into download mode."
    return 'If the board runs an application over USB, put it into download mode.'
