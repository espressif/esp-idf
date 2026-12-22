# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import json
import os
import subprocess
import sys
import time
from collections.abc import Sequence
from pathlib import Path
from types import SimpleNamespace
from typing import Any
from unittest import mock

import psutil
import pytest
import rich_click as click
from click.core import ParameterSource
from esp_pylib.logger import log
from esptool.util import FatalError
from serial.tools.list_ports_common import ListPortInfo

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))

from idf_py_actions import probe_boards_ext  # noqa: E402
from idf_py_actions.probe_boards import pad_jtag  # noqa: E402
from idf_py_actions.probe_boards import scan as scan_module  # noqa: E402
from idf_py_actions.probe_boards import serial_probe  # noqa: E402
from idf_py_actions.probe_boards.pad_jtag import DetectorError  # noqa: E402
from idf_py_actions.probe_boards.pad_jtag import JtagAdapter  # noqa: E402
from idf_py_actions.probe_boards.pad_jtag import OpenOcdRunningError  # noqa: E402
from idf_py_actions.probe_boards.report import render_json  # noqa: E402
from idf_py_actions.probe_boards.report import render_text  # noqa: E402
from idf_py_actions.probe_boards.scan import Connection  # noqa: E402
from idf_py_actions.probe_boards.scan import Report  # noqa: E402
from idf_py_actions.probe_boards.serial_probe import ProbeError  # noqa: E402
from idf_py_actions.tools import PropertyDict  # noqa: E402

IDF_PY = os.path.join(os.path.dirname(__file__), '..', 'idf.py')


def port(
    device: str, vid: int | None = None, pid: int | None = None, serial: str | None = None, location: str | None = None
) -> ListPortInfo:
    p = ListPortInfo(device, skip_link_detection=True)
    p.vid, p.pid, p.serial_number, p.location = vid, pid, serial, location
    return p


def cp210x(device: str, location: str | None = None, serial: str | None = None) -> ListPortInfo:
    return port(device, 0x10C4, 0xEA60, serial, location)


def ft2232(device: str, location: str | None, serial: str | None = None) -> ListPortInfo:
    return port(device, 0x0403, 0x6010, serial, location)


class Bus:
    """A fake USB bus: the listed ports, what the chip behind each port answers, and what the JTAG detector finds."""

    def __init__(
        self, ports: list[ListPortInfo], chips: dict[str, tuple] | None = None, jtag: Sequence | Exception = ()
    ) -> None:
        self.ports, self.chips, self.jtag = ports, chips or {}, jtag
        self.probed: list[str] = []
        self.detector_runs = 0
        self.adapters_listed: list[int] = []

    def _identify(self, p: ListPortInfo, connect_attempts: int) -> tuple:
        self.probed.append(p.device)
        if p.device not in self.chips:
            raise ProbeError(f"Could not open {p.device}, the port is busy or doesn't exist.")
        return self.chips[p.device]

    def _detect(self, adapter_count: int) -> list:
        self.detector_runs += 1
        self.adapters_listed.append(adapter_count)
        if isinstance(self.jtag, Exception):
            raise self.jtag
        return list(self.jtag)

    def scan(
        self, port: str | None = None, target_filter: str | None = None, probe_all: bool = False, no_jtag: bool = False
    ) -> Report:
        with (
            mock.patch('esp_pylib.serial_ports._comports', return_value=self.ports),
            mock.patch.object(scan_module, 'identify', self._identify),
            mock.patch.object(scan_module, 'detect_pad_jtag', self._detect),
        ):
            return scan_module.scan(port, target_filter, 2, probe_all, no_jtag)


def layout(report: Report) -> list[list[str]]:
    return [[c.port or c.type.upper() for c in b.connections] for b in report.boards]


# A macOS desk: ESP32 on a CP2102N; ESP-WROVER-KIT; ESP32-C6 on USB-Serial/JTAG with its UART on an ESP-Prog, whose
# JTAG goes to an ESP32-S2 also on a CP2102N; ESP32-P4 on USB-OTG in download mode; a Bluetooth serial port
DESK = [
    cp210x('/dev/cu.usbserial-11150', '1-1.1.5', '8ac80c545467ee118e86c8ab93cd958c'),
    ft2232('/dev/cu.usbserial-111600', '1-1.1.6'),
    ft2232('/dev/cu.usbserial-111601', '1-1.1.6'),
    port('/dev/cu.usbmodem111301', 0x303A, 0x1001, 'F0:F5:BD:01:86:20', '1-1.1.3'),
    ft2232('/dev/cu.usbserial-111200', '1-1.1.2'),
    ft2232('/dev/cu.usbserial-111201', '1-1.1.2'),
    cp210x('/dev/cu.usbserial-11110', '1-1.1.1', 'fe4a36f25bd6eb118850063644d319e3'),
    port('/dev/cu.usbmodem111701', 0x303A, 0x0012, '60:55:f9:fb:c3:25', '1-1.1.7'),
    port('/dev/cu.EarFunAirPro2'),
]
DESK_CHIPS = {
    '/dev/cu.usbserial-11150': ('esp32', '10:06:1c:98:29:8c', 'uart'),
    '/dev/cu.usbserial-111601': ('esp32', 'ac:67:b2:6d:50:a0', 'uart'),
    '/dev/cu.usbmodem111301': ('esp32c6', 'f0:f5:bd:01:86:20', 'usj'),
    '/dev/cu.usbserial-111201': ('esp32c6', 'f0:f5:bd:01:86:20', 'uart'),
    '/dev/cu.usbserial-11110': ('esp32s2', '60:55:f9:ec:e4:22', 'uart'),
    '/dev/cu.usbmodem111701': ('esp32p4', '60:55:f9:fb:c3:25', 'otg'),
}
DESK_JTAG = [JtagAdapter('esp32', '1-1.1.6', None), JtagAdapter('esp32s2', '1-1.1.2', None)]
DESK_TEXT = """\
6 board(s) identified.

esp32     MAC 10:06:1c:98:29:8c
  UART    /dev/cu.usbserial-11150

esp32     MAC ac:67:b2:6d:50:a0
  UART    /dev/cu.usbserial-111601   USB 1-1.1.6
  JTAG                               USB 1-1.1.6

esp32c6   MAC f0:f5:bd:01:86:20
  USJ     /dev/cu.usbmodem111301
  UART    /dev/cu.usbserial-111201   USB 1-1.1.2

esp32p4   MAC 60:55:f9:fb:c3:25
  OTG     /dev/cu.usbmodem111701

esp32s2   MAC 60:55:f9:ec:e4:22
  UART    /dev/cu.usbserial-11110

esp32s2
  JTAG                               USB 1-1.1.2

1 other serial port was not probed (unknown vendor): --all lists it, --probe-all probes it."""

