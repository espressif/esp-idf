# SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
from time import monotonic
from time import sleep

import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize
from serial import Serial
from serial import SerialException

UART_PORT = '/dev/ttyUSB0'
USB_SERIAL_JTAG_PORT = '/dev/ttyACM0'
SERIAL_TIMEOUT = 3


def open_usb_serial_jtag_port() -> Serial:
    deadline = monotonic() + SERIAL_TIMEOUT
    last_error = None

    while monotonic() < deadline:
        try:
            return Serial(USB_SERIAL_JTAG_PORT, timeout=SERIAL_TIMEOUT, write_timeout=SERIAL_TIMEOUT)
        except SerialException as error:
            last_error = error
        sleep(0.1)

    raise AssertionError(f'USB Serial/JTAG port is not available: {last_error}')


def drain_input_buffer(usj_port: Serial, quiet_period: float = 0.2, max_wait: float = 1.0) -> None:
    """Drain any early ROM boot logs buffered in the USJ TX FIFO."""
    prev_timeout = usj_port.timeout
    usj_port.timeout = quiet_period
    try:
        deadline = monotonic() + max_wait
        while monotonic() < deadline:
            if not usj_port.read(256):
                break
    finally:
        usj_port.timeout = prev_timeout


@pytest.mark.usj_device
@idf_parametrize('target', ['esp32c6'], indirect=['target'])
@idf_parametrize('port', [UART_PORT], indirect=['port'])
def test_usb_device_serial_echo_example(dut: Dut) -> None:
    dut.expect_exact('USB_SERIAL_JTAG init done')

    payloads = [
        b'hi, espressif\n',
        b'See you again!\n',
        b'Echo a very long buffer. Assume this buffer is very large and you can see whole buffer\n',
        b'64 bytes buffer:-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-.-\n',
    ]

    with open_usb_serial_jtag_port() as usj_port:
        drain_input_buffer(usj_port)
        for payload in payloads:
            assert usj_port.write(payload) == len(payload)
            echo = usj_port.read_until(b'\n', size=len(payload))
            assert echo == payload, f'Expected {payload!r}, got {echo!r}'
