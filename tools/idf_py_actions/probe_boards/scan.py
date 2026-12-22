# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Find the connected ESP boards: probe the serial ports and the PAD JTAG adapters, then group them by chip."""

import os
import re
import sys
from collections import defaultdict
from dataclasses import dataclass

from esp_pylib.constants import ESPRESSIF_VID
from esp_pylib.constants import USB_JTAG_SERIAL_PID
from esp_pylib.serial_ports import get_port_list
from serial.tools.list_ports_common import ListPortInfo

from idf_py_actions.probe_boards.pad_jtag import OPENOCD_RUNNING
from idf_py_actions.probe_boards.pad_jtag import DetectorError
from idf_py_actions.probe_boards.pad_jtag import OpenOcdRunningError
from idf_py_actions.probe_boards.pad_jtag import detect as detect_pad_jtag
from idf_py_actions.probe_boards.serial_probe import ESP_USB_BRIDGE_PID
from idf_py_actions.probe_boards.serial_probe import ProbeError
from idf_py_actions.probe_boards.serial_probe import identify

FTDI_VID = 0x0403
FT2232_PID = 0x6010
BRIDGE_VIDS = (FTDI_VID, 0x10C4, 0x1A86, 0x067B)  # FTDI, Silicon Labs, WCH, Prolific

IDENTIFIED = 'identified'
FAILED = 'failed'
NOT_PROBED = 'not_probed'

OPENOCD_NOTE = f'not probed: {OPENOCD_RUNNING}'

_COM_PORT = re.compile(r'(?:\\\\\.\\)?COM(\d+)', re.IGNORECASE)
_MAC = re.compile(r'(?:[0-9a-f]{2}:){5}[0-9a-f]{2}', re.IGNORECASE)
_INTERFACE = re.compile(r':\d+\.(\d+)$')
_TYPE_ORDER = {'usj': 0, 'uart': 1, 'otg': 2, 'jtag': 3}


@dataclass(frozen=True)
class Connection:
    # The fields up to `error` are the JSON keys, in their JSON order
    type: str
    probe_status: str
    port: str | None = None
    serial_number: str | None = None
    usb_location: str | None = None
    adapter: str | None = None
    channel: str | None = None
    error: str | None = None
    target: str | None = None
    mac: str | None = None


@dataclass(frozen=True)
class Board:
    target: str
    mac: str | None
    connections: list[Connection]


@dataclass(frozen=True)
class Report:
    boards: list[Board]
    unidentified_ports: list[Connection]
    metadata: dict


def port_key(name: str | None) -> tuple[int, str]:
    """Key to compare and sort port names: COM names by number, in any case and with or without the \\\\.\\ prefix;
    other paths as they are."""
    match = _COM_PORT.fullmatch(name or '')
    return (int(match[1]), '') if match else (-1, name or '')


def port_keys(name: str) -> set[tuple[int, str]]:
    """Keys of the names the OS may list the port under: also the target of a symlink (udev), and on macOS the
    call-up device of a /dev/tty.* name."""
    names = [name, os.path.realpath(name)] if os.path.islink(name) else [name]
    if sys.platform == 'darwin':
        names += [n.replace('/dev/tty.', '/dev/cu.', 1) for n in names]
    return {port_key(n) for n in names}


def location_base(location: str | None) -> str | None:
    """The USB device position, without the interface suffix of Linux (1-1.4:1.0 -> 1-1.4)."""
    return location.split(':')[0] if location else None


def _usable_serial(serial_number: str) -> bool:
    # Windows reports a PnP fragment such as '6' for every FTDI without an EEPROM serial
    return not serial_number.isdigit() and serial_number.lower() not in ('ffffffff', 'none', 'n/a')


def windows_channel(serial_number: str | None, location: str | None) -> str | None:
    """The channel letter that the Windows FTDI driver appends to the EEPROM serial number of an FT2232. That driver
    also hides the USB location, so a port with a location keeps its serial number as it is."""
    if location or not serial_number or not _usable_serial(serial_number) or serial_number[-1] not in 'AB':
        return None
    return serial_number[-1]


def adapter_identity(serial_number: str | None, location: str | None) -> str | None:
    if not serial_number or not _usable_serial(serial_number):
        return location_base(location)
    return serial_number[:-1] if windows_channel(serial_number, location) else serial_number


def is_ft2232(port: ListPortInfo) -> bool:
    return (port.vid, port.pid) == (FTDI_VID, FT2232_PID)


def usb_type(port: ListPortInfo) -> str:
    if port.vid in BRIDGE_VIDS or (port.vid, port.pid) == (ESPRESSIF_VID, ESP_USB_BRIDGE_PID):
        return 'uart'
    if port.vid == ESPRESSIF_VID:
        return 'usj' if port.pid == USB_JTAG_SERIAL_PID else 'otg'
    return 'unknown'