LINUX_PROG = [ft2232('/dev/ttyUSB0', '1-1.4:1.0'), ft2232('/dev/ttyUSB1', '1-1.4:1.1')]
PROG_JTAG = JtagAdapter('esp32', '1-1.4', None)
ESP32 = ('esp32', '24:6f:28:aa:bb:cc', 'uart')
MAC = 'f0:f5:bd:01:86:20'
C6 = ('esp32c6', MAC, 'uart')


def test_desk_report() -> None:
    bus = Bus(DESK, DESK_CHIPS, DESK_JTAG)
    report = bus.scan()
    assert render_text(report, show_all=False).plain == DESK_TEXT
    assert '/dev/cu.usbserial-111600' not in bus.probed and '/dev/cu.usbserial-111200' not in bus.probed
    assert '/dev/cu.EarFunAirPro2' not in bus.probed
    assert bus.adapters_listed == [2]

    data = json.loads(render_json(report))
    assert list(data) == ['schema_version', 'targets', 'unidentified_ports', 'metadata']
    assert data['schema_version'] == 1
    assert data['metadata'] == {'ports_scanned': 9, 'connect_attempts': 2}
    assert data['targets'][1] == {
        'target': 'esp32',
        'preview': False,
        'mac': 'ac:67:b2:6d:50:a0',
        'connections': [
            {
                'type': 'uart',
                'probe_status': 'identified',
                'port': '/dev/cu.usbserial-111601',
                'usb_location': '1-1.1.6',
                'adapter': 'ft2232',
                'channel': 'B',
            },
            {
                'type': 'jtag',
                'probe_status': 'identified',
                'usb_location': '1-1.1.6',
                'adapter': 'ft2232',
                'channel': 'A',
            },
        ],
    }
    assert data['targets'][5]['mac'] is None
    assert data['unidentified_ports'] == [{'type': 'unknown', 'probe_status': 'not_probed', 'port': DESK[-1].device}]
    entries = [c for t in data['targets'] for c in t['connections']] + data['unidentified_ports']
    assert list(entries[0]) == ['type', 'probe_status', 'port', 'serial_number', 'usb_location']
    assert all(('port' in c) == (c['type'] != 'jtag') and None not in c.values() for c in entries)


def test_report_does_not_depend_on_enumeration_order() -> None:
    reversed_bus = Bus(DESK[::-1], DESK_CHIPS, DESK_JTAG[::-1])
    assert render_json(reversed_bus.scan()) == render_json(Bus(DESK, DESK_CHIPS, DESK_JTAG).scan())


def test_unknown_vendor_is_opened_only_on_request() -> None:
    bluetooth = port('/dev/cu.EarFunAirPro2')
    bus = Bus([bluetooth])
    assert bus.scan().unidentified_ports == [Connection('unknown', 'not_probed', port=bluetooth.device)]
    assert bus.probed == []
    for options in ({'probe_all': True}, {'port': bluetooth.device}):
        bus = Bus([bluetooth])
        bus.scan(**options)
        assert bus.probed == [bluetooth.device]


@pytest.mark.parametrize(
    'given, listed, opened',
    [('com3', 'COM3', 'COM3'), ('\\\\.\\COM10', 'COM10', 'COM10'), ('/dev/ttyusb0', '/dev/ttyUSB0', '/dev/ttyusb0')],
)
def test_port_names_compare_like_the_os(given: str, listed: str, opened: str) -> None:
    bus = Bus([cp210x(listed)])
    assert bus.scan(port=given).metadata['ports_scanned'] == 1
    assert bus.probed == [opened]


@pytest.mark.parametrize('probe_all', [False, True])
@pytest.mark.parametrize(
    'ports, channel_b',
    [
        (LINUX_PROG, '/dev/ttyUSB1'),
        (
            [ft2232('/dev/cu.usbserial-11401', '1-1.4'), ft2232('/dev/cu.usbserial-11400', '1-1.4')],
            '/dev/cu.usbserial-11401',
        ),
        # The Windows FTDI driver appends the channel letter to the EEPROM serial number and hides the location
        ([ft2232('COM9', None, 'FT9ABCDEB'), ft2232('COM10', None, 'FT9ABCDEA')], 'COM9'),
        (
            [
                ft2232('/dev/cu.usbserial-FT9ABCDEB1', '1-1.4', 'FT9ABCDEB'),
                ft2232('/dev/cu.usbserial-FT9ABCDEB0', '1-1.4', 'FT9ABCDEB'),
            ],
            '/dev/cu.usbserial-FT9ABCDEB1',
        ),
    ],
    ids=['linux', 'macos', 'windows', 'macos serial ending in B'],
)
def test_ft2232_channel_a_is_never_opened(ports: list, channel_b: str, probe_all: bool) -> None:
    bus = Bus(ports)
    report = bus.scan(probe_all=probe_all)
    assert bus.probed == [channel_b]
    assert [(c.type, c.channel, c.port, c.error) for c in report.unidentified_ports] == [
        ('jtag', 'A', None, 'no ESP chip found on the JTAG chain, or OpenOCD could not open the adapter'),
        ('uart', 'B', channel_b, f"Could not open {channel_b}, the port is busy or doesn't exist."),
    ]


