# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Identify the chips behind FT2232 PAD JTAG adapters with the detector shipped with openocd-esp32."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from contextlib import suppress
from pathlib import Path
from typing import NamedTuple

import psutil

DETECTOR = 'esp_detect_config.py'
CONFIG = 'esp-config.json'
FTDI = 'ftdi'
FT2232H_VID_PID = '0x0403 0x6010'
# The detector starts one OpenOCD per adapter, one after another, waits up to 5 s for each to accept the TCL
# connection, and gives each command 3 s. A run that exceeds the budget loses every adapter, so it is per adapter.
TIMEOUT = 20
POLL_INTERVAL = 0.1
OPENOCD_RUNNING = 'another OpenOCD instance is running'
# The detector's sys.exit(-1), as POSIX and Windows report it
OPENOCD_RUNNING_EXIT_CODES = (255, 4294967295)


class JtagAdapter(NamedTuple):
    target: str
    location: str
    serial_number: str | None


class DetectorError(Exception):
    pass


class OpenOcdRunningError(Exception):
    pass


def detect(adapter_count: int) -> list[JtagAdapter]:
    """Run the detector once for the `adapter_count` FT2232 adapters listed and return those it found, one per USB
    location."""
    openocd = shutil.which('openocd')
    if not openocd:
        raise DetectorError(f'{DETECTOR} from openocd-esp32 not found')
    scripts = os.environ.get('OPENOCD_SCRIPTS') or os.path.join(
        os.path.dirname(os.path.realpath(openocd)), '..', 'share', 'openocd', 'scripts'
    )
    detector = os.path.join(scripts, '..', 'espressif', 'tools', DETECTOR)
    config = os.path.join(scripts, CONFIG)
    if not (os.path.isfile(detector) and os.path.isfile(config)):
        raise DetectorError(f'{DETECTOR} from openocd-esp32 not found')

    with tempfile.TemporaryDirectory() as tmp:
        report_file = os.path.join(tmp, 'report.json')
        ftdi_config = os.path.join(tmp, CONFIG)
        with open(ftdi_config, 'w', encoding='utf-8') as f:
            json.dump(_ft2232h_only(config, tmp), f)
        cmd = [sys.executable, detector, '-b', openocd, '-s', scripts, '-c', ftdi_config, '-o', report_file, '-d', '1']
        returncode, out, err = _run(cmd, TIMEOUT * adapter_count)

        if returncode in OPENOCD_RUNNING_EXIT_CODES or OPENOCD_RUNNING in out + err:
            raise OpenOcdRunningError(OPENOCD_RUNNING)
        try:
            with open(report_file, encoding='utf-8') as f:
                report = json.load(f)
        except (OSError, ValueError):
            text = err.strip() or out.strip()
            raise DetectorError(text.splitlines()[0].strip() if text else f'{DETECTOR} exited with {returncode}')

    boards = report.get('boards') if isinstance(report, dict) else None
    if not isinstance(boards, list) or not all(isinstance(board, dict) for board in boards):
        raise DetectorError(f'{DETECTOR} wrote a report of an unexpected shape')
    adapters: dict[str, JtagAdapter] = {}
    for board in boards:
        location = str(board.get('location') or '').removeprefix('usb://')
        if board.get('interface') == FTDI and location and board.get('target'):
            # The detector lists every board config of the target found; the first one stands for the adapter
            serial_number = board.get('serial_number')
            adapters.setdefault(
                location, JtagAdapter(str(board['target']), location, str(serial_number) if serial_number else None)
            )
    return list(adapters.values())


def _ft2232h_only(config: str, tmp: str) -> dict:
    """openocd-esp32's esp-config.json with only the FT2232H interface. The detector starts OpenOCD for every
    interface listed, and would open each USB-Serial/JTAG and ESP USB Bridge too. The FTDI interface config also
    matches FT232H, a UART bridge, which OpenOCD would open as well."""
    try:
        with open(config, encoding='utf-8') as f:
            document = json.load(f)
        ftdi = next((i for i in document['interfaces'] if i.get('id') == FTDI), None)
        if ftdi is None:
            raise ValueError(f'no {FTDI} interface')
        source = f'source [find interface/{ftdi["config_file"]}]'
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as e:
        raise DetectorError(f'cannot read {CONFIG} of openocd-esp32: {e}') from e
    interface_config = Path(tmp, 'esp_ft2232h.cfg')
    interface_config.write_text(f'{source}\nadapter usb vid_pid {FT2232H_VID_PID}\n', encoding='utf-8')
    # The detector joins the path to its interface directory: an absolute path replaces that directory
    return {**document, 'interfaces': [{**ftdi, 'config_file': interface_config.as_posix()}]}


def _run(cmd: list[str], timeout: int) -> tuple[int, str, str]:
    """Run the detector and return its exit code and output. Every process it started is stopped afterwards: an
    OpenOCD left running, after the timeout or by the detector itself, keeps its adapter open."""
    try:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding='utf-8', errors='replace')
    except OSError as e:
        raise DetectorError(f'cannot run {DETECTOR}: {e}') from e
    # Collected while the detector runs: a process whose parent exits leaves the tree
    started: dict[int, psutil.Process] = {}
    deadline = time.monotonic() + timeout
    try:
        while True:
            try:
                out, err = proc.communicate(timeout=POLL_INTERVAL)
                return proc.returncode, out, err
            except subprocess.TimeoutExpired:
                with suppress(psutil.Error):
                    started.update((p.pid, p) for p in psutil.Process(proc.pid).children(recursive=True))
                if time.monotonic() >= deadline:
                    break
    finally:
        # Children first, so that no OpenOCD keeps an adapter open
        for child in started.values():
            with suppress(psutil.Error):
                child.kill()
    proc.kill()
    # A process that has left the tree can still hold the pipes open: do not wait for it
    with suppress(subprocess.TimeoutExpired):
        proc.communicate(timeout=1)
    raise DetectorError(f'{DETECTOR} did not finish within {timeout} s')