def ft2232_channels(bus: list[ListPortInfo]) -> dict[str, str]:
    """Map the device of each FT2232 port whose channel is known to 'A' (JTAG) or 'B' (UART)."""
    channels = {}
    adapters = defaultdict(list)
    for port in filter(is_ft2232, bus):
        interface = _INTERFACE.search(port.location or '')
        if interface:
            if int(interface[1]) < 2:
                channels[port.device] = 'AB'[int(interface[1])]
        elif letter := windows_channel(port.serial_number, port.location):
            channels[port.device] = letter
        elif identity := location_base(port.location) or adapter_identity(port.serial_number, port.location):
            adapters[identity].append(port.device)
    # Without interface numbers (macOS, Windows), the lower port of a pair is channel A; anything else is a guess
    for devices in adapters.values():
        if len(devices) == 2:
            channels.update(zip(sorted(devices, key=port_key), 'AB'))
    return channels


def scan(port: str | None, target_filter: str | None, connect_attempts: int, probe_all: bool, no_jtag: bool) -> Report:
    """Probe every port, or only `port`, which is probed even when the OS does not list it."""
    bus = get_port_list()
    candidates = bus
    jtag_locations = None
    if port is not None:
        keys = port_keys(port)
        candidates = [p for p in bus if port_key(p.device) in keys]
        candidates = candidates or [ListPortInfo(port, skip_link_detection=True)]
        # Only the adapter of the named port, so none for a port that is not an FT2232 or has no location (Windows)
        jtag_locations = {location_base(p.location) for p in candidates if is_ft2232(p) and p.location}
    channels = ft2232_channels(bus)

    adapters, jtag_error, openocd_running = [], None, False
    # OpenOCD opens every FT2232 it finds, and on Linux takes channel A from its serial driver
    ft2232_adapters = {location_base(p.location) or p.device for p in bus if is_ft2232(p)}
    if not no_jtag and ft2232_adapters and (jtag_locations is None or jtag_locations):
        try:
            adapters = detect_pad_jtag(len(ft2232_adapters))
        except OpenOcdRunningError:
            openocd_running = True
        except DetectorError as e:
            jtag_error = str(e)

    connections = []
    adapters_without_port = 0
    for adapter in adapters:
        if jtag_locations is not None and adapter.location not in jtag_locations:
            continue
        same_location = [p for p in bus if is_ft2232(p) and location_base(p.location) == adapter.location]
        channel_a = next((p for p in same_location if channels.get(p.device) == 'A'), None)
        if channel_a:
            serial_number = channel_a.serial_number
        else:
            # No channel A port: WinUSB driver on Windows, or unbound by an OpenOCD session on Linux
            serial_number = adapter.serial_number or next(
                (p.serial_number for p in same_location if p.serial_number), None
            )
        connections.append(
            Connection(
                'jtag',
                IDENTIFIED,
                serial_number=serial_number or None,
                usb_location=adapter.location,
                adapter='ft2232',
                channel='A',
                target=adapter.target,
            )
        )
        adapters_without_port += channel_a is None
    reported_locations = {location_base(c.usb_location) for c in connections}

    for p in candidates:
        fields = dict(
            port=p.device,
            serial_number=p.serial_number or None,
            usb_location=p.location or None,
            adapter='ft2232' if is_ft2232(p) else None,
            channel=channels.get(p.device),
        )
        if fields['channel'] == 'A':
            # Channel A drives the JTAG pins: it is never opened as a serial port
            if location_base(p.location) in reported_locations:
                continue
            if jtag_error:
                status, error = FAILED, jtag_error
            elif openocd_running:
                status, error = NOT_PROBED, OPENOCD_NOTE
            elif no_jtag:
                status, error = NOT_PROBED, 'not probed: --no-jtag'
            else:
                status, error = FAILED, 'no ESP chip found on the JTAG chain, or OpenOCD could not open the adapter'
            # A JTAG row stands for the adapter: its location has no interface suffix, as the detector reports it
            jtag_fields = {**fields, 'port': None, 'usb_location': location_base(p.location)}
            connections.append(Connection('jtag', status, **jtag_fields, error=error))
        elif is_ft2232(p) and openocd_running:
            # The running OpenOCD may be using this adapter
            connections.append(Connection(usb_type(p), NOT_PROBED, **fields, error=OPENOCD_NOTE))
        elif port is not None or probe_all or p.vid in (ESPRESSIF_VID, *BRIDGE_VIDS):
            try:
                target, mac, conn_type = identify(p, connect_attempts)
            except ProbeError as e:
                connections.append(Connection(usb_type(p), FAILED, **fields, error=str(e)))
            else:
                connections.append(Connection(conn_type, IDENTIFIED, **fields, target=target, mac=mac))
        else:
            connections.append(Connection('unknown', NOT_PROBED, **fields))

    boards, unidentified = group_boards(connections)
    metadata: dict = {'ports_scanned': len(candidates) + adapters_without_port, 'connect_attempts': connect_attempts}
    if target_filter:
        boards = [b for b in boards if b.target == target_filter]
        metadata['target_filter'] = target_filter
    if openocd_running:
        metadata['pad_jtag_skipped'] = OPENOCD_RUNNING
    if jtag_error:
        metadata['pad_jtag_error'] = jtag_error
    return Report(boards, unidentified, metadata)