def test_macos_adapters_sharing_a_serial_number_keep_channel_a_closed() -> None:
    # Without interface numbers, the channels of each adapter are paired by its USB location
    ports = [ft2232(f'/dev/cu.usbserial-PROG{i}', f'1-{i // 2 + 1}', 'PROG') for i in range(4)]
    jtag = [JtagAdapter('esp32', '1-1', 'PROG'), JtagAdapter('esp32', '1-2', 'PROG')]
    bus = Bus(ports, {'/dev/cu.usbserial-PROG1': ESP32}, jtag)
    report = bus.scan()
    assert sorted(bus.probed) == ['/dev/cu.usbserial-PROG1', '/dev/cu.usbserial-PROG3']
    assert layout(report) == [['/dev/cu.usbserial-PROG1', 'JTAG'], ['JTAG']]
    assert bus.adapters_listed == [2]


def test_esp_usb_bridge_is_a_uart_bridge() -> None:
    # ESP-Prog-2: its serial port reaches another chip over UART
    bus = Bus([port('/dev/ttyACM1', 0x303A, 0x1002)])
    assert [c.type for c in bus.scan().unidentified_ports] == ['uart']
    assert bus.probed == ['/dev/ttyACM1']


def test_port_naming_channel_a_reports_its_adapter() -> None:
    bus = Bus(LINUX_PROG, jtag=[PROG_JTAG])
    report = bus.scan(port='/dev/ttyUSB0')
    assert bus.probed == []
    assert layout(report) == [['JTAG']]
    # The adapter's location, as the detector reports it, not the one of the channel A port (1-1.4:1.0)
    assert report.boards[0].connections[0].usb_location == '1-1.4'


@pytest.mark.skipif(sys.platform == 'win32', reason='symlinks need privileges')
def test_port_given_by_symlink(tmp_path: Path) -> None:
    # udev: /dev/serial/by-id/... points to the /dev/ttyUSBn that pyserial lists
    devices = [os.path.realpath(tmp_path / f'ttyUSB{i}') for i in range(2)]
    link = tmp_path / 'usb-FTDI_Dual_RS232-HS-if01-port0'
    link.symlink_to(devices[1])
    bus = Bus([ft2232(devices[0], '1-1.4:1.0'), ft2232(devices[1], '1-1.4:1.1')], {devices[1]: ESP32}, [PROG_JTAG])
    assert layout(bus.scan(port=str(link))) == [[devices[1], 'JTAG']]
    assert bus.probed == [devices[1]]


def test_port_given_by_its_macos_tty_name() -> None:
    ports = [ft2232('/dev/cu.usbserial-11400', '1-1.4'), ft2232('/dev/cu.usbserial-11401', '1-1.4')]
    bus = Bus(ports, {'/dev/cu.usbserial-11401': ESP32}, [PROG_JTAG])
    with mock.patch.object(scan_module.sys, 'platform', 'darwin'):
        report = bus.scan(port='/dev/tty.usbserial-11401')
    assert layout(report) == [['/dev/cu.usbserial-11401', 'JTAG']]
    assert bus.probed == ['/dev/cu.usbserial-11401']


def test_ft2232_without_usable_identity_is_probed_as_uart() -> None:
    ports = [ft2232('COM3', None, '6'), ft2232('COM4', None, '6'), ft2232('COM5', None, 'ffffffff')]
    bus = Bus(ports)
    report = bus.scan()
    assert sorted(bus.probed) == ['COM3', 'COM4', 'COM5']
    assert {(c.type, c.channel) for c in report.unidentified_ports} == {('uart', None)}


@pytest.mark.parametrize(
    'jtag, chips, boards, unidentified',
    [
        ([PROG_JTAG], {'/dev/ttyUSB1': ESP32}, [['/dev/ttyUSB1', 'JTAG']], []),
        ([PROG_JTAG], {}, [['JTAG']], ['uart']),
        ([], {'/dev/ttyUSB1': ESP32}, [['/dev/ttyUSB1']], ['jtag']),
        ([], {}, [], ['jtag', 'uart']),
    ],
    ids=['both', 'jtag-only', 'uart-only', 'neither'],
)
def test_esp_prog_outcomes(jtag: list, chips: dict, boards: list, unidentified: list) -> None:
    report = Bus(LINUX_PROG, chips, jtag).scan()
    assert layout(report) == boards
    assert [c.type for c in report.unidentified_ports] == unidentified
    assert all(c.channel == 'B' for b in report.boards for c in b.connections if c.type == 'uart')


