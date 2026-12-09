# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
"""Flash helper for the ESP32-P4 TPS55288 console.

Call ``tps55288_supply`` around the test body.
It flashes this example while VOUT is off, enables 3.3 V, flashes the other board.
And turns VOUT off after the serial ports close.
The test then opens the console, sends ``vout`` and ``output on``, and opens the other board.
"""

import json
import logging
import os
import re
import select
import signal
import subprocess
import sys
import time
from collections.abc import Iterator
from contextlib import contextmanager

import serial
from pytest_embedded.dut import Dut
from pytest_embedded.dut_factory import dut_gn
from pytest_embedded.dut_factory import serial_gn
from pytest_embedded.log import MessageQueue
from pytest_embedded.utils import ClassCliOptions
from pytest_embedded_idf.app import IdfApp

_SERIAL_PORT = re.compile(r'Serial port (\S+)')


def _esptool_flash(build_dir: str, timeout: float = 180) -> str:
    """Flash a prebuilt directory with esptool and return the serial port it used."""
    # Other pytest cases flash through IdfSerial.flash(), which calls esptool on a port the dut fixture already opened.
    # This test cannot use that fixture, because the DUT must stay unpowered until the controller enables VOUT.
    # idf.py flash builds first, and the target-test image has no cmake.
    # Run esptool on the prebuilt flasher_args.json, which is the same write-flash input the fixture uses.
    # Read the port from esptool's log, because no serial port is open yet.
    args_path = os.path.join(build_dir, 'flasher_args.json')
    with open(args_path, encoding='utf-8') as file:
        flasher_args = json.load(file)
    extra = flasher_args['extra_esptool_args']
    cmd = [
        sys.executable,
        '-m',
        'esptool',
        '--chip',
        str(extra['chip']),
        '-b',
        os.environ.get('ESPBAUD', '460800'),
        '--before',
        str(extra.get('before', 'default_reset')),
        '--after',
        str(extra.get('after', 'hard_reset')),
    ]
    if extra.get('stub') is False:
        cmd.append('--no-stub')
    # Omit -p so esptool walks the serial ports and keeps the one whose chip matches this build.
    cmd.append('write-flash')
    cmd.extend(str(item) for item in flasher_args.get('write_flash_args', []))
    flash_files = sorted(
        ((offset, name) for offset, name in flasher_args['flash_files'].items() if offset),
        key=lambda item: int(item[0], 0),
    )
    for offset, name in flash_files:
        cmd.append(str(offset))
        cmd.append(os.path.join(build_dir, name))
    logging.info('Flashing %s', build_dir)
    env = os.environ.copy()
    env['PYTHONUNBUFFERED'] = '1'
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
        start_new_session=True,
        env=env,
    )
    lines: list[str] = []
    deadline = time.monotonic() + timeout
    announced_port: str | None = None
    current_port: str | None = None
    try:
        assert proc.stdout is not None
        while time.monotonic() < deadline:
            readable, _, _ = select.select([proc.stdout], [], [], 1.0)
            if not readable:
                if proc.poll() is not None:
                    break
                continue
            line = proc.stdout.readline()
            if line == '' and proc.poll() is not None:
                break
            if not line:
                continue
            lines.append(line)
            logging.info('esptool: %s', line.rstrip())
            matched = _SERIAL_PORT.search(line)
            if matched:
                announced_port = matched.group(1).rstrip(':')
            # A failed attempt retries the same port, so keep the port only after the image is written.
            if 'Hash of data verified' in line:
                current_port = announced_port
        else:
            tail = ''.join(lines[-40:])
            raise RuntimeError(f'esptool timed out.\n{tail}')
    finally:
        if proc.poll() is None:
            os.killpg(proc.pid, signal.SIGTERM)
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait(timeout=5)
    if proc.returncode not in (0, None):
        tail = ''.join(lines[-40:])
        raise RuntimeError(f'esptool failed with exit code {proc.returncode}.\n{tail}')
    if current_port is None:
        tail = ''.join(lines[-40:])
        raise RuntimeError(f'esptool did not report a serial port.\n{tail}')
    return current_port


def _open_console(port: str) -> serial.Serial:
    """Open the console and let the app run. A plain open holds EN low on this board."""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    ser.open()
    # RTS pulls EN low through the auto-reset circuit. Pulse it, then release the chip.
    ser.rts = True
    time.sleep(0.1)
    ser.reset_input_buffer()
    ser.rts = False
    ser.dtr = False
    return ser