def group_boards(connections: list[Connection]) -> tuple[list[Board], list[Connection]]:
    """Group the connections that lead to one chip into a board, and return the boards and the other connections,
    both in report order."""
    identified = [c for c in connections if c.probe_status == IDENTIFIED]
    keys = [_identity_keys(c) for c in identified]
    targets, macs, locations = defaultdict(set), defaultdict(set), defaultdict(set)
    for c, conn_keys in zip(identified, keys):
        for key in conn_keys:
            targets[key].add(c.target)
            macs[key].update([c.mac] if c.mac else [])
            locations[key].update([location_base(c.usb_location)] if c.usb_location else [])
    # Two channels of one adapter on two chips, or two adapters sharing a serial number
    conflicting = {
        k for k in targets if k[0] == 'adapter' and max(len(targets[k]), len(macs[k]), len(locations[k])) > 1
    }

    groups: list[tuple[set, list[Connection]]] = []
    for c, conn_keys in zip(identified, keys):
        conn_keys = conn_keys - conflicting
        linked = [g for g in groups if g[0] & conn_keys]
        groups = [g for g in groups if not g[0] & conn_keys]
        groups.append((conn_keys.union(*(g[0] for g in linked)), [c, *(m for g in linked for m in g[1])]))

    unidentified: list[Connection] = []
    for c in connections:
        if c.probe_status == IDENTIFIED:
            continue
        mac = _serial_mac(c)
        group = next((g for g in groups if mac and ('mac', mac) in g[0]), None)
        (group[1] if group else unidentified).append(c)

    boards = []
    for _, members in groups:
        members = sorted(members, key=_connection_key)
        mac = next((c.mac for c in members if c.mac), None)
        boards.append(Board(next(c.target for c in members if c.target), mac, members))
    return sorted(boards, key=_board_key), _order_unidentified(unidentified)


def _order_unidentified(entries: list[Connection]) -> list[Connection]:
    """By port path, keeping the entries of one USB device together, JTAG first (the two channels of an FT2232).
    A JTAG entry with no serial port beside it comes last, by USB location."""
    devices: defaultdict[str | None, list[Connection]] = defaultdict(list)
    for c in entries:
        device = adapter_identity(c.serial_number, c.usb_location) if c.adapter else location_base(c.usb_location)
        devices[device or c.port].append(c)

    def device_key(members: list[Connection]) -> tuple:
        paths = [port_key(c.port) for c in members if c.port]
        return (0, min(paths), []) if paths else (1, (-1, ''), _location_key(members[0].usb_location))

    return [
        c
        for members in sorted(devices.values(), key=device_key)
        for c in sorted(members, key=lambda c: (c.type != 'jtag', port_key(c.port)))
    ]


def _serial_mac(c: Connection) -> str | None:
    """The USB serial number of a port that is not an FT2232, when it is the chip's MAC (native USB ports)."""
    if not c.adapter and c.serial_number and _MAC.fullmatch(c.serial_number):
        return c.serial_number.lower()
    return None


def _identity_keys(c: Connection) -> set[tuple[str, str]]:
    keys = {('mac', mac) for mac in (c.mac, _serial_mac(c)) if mac}
    if not c.adapter:
        return keys
    # An FT2232 serial number belongs to the adapter, not to the chip. Two adapters can share it, their USB locations
    # still tell them apart.
    identities = (adapter_identity(c.serial_number, c.usb_location), location_base(c.usb_location))
    return keys | {('adapter', identity) for identity in identities if identity}


def _connection_key(c: Connection) -> tuple:
    return (
        c.probe_status != IDENTIFIED,
        _TYPE_ORDER.get(c.type, len(_TYPE_ORDER)),
        port_key(c.port),
        c.usb_location or '',
    )


def _board_key(board: Board) -> tuple:
    location = next((c.usb_location for c in board.connections if c.usb_location), None)
    return board.target, _location_key(location), port_key(board.connections[0].port)


def _location_key(location: str | None) -> list[int]:
    """USB locations compare as numbers: 1-1.2 before 1-1.10, and no location first."""
    return [int(n) for n in re.findall(r'\d+', location or '')]