@pytest.mark.parametrize(
    'ports, chips, jtag, boards',
    [
        pytest.param(
            [port('/dev/ttyACM0', 0x303A, 0x1001, 'F0:F5:BD:01:86:20'), cp210x('/dev/ttyUSB0')],
            {'/dev/ttyACM0': ('esp32c6', None, 'usj'), '/dev/ttyUSB0': C6},
            [],
            [['/dev/ttyACM0', '/dev/ttyUSB0']],
            id='USJ serial is the MAC',
        ),
        pytest.param(
            [cp210x('/dev/ttyUSB0'), cp210x('/dev/ttyUSB1')],
            {'/dev/ttyUSB0': C6, '/dev/ttyUSB1': ('esp32c6', 'f0:f5:bd:01:86:21', 'uart')},
            [],
            [['/dev/ttyUSB0'], ['/dev/ttyUSB1']],
            id='two MACs',
        ),
        *[
            pytest.param(
                [port('/dev/ttyUSB0', 0x10C4, 0xEA70, serial), port('/dev/ttyUSB1', 0x10C4, 0xEA70, serial)],
                {'/dev/ttyUSB0': ('esp32', None, 'uart'), '/dev/ttyUSB1': ('esp32', None, 'uart')},
                [],
                [['/dev/ttyUSB0'], ['/dev/ttyUSB1']],
                id=f'dual UART bridge serial {serial!r}',
            )
            for serial in ('00B5A3F1', '0', '000000000000', 'ffffffff', '')
        ],
        pytest.param(
            [port('/dev/ttyACM0', 0x303A, 0x1001, 'F0:F5:BD:01:86:20')] + LINUX_PROG,
            {'/dev/ttyACM0': ('esp32c6', 'f0:f5:bd:01:86:20', 'usj')},
            [JtagAdapter('esp32c6', '1-1.4', None)],
            [['/dev/ttyACM0'], ['JTAG']],
            id='JTAG on the same model as an unrelated board',
        ),
        pytest.param(
            [ft2232(f'/dev/ttyUSB{i}', f'1-{i // 2 + 1}:1.{i % 2}', 'PROG') for i in range(4)],
            {'/dev/ttyUSB1': ESP32, '/dev/ttyUSB3': ('esp32', '24:6f:28:aa:bb:cd', 'uart')},
            [JtagAdapter('esp32', '1-1', 'PROG'), JtagAdapter('esp32', '1-2', 'PROG')],
            [['/dev/ttyUSB1', 'JTAG'], ['/dev/ttyUSB3', 'JTAG']],
            id='two adapters sharing a serial number',
        ),
        *[
            pytest.param(
                [ft2232(f'/dev/ttyUSB{i}', f'1-{i // 2 + 1}:1.{i % 2}', 'PROG') for i in range(4)],
                chips,
                [JtagAdapter('esp32', '1-1', 'PROG'), JtagAdapter('esp32', '1-2', 'PROG')],
                boards,
                id=f'two adapters sharing a serial number, {answers} UART answers',
            )
            for answers, chips, boards in (
                ('one', {'/dev/ttyUSB1': ESP32}, [['/dev/ttyUSB1', 'JTAG'], ['JTAG']]),
                ('no', {}, [['JTAG'], ['JTAG']]),
            )
        ],
        pytest.param(
            [
                cp210x('/dev/cu.usbmodem1', '1-1'),
                ft2232('/dev/cu.usbserial-11', '1-2'),
                ft2232('/dev/cu.usbserial-10', '1-2'),
            ],
            {'/dev/cu.usbmodem1': ('esp32s2', '60:55:f9:ec:e4:22', 'uart'), '/dev/cu.usbserial-11': C6},
            [JtagAdapter('esp32s2', '1-2', None)],
            [['/dev/cu.usbserial-11'], ['/dev/cu.usbmodem1'], ['JTAG']],
            id='adapter split across two models',
        ),
    ],
)
def test_grouping(ports: list, chips: dict, jtag: list, boards: list) -> None:
    assert layout(Bus(ports, chips, jtag).scan()) == boards


def test_failed_usj_joins_its_board_by_serial() -> None:
    ports = [port('/dev/ttyACM0', 0x303A, 0x1001, 'F0:F5:BD:01:86:20'), cp210x('/dev/ttyUSB0')]
    report = Bus(ports, {'/dev/ttyUSB0': C6}).scan()
    assert render_text(report, show_all=False).plain == (
        '1 board(s) identified.\n'
        '\n'
        'esp32c6   MAC f0:f5:bd:01:86:20\n'
        '  UART    /dev/ttyUSB0\n'
        "  USJ     /dev/ttyACM0               Could not open /dev/ttyACM0, the port is busy or doesn't exist."
    )


def test_ordering() -> None:
    ports = [cp210x('/dev/ttyUSB9', '1-1.9'), cp210x('/dev/ttyUSB2', '1-1.2'), cp210x('/dev/ttyUSB10', '1-1.10')]
    chips = {
        '/dev/ttyUSB9': ('esp32s3', '00:00:00:00:00:09', 'uart'),
        '/dev/ttyUSB2': ('esp32', '00:00:00:00:00:02', 'uart'),
        '/dev/ttyUSB10': ('esp32', '00:00:00:00:00:10', 'uart'),
    }
    report = Bus(ports + [cp210x('COM10'), cp210x('COM9')], chips).scan()
    assert layout(report) == [['/dev/ttyUSB2'], ['/dev/ttyUSB10'], ['/dev/ttyUSB9']]
    assert [c.port for c in report.unidentified_ports] == ['COM9', 'COM10']


def test_unidentified_keep_the_channels_of_one_adapter_together() -> None:
    def adapter(name: str, location: str) -> list[ListPortInfo]:
        return [ft2232(f'/dev/cu.usbserial-{name}0', location), ft2232(f'/dev/cu.usbserial-{name}1', location)]

    ports = [
        *adapter('11160', '1-1.1.6'),
        *adapter('11120', '1-1.1.2'),
        *adapter('11110', '1-1.1.10'),
        *adapter('11190', '1-1.1.9'),
        cp210x('/dev/cu.usbserial-11150'),
        port('/dev/cu.EarFunAirPro2'),
    ]
    # The UART channels at 1-1.1.9 and 1-1.1.10 reach chips, their JTAG channels reach nothing
    chips = {'/dev/cu.usbserial-111901': ESP32, '/dev/cu.usbserial-111101': C6}
    report = Bus(ports, chips).scan()
    assert [c.port or f'JTAG {c.usb_location}' for c in report.unidentified_ports] == [
        '/dev/cu.EarFunAirPro2',
        'JTAG 1-1.1.2',
        '/dev/cu.usbserial-111201',
        '/dev/cu.usbserial-11150',
        'JTAG 1-1.1.6',
        '/dev/cu.usbserial-111601',
        'JTAG 1-1.1.9',
        'JTAG 1-1.1.10',
    ]


def test_target_filter_removes_other_boards() -> None:
    bus = Bus([cp210x('/dev/ttyUSB0')], {'/dev/ttyUSB0': C6})
    report = bus.scan(target_filter='esp32s3')
    assert render_text(report, show_all=False).plain == '0 board(s) identified.'
    assert report.metadata['target_filter'] == 'esp32s3'
    assert [b.target for b in bus.scan(target_filter='esp32c6').boards] == ['esp32c6']
    assert 'target_filter' not in bus.scan().metadata