def _raw_commands(
    port: str, commands: list[str], replies: list[str], timeout: float = 20, settle_s: float = 0.0
) -> None:
    """Send commands before the pytest serial port is open. One open avoids a reset between them."""
    with _open_console(port) as ser:
        deadline = time.monotonic() + timeout
        buf = ''
        sent = False
        index = 0
        while time.monotonic() < deadline:
            buf += ser.read(256).decode('utf-8', errors='replace')
            if index == 0 and not sent and 'did not ACK' in buf:
                raise RuntimeError(buf.strip())
            # The prompt is printed when linenoise starts reading. Wait until this boot has reached it.
            ready = index > 0 or ('Module supply path on' in buf and 'tps55288>' in buf)
            if not sent and ready:
                logging.info('controller cmd: %s', commands[index])
                ser.write(f'{commands[index]}\n'.encode())
                sent = True
                buf = ''
                continue
            if sent and replies[index] in buf:
                index += 1
                if index == len(commands):
                    if settle_s > 0:
                        time.sleep(settle_s)
                    return
                sent = False
                buf = ''
                continue
            if sent and 'Command returned non-zero error code' in buf:
                raise RuntimeError(buf.strip())
        raise RuntimeError(f'TPS55288 did not accept {commands[index]}\n{buf[-500:]}')


def tps55288_output_on(port: str, mv: int = 3300, timeout: float = 20) -> None:
    """Program VOUT to ``mv`` and enable it. The controller boots with the output off."""
    _raw_commands(
        port,
        [f'vout {mv}', 'output on'],
        [f'VOUT target {mv} mV', 'Output enabled'],
        timeout=timeout,
        settle_s=1.0,
    )


def tps55288_output_off(port: str, timeout: float = 20) -> None:
    """Turn VOUT off so the next run starts with the DUT unpowered."""
    _raw_commands(port, ['output off'], ['Output disabled'], timeout=timeout)


def _wait_controller_ready(port: str, timeout: float = 20) -> None:
    """Reset the controller and wait until this boot has turned the output off."""
    with _open_console(port) as ser:
        deadline = time.monotonic() + timeout
        buf = ''
        while time.monotonic() < deadline:
            buf += ser.read(256).decode('utf-8', errors='replace')
            if 'did not ACK' in buf:
                raise RuntimeError(buf.strip())
            if 'Output disabled' in buf and 'tps55288>' in buf:
                return
        raise RuntimeError(f'TPS55288 controller was not ready.\n{buf[-500:]}')


def tps55288_flash_until_ready(app_path: str, build_dir: str, timeout: float = 180) -> str:
    """Flash the controller and block until it is ready with the output off. Return the port esptool used."""
    logging.info('Flashing controller %s', app_path)
    ctrl_port = _esptool_flash(build_dir, timeout=timeout)
    time.sleep(0.2)
    _wait_controller_ready(ctrl_port)
    return ctrl_port


def tps55288_flash_target(app_path: str, build_dir: str) -> None:
    """Flash the other board. VOUT must already be enabled."""
    logging.info('Flashing target %s', app_path)
    _esptool_flash(build_dir)


def tps55288_open_dut(options: ClassCliOptions, msg_queue: MessageQueue, app: IdfApp) -> Dut:
    """Open one flashed board. Opening the controller resets it and turns VOUT off."""
    opened = serial_gn(options, msg_queue, app)
    return dut_gn(options, None, None, app, opened, None, None)


def tps55288_close_dut(dut: Dut | None) -> None:
    """Release the serial port held by one board."""
    if dut is None:
        return
    _close_serial(getattr(dut, 'serial', None))


@contextmanager
def tps55288_supply(ctrl: IdfApp, target: IdfApp) -> Iterator[None]:
    """Flash the controller while VOUT is off, then power the target and flash it once."""
    # The other board has no supply until output on turns the converter on.
    if not ctrl.binary_path or not target.binary_path:
        raise RuntimeError('Build the controller and the target before running this test')
    ctrl_port = None
    powered = False
    try:
        ctrl_port = tps55288_flash_until_ready(ctrl.app_path, ctrl.binary_path)
        tps55288_output_on(ctrl_port, 3300)
        powered = True
        tps55288_flash_target(target.app_path, target.binary_path)
        yield
    finally:
        # The caller closes the serial ports before leaving this block.
        # Skip this when power-on failed, because boot already left the output off.
        if powered and ctrl_port is not None:
            tps55288_output_off(ctrl_port)


def _close_serial(obj: object) -> None:
    if obj is None:
        return
    try:
        obj.close()  # type: ignore[attr-defined]
    except AttributeError:
        obj.terminate()  # type: ignore[attr-defined]