def test_openocd_running() -> None:
    bus = Bus(LINUX_PROG + [cp210x('/dev/ttyUSB2', '1-1.2')], {'/dev/ttyUSB2': C6}, OpenOcdRunningError())
    report = bus.scan()
    assert bus.probed == ['/dev/ttyUSB2']
    assert report.metadata == {
        'ports_scanned': 3,
        'connect_attempts': 2,
        'pad_jtag_skipped': 'another OpenOCD instance is running',
    }
    assert render_text(report, show_all=False).plain == (
        '1 board(s) identified.\n'
        '\n'
        'esp32c6   MAC f0:f5:bd:01:86:20\n'
        '  UART    /dev/ttyUSB2\n'
        '\n'
        'Unidentified:\n'
        '  JTAG                               USB 1-1.4 — not probed: another OpenOCD instance is running\n'
        '  UART    /dev/ttyUSB1               USB 1-1.4 — not probed: another OpenOCD instance is running'
    )


def test_detector_failure_still_probes_uart_channels() -> None:
    error = 'esp_detect_config.py from openocd-esp32 not found'
    bus = Bus(LINUX_PROG, {'/dev/ttyUSB1': ESP32}, DetectorError(error))
    report = bus.scan()
    assert bus.probed == ['/dev/ttyUSB1']
    assert report.metadata['pad_jtag_error'] == error
    assert [(c.type, c.probe_status, c.error) for c in report.unidentified_ports] == [('jtag', 'failed', error)]


@pytest.mark.parametrize('port_arg, runs', [(None, 1), ('/dev/ttyUSB1', 1), ('/dev/ttyUSB2', 0), ('/dev/ttyUSB9', 0)])
def test_detector_runs_once_and_only_when_an_ft2232_can_be_involved(port_arg: str | None, runs: int) -> None:
    bus = Bus(LINUX_PROG + [cp210x('/dev/ttyUSB2')])
    bus.scan(port=port_arg)
    assert bus.detector_runs == runs


@pytest.mark.parametrize(
    'ports, port_arg',
    [([cp210x('/dev/ttyUSB2')], None), ([ft2232('COM10', None, 'FT9ABCDEB')], 'COM10')],
    ids=['no FT2232 listed', 'FT2232 without location'],
)
def test_detector_does_not_run_for_nothing(ports: list, port_arg: str | None) -> None:
    bus = Bus(ports)
    bus.scan(port=port_arg)
    assert bus.detector_runs == 0


def test_no_jtag() -> None:
    bus = Bus(LINUX_PROG, {'/dev/ttyUSB1': ESP32}, [PROG_JTAG])
    report = bus.scan(no_jtag=True)
    assert bus.detector_runs == 0
    assert bus.probed == ['/dev/ttyUSB1']
    assert layout(report) == [['/dev/ttyUSB1']]
    assert [(c.type, c.probe_status, c.usb_location, c.error) for c in report.unidentified_ports] == [
        ('jtag', 'not_probed', '1-1.4', 'not probed: --no-jtag')
    ]


def test_port_reports_only_its_own_adapter() -> None:
    ports = [ft2232(f'/dev/ttyUSB{i}', f'1-{i // 2 + 1}:1.{i % 2}') for i in range(4)]
    jtag = [JtagAdapter('esp32', '1-1', None), JtagAdapter('esp32s3', '1-2', None)]
    assert [b.target for b in Bus(ports, jtag=jtag).scan().boards] == ['esp32', 'esp32s3']
    assert [b.target for b in Bus(ports, jtag=jtag).scan(port='/dev/ttyUSB3').boards] == ['esp32s3']


@pytest.mark.parametrize(
    'serial, adapter_serial, text',
    [
        (
            '6',
            None,
            '2 board(s) identified.\n'
            '\n'
            'esp32     MAC 24:6f:28:aa:bb:cc\n'
            '  UART    COM10\n'
            '\n'
            'esp32\n'
            '  JTAG                               USB 1-4',
        ),
        (
            'FT9ABCDEB',
            'FT9ABCDE',
            '1 board(s) identified.\n'
            '\n'
            'esp32     MAC 24:6f:28:aa:bb:cc\n'
            '  UART    COM10\n'
            '  JTAG                               USB 1-4',
        ),
    ],
    ids=['no EEPROM serial', 'EEPROM serial'],
)
def test_adapter_without_channel_a_port(serial: str, adapter_serial: str | None, text: str) -> None:
    # Windows: the WinUSB driver on channel A, channel B without location
    report = Bus(
        [ft2232('COM10', None, serial)], {'COM10': ESP32}, [JtagAdapter('esp32', '1-4', adapter_serial)]
    ).scan()
    assert report.metadata['ports_scanned'] == 2
    assert render_text(report, show_all=False).plain == text


def test_text_preview_long_path_and_hidden_ports() -> None:
    long_path = '/dev/cu.usbserial-0123456789abcdef'
    ports = [cp210x(long_path), port('/dev/cu.b'), port('/dev/cu.a')]
    report = Bus(ports, {long_path: ('esp32h4', 'aa:bb:cc:dd:ee:ff', 'uart')}).scan()
    assert render_text(report, show_all=False).plain == (
        '1 board(s) identified.\n'
        '\n'
        'esp32h4 (preview) MAC aa:bb:cc:dd:ee:ff\n'
        f'  UART    {long_path}\n'
        '\n'
        '2 other serial ports were not probed (unknown vendor): --all lists them, --probe-all probes them.'
    )
    assert render_text(report, show_all=True).plain.endswith(
        f'Unidentified:\n  UNKNOWN {"/dev/cu.a":<26} not probed\n  UNKNOWN {"/dev/cu.b":<26} not probed'
    )
    assert json.loads(render_json(report))['targets'][0]['preview'] is True


def test_text_without_ports() -> None:
    report = Bus([]).scan()
    assert render_text(report, show_all=True).plain == 'No serial ports found.'
    assert json.loads(render_json(report)) == {
        'schema_version': 1,
        'targets': [],
        'unidentified_ports': [],
        'metadata': {'ports_scanned': 0, 'connect_attempts': 2},
    }


def test_text_prints_port_names_as_they_are(capsys: pytest.CaptureFixture) -> None:
    # A name that reads as Rich markup is not interpreted
    log.print(render_text(Bus([cp210x('/dev/tty[0]')], {'/dev/tty[0]': C6}).scan(), show_all=False))
    assert '  UART    /dev/tty[0]' in capsys.readouterr().out.splitlines()


def esp_loader(chip: str = 'ESP32-C6', usb_mode: str | None = None) -> mock.Mock:
    esp = mock.Mock(CHIP_NAME=chip)
    esp.read_mac.return_value = tuple(bytes.fromhex(MAC.replace(':', '')))
    esp.get_usb_mode.return_value = usb_mode
    return esp


def fake_detect_chip(*results: object) -> mock.Mock:
    """A detect_chip that prints like esptool, then returns or raises the next of the results."""
    pending = iter(results)

    def fake(*args: object, **kwargs: object) -> object:
        log.print('Connecting...')
        result = next(pending)
        if isinstance(result, Exception):
            raise result
        return result

    return mock.Mock(side_effect=fake)


@pytest.mark.parametrize(
    'probed_port, usb_mode, conn_type',
    [
        (port('/dev/ttyACM0', 0x303A, 0x1001), 'USB-Serial/JTAG', 'usj'),
        (cp210x('/dev/ttyUSB0'), None, 'uart'),
        (port('/dev/ttyACM1', 0x303A, 0x1002), None, 'uart'),
    ],
    ids=['usj', 'uart bridge', 'esp usb bridge'],
)
def test_identify_connects_with_reset_and_resets_back(
    probed_port: ListPortInfo, usb_mode: str | None, conn_type: str, capsys: pytest.CaptureFixture
) -> None:
    esp = esp_loader(usb_mode=usb_mode)
    with mock.patch.object(serial_probe, 'detect_chip', fake_detect_chip(esp)) as detect:
        assert serial_probe.identify(probed_port, 3) == ('esp32c6', MAC, conn_type)
    detect.assert_called_once_with(probed_port.device, 115200, connect_mode='default-reset', connect_attempts=3)
    esp.hard_reset.assert_called_once()
    esp._port.close.assert_called_once()
    out, err = capsys.readouterr()
    assert out == '' and 'Connecting...' in err


def test_identify_leaves_otg_rom_in_download_mode_silently(capsys: pytest.CaptureFixture) -> None:
    esp = esp_loader('ESP32-P4', 'USB-OTG')
    with mock.patch.object(serial_probe, 'detect_chip', fake_detect_chip(esp)) as detect:
        assert serial_probe.identify(port('/dev/cu.usbmodem1', 0x303A, 0x0012), 2) == ('esp32p4', MAC, 'otg')
    assert detect.call_args.kwargs == {'connect_mode': 'no-reset', 'connect_attempts': 1}
    esp.hard_reset.assert_not_called()
    esp._port.close.assert_called_once()
    assert capsys.readouterr() == ('', '')


def test_identify_otg_application_falls_back_to_reset() -> None:
    esp = esp_loader('ESP32-S3', 'USB-OTG')
    detect = fake_detect_chip(FatalError('No serial data received.'), esp)
    with mock.patch.object(serial_probe, 'detect_chip', detect):
        serial_probe.identify(port('/dev/cu.usbmodem1', 0x303A, 0x4001), 2)
    assert [c.kwargs['connect_mode'] for c in detect.call_args_list] == ['no-reset', 'default-reset']
    esp.hard_reset.assert_called_once()


def test_identify_survives_unreadable_mac_and_failing_teardown() -> None:
    esp = esp_loader()
    esp.read_mac.side_effect = FatalError('Secure Download Mode is enabled')
    esp.hard_reset.side_effect = OSError('device disconnected')
    esp._port.close.side_effect = OSError('device disconnected')
    with mock.patch.object(serial_probe, 'detect_chip', fake_detect_chip(esp)):
        assert serial_probe.identify(cp210x('/dev/ttyUSB0'), 2) == ('esp32c6', None, 'uart')
    esp._port.close.assert_called_once()


@pytest.mark.parametrize(
    'pid, exception, error',
    [
        (
            None,
            FatalError('Failed to connect: No serial data received.\nFor troubleshooting steps visit: x'),
            'Failed to connect: No serial data received.',
        ),
        (None, OSError(), 'OSError'),
        (
            0x0012,
            FatalError('No serial data received.'),
            'No serial data received. The device is ESP32-P4 in download mode.',
        ),
        (
            0x4001,
            FatalError('No serial data received'),
            "No serial data received. The device is an application's USB serial (TinyUSB). "
            'Put the chip into download mode.',
        ),
        (
            0x1234,
            FatalError('No serial data received.'),
            'No serial data received. If the board runs an application over USB, put it into download mode.',
        ),
        (0x1002, FatalError('No serial data received.'), 'No serial data received.'),
    ],
)
def test_identify_failure_reports_one_line(pid: int | None, exception: Exception, error: str) -> None:
    probed_port = cp210x('/dev/ttyUSB0') if pid is None else port('/dev/cu.usbmodem1', 0x303A, pid)
    with mock.patch.object(serial_probe, 'detect_chip', side_effect=exception), pytest.raises(ProbeError) as e:
        serial_probe.identify(probed_port, 2)
    assert str(e.value) == error


FAKE_DETECTOR = """\
import json, os, signal, subprocess, sys, time
spec = json.loads(os.environ['FAKE_DETECTOR'])
if 'argv' in spec:
    with open(spec['argv'], 'w') as f:
        json.dump(sys.argv[1:], f)
if 'config' in spec:
    with open(sys.argv[sys.argv.index('-c') + 1]) as f:
        config = json.load(f)
    with open(config['interfaces'][0]['config_file']) as f, open(spec['config'], 'w') as copy:
        json.dump({'config': config, 'interface_config': f.read()}, copy)
if 'report' in spec:
    with open(sys.argv[sys.argv.index('-o') + 1], 'w') as f:
        f.write(spec['report'])
if 'left' in spec:
    # An OpenOCD that the detector does not stop: it has pipes of its own and outlives the detector
    left = subprocess.Popen(
        [sys.executable, '-c', 'import time; time.sleep(60)'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    )
    with open(spec['left'], 'w') as f:
        f.write(str(left.pid))
    time.sleep(0.5)
if 'child' in spec:
    child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])
    with open(spec['child'], 'w') as f:
        f.write(str(child.pid))
if 'escaped' in spec:
    # Its parent exits soon: it leaves the process tree, but keeps the inherited pipes open
    grandchild = f"import os, time; open({spec['escaped']!r}, 'w').write(str(os.getpid())); time.sleep(60)"
    parent = f'import subprocess, sys, time; subprocess.Popen([sys.executable, "-c", {grandchild!r}]); time.sleep(0.5)'
    subprocess.run([sys.executable, '-c', parent])
if 'child' in spec or 'escaped' in spec:
    time.sleep(60)
if spec.get('signal'):
    os.kill(os.getpid(), signal.SIGHUP)
sys.stdout.write(spec.get('stdout', ''))
sys.stderr.write(spec.get('stderr', ''))
sys.exit(spec.get('exit', 0))
"""


FTDI_INTERFACE = {'id': 'ftdi', 'config_file': 'ftdi/esp_ftdi.cfg', 'command': 'ftdi'}
ESP_CONFIG = {
    'version': 1,
    'interfaces': [
        FTDI_INTERFACE,
        {'id': 'esp_usb_jtag', 'config_file': 'esp_usb_jtag.cfg', 'command': 'espusbjtag'},
        {'id': 'esp_usb_bridge', 'config_file': 'esp_usb_bridge.cfg', 'command': 'espusbjtag'},
    ],
}


def stopped(pid_file: Path) -> bool:
    """Whether the process whose PID is in the file ends within 5 s. One still running is killed after the check,
    so that it does not outlive the test."""
    try:
        process = psutil.Process(int(pid_file.read_text()))
        process.wait(timeout=5)
    except psutil.NoSuchProcess:
        return True
    except psutil.TimeoutExpired:
        process.kill()
        return False
    return True


@pytest.fixture
def detector(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> SimpleNamespace:
    """An openocd-esp32 installation whose detector behaves as the keyword arguments of run() say."""
    openocd = tmp_path / 'bin' / 'openocd'
    scripts = tmp_path / 'share' / 'openocd' / 'scripts'
    tools = tmp_path / 'share' / 'openocd' / 'espressif' / 'tools'
    for directory in (openocd.parent, scripts, tools):
        directory.mkdir(parents=True)
    openocd.touch()
    (scripts / 'esp-config.json').write_text(json.dumps(ESP_CONFIG))
    (tools / 'esp_detect_config.py').write_text(FAKE_DETECTOR)
    monkeypatch.delenv('OPENOCD_SCRIPTS', raising=False)
    monkeypatch.setattr(pad_jtag.shutil, 'which', lambda name: str(openocd))

    def run(**spec: object) -> Any:
        monkeypatch.setenv('FAKE_DETECTOR', json.dumps(spec))
        return pad_jtag.detect(1)

    scripts_dir = os.path.join(os.path.dirname(os.path.realpath(openocd)), '..', 'share', 'openocd', 'scripts')
    return SimpleNamespace(run=run, openocd=str(openocd), scripts=scripts_dir, tmp=tmp_path)


def test_detector_report(detector: SimpleNamespace) -> None:
    boards = [
        {'name': 'ESP-WROVER-KIT 3.3V', 'target': 'esp32', 'interface': 'ftdi', 'location': 'usb://1-1.1.6'},
        {'name': 'ESP-WROVER-KIT 1.8V', 'target': 'esp32', 'interface': 'ftdi', 'location': 'usb://1-1.1.6'},
        {
            'name': 'ESP-PROG',
            'target': 'esp32s2',
            'interface': 'ftdi',
            'location': 'usb://1-1.1.2',
            'serial_number': 'PROGA1B2',
        },
        {'name': 'builtin USB-JTAG', 'target': 'esp32c6', 'interface': 'esp_usb_jtag', 'location': 'usb://1-1.1.3'},
        {'name': 'no location', 'target': 'esp32', 'interface': 'ftdi', 'location': ''},
    ]
    argv_file, config_file = detector.tmp / 'argv.json', detector.tmp / 'config.json'
    assert detector.run(report=json.dumps({'boards': boards}), argv=str(argv_file), config=str(config_file)) == [
        JtagAdapter('esp32', '1-1.1.6', None),
        JtagAdapter('esp32s2', '1-1.1.2', 'PROGA1B2'),
    ]
    argv = json.loads(argv_file.read_text())
    assert argv == ['-b', detector.openocd, '-s', detector.scripts, '-c', argv[5], '-o', argv[7], '-d', '1']
    # Only FT2232H: no USB-Serial/JTAG, ESP USB Bridge or FT232H is opened
    copy = json.loads(config_file.read_text())
    assert copy['config'] == {**ESP_CONFIG, 'interfaces': [{**FTDI_INTERFACE, 'config_file': mock.ANY}]}
    assert os.path.isabs(copy['config']['interfaces'][0]['config_file'])
    assert copy['interface_config'] == 'source [find interface/ftdi/esp_ftdi.cfg]\nadapter usb vid_pid 0x0403 0x6010\n'


@pytest.mark.parametrize(
    'content', ['not json', '[]', '{}', '{"interfaces": null}', '{"interfaces": [1]}', '{"interfaces": []}']
)
def test_detector_config_unreadable(detector: SimpleNamespace, content: str) -> None:
    with open(os.path.join(detector.scripts, 'esp-config.json'), 'w') as f:
        f.write(content)
    with pytest.raises(DetectorError, match='^cannot read esp-config.json of openocd-esp32: '):
        detector.run()


@pytest.mark.parametrize(
    'spec', [{'exit': -1}, {'stderr': 'CRITICAL: Looks like another OpenOCD instance is running!'}]
)
def test_detector_recognises_running_openocd(detector: SimpleNamespace, spec: dict) -> None:
    with pytest.raises(OpenOcdRunningError):
        detector.run(**spec)


@pytest.mark.parametrize(
    'spec, error',
    [
        (
            {'stderr': '\n  Traceback (most recent call last):\nboom', 'stdout': 'out'},
            'Traceback (most recent call last):',
        ),
        ({'stdout': 'first\nsecond', 'report': 'not json'}, 'first'),
        ({'exit': 3}, 'esp_detect_config.py exited with 3'),
        ({'report': '[]'}, 'esp_detect_config.py wrote a report of an unexpected shape'),
        ({'report': '{"boards": null}'}, 'esp_detect_config.py wrote a report of an unexpected shape'),
        ({'report': '{"boards": [null]}'}, 'esp_detect_config.py wrote a report of an unexpected shape'),
        pytest.param(
            {'signal': True},
            'esp_detect_config.py exited with -1',
            marks=pytest.mark.skipif(sys.platform == 'win32', reason='POSIX signals'),
        ),
    ],
)
def test_detector_errors(detector: SimpleNamespace, spec: dict, error: str) -> None:
    with pytest.raises(DetectorError) as e:
        detector.run(**spec)
    assert str(e.value) == error


def test_detector_not_found(detector: SimpleNamespace, monkeypatch: pytest.MonkeyPatch) -> None:
    os.remove(os.path.join(detector.scripts, 'esp-config.json'))
    with pytest.raises(DetectorError, match='^esp_detect_config.py from openocd-esp32 not found$'):
        detector.run()
    monkeypatch.setattr(pad_jtag.shutil, 'which', lambda name: None)
    with pytest.raises(DetectorError, match='^esp_detect_config.py from openocd-esp32 not found$'):
        detector.run()


def test_detector_timeout_kills_its_processes_and_returns(
    detector: SimpleNamespace, monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setattr(pad_jtag, 'TIMEOUT', 1)
    child_file, escaped_file = detector.tmp / 'child.pid', detector.tmp / 'escaped.pid'
    start = time.monotonic()
    with pytest.raises(DetectorError, match='^esp_detect_config.py did not finish within 1 s$'):
        detector.run(child=str(child_file), escaped=str(escaped_file))
    assert time.monotonic() - start < 10
    assert [stopped(child_file), stopped(escaped_file)] == [True, True]


def test_detector_leaves_no_openocd_running(detector: SimpleNamespace) -> None:
    # The released detector can exit and leave an OpenOCD behind, which keeps its adapter open
    left_file = detector.tmp / 'left.pid'
    assert detector.run(report='{"boards": []}', left=str(left_file)) == []
    assert stopped(left_file)


OPTIONS = {o['names'][0]: o for o in probe_boards_ext.action_extensions({}, '')['actions']['probe-boards']['options']}


def test_options() -> None:
    target, param = OPTIONS['--target-filter']['type'], click.Option(['--target-filter'])
    ctx = click.Context(click.Command('probe-boards'))
    assert [target.convert(v, param, ctx) for v in ('ESP32-C6', 'esp32s31', 'esp32h4')] == [
        'esp32c6',
        'esp32s31',
        'esp32h4',
    ]
    for value in ('linux', 'esp32x9'):
        with pytest.raises(click.BadParameter):
            target.convert(value, param, ctx)
    attempts = OPTIONS['--connect-attempts']['type']
    assert attempts.convert('1', param, ctx) == 1
    with pytest.raises(click.BadParameter):
        attempts.convert('0', param, ctx)
    assert '--baud' not in {name for option in OPTIONS.values() for name in option['names']}


@pytest.mark.parametrize('source, note', [(ParameterSource.ENVIRONMENT, True), (ParameterSource.COMMANDLINE, False)])
def test_espport_limits_the_scan_to_its_port(
    capsys: pytest.CaptureFixture, source: ParameterSource, note: bool
) -> None:
    callback = probe_boards_ext.action_extensions({}, '')['actions']['probe-boards']['callback']
    ctx = mock.Mock(get_parameter_source=mock.Mock(return_value=source))
    report = Bus([]).scan()
    try:
        with mock.patch.object(scan_module, 'scan', return_value=report) as scan:
            callback(
                'probe-boards',
                ctx,
                PropertyDict(port='/dev/ttyUSB7'),
                json_option=True,
                target_filter=None,
                connect_attempts=2,
                probe_all=False,
                show_all=False,
                no_jtag=True,
            )
    finally:
        log.set_info_stream(None)
    assert scan.call_args.args == ('/dev/ttyUSB7', None, 2, False, True)
    out, err = capsys.readouterr()
    assert json.loads(out)['metadata']['ports_scanned'] == 0
    expected = 'ESPPORT is set, so only /dev/ttyUSB7 is probed. Unset ESPPORT to probe all ports.'
    assert (expected in ' '.join(err.split())) == note


def test_idf_py_probe_boards_outside_a_project(tmp_path: Path) -> None:
    # A port the OS does not list is probed alone: nothing real is opened and the detector does not run
    command = [sys.executable, IDF_PY, '-p', str(tmp_path / 'no-such-port'), 'probe-boards']
    env = dict(os.environ, IDF_COMPONENT_MANAGER='0')
    result = subprocess.run(command + ['--json'], cwd=tmp_path, env=env, capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    report = json.loads(result.stdout)
    assert report['metadata'] == {'ports_scanned': 1, 'connect_attempts': 2}
    assert [(p['type'], p['probe_status']) for p in report['unidentified_ports']] == [('unknown', 'failed')]

    result = subprocess.run(command, cwd=tmp_path, env=env, capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    lines = result.stdout.splitlines()
    assert lines[:2] == ['Executing action: probe-boards', '0 board(s) identified.']
    assert lines[-1] == 'Done'
