# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import os
import sys
import time

import pytest

_CONSOLE_DIR = os.path.normpath(
    os.path.join(os.path.dirname(__file__), '..', '..', 'peripherals', 'i2c', 'i2c_tps55288')
)
VDDBAT_APP_PATH = os.path.dirname(__file__)


@pytest.mark.tps55288
@pytest.mark.parametrize('count', [2], indirect=True)
@pytest.mark.parametrize('skip_autoflash', ['y'], indirect=True)
@pytest.mark.parametrize(
    'app_path, target, config',
    [
        (f'{_CONSOLE_DIR}|{VDDBAT_APP_PATH}', 'esp32p4|esp32h4', 'factory_test_board|default'),
        (f'{_CONSOLE_DIR}|{VDDBAT_APP_PATH}', 'esp32p4|esp32h21', 'factory_test_board|default'),
    ],
    indirect=True,
)
def test_vddbat_example(request: pytest.FixtureRequest, _fixture_classes_and_options, msg_queue, app) -> None:  # type: ignore[no-untyped-def]
    """Power an H4 or H21 board, drop below the VDDBAT threshold, then check recovery."""
    if _CONSOLE_DIR not in sys.path:
        sys.path.insert(0, _CONSOLE_DIR)
    from tps55288_supply import tps55288_close_dut
    from tps55288_supply import tps55288_open_dut
    from tps55288_supply import tps55288_supply

    console = None
    dut_board = None
    try:
        with tps55288_supply(app[0], app[1]):
            try:
                # Opening the console resets it, and boot leaves the output off.
                console = tps55288_open_dut(_fixture_classes_and_options[0], msg_queue[0], app[0])
                # Wait until this boot is reading commands before sending one.
                console.expect('Module supply path on', timeout=20)
                console.expect('tps55288>', timeout=20)
                console.write('vout 3300')
                console.expect('VOUT target 3300 mV', timeout=10)
                console.write('output on')
                console.expect_exact('Output enabled', timeout=10)
                time.sleep(1.0)
                dut_board = tps55288_open_dut(_fixture_classes_and_options[1], msg_queue[1], app[1])
                dut_board.expect('VDDBAT protection enabled, waiting for under voltage', timeout=20)
                # 2800 mV is below the ~2.96 V comparator and still high enough for the UART receiver.
                console.write('vout 2800')
                console.expect('VOUT target 2800 mV', timeout=10)
                dut_board.expect('VDDBAT under voltage, shutting down', timeout=20)
                # Hold the low rail so deep sleep starts before the voltage rises again.
                time.sleep(0.5)
                console.write('vout 3300')
                console.expect('VOUT target 3300 mV', timeout=10)
                dut_board.expect('SLEEP_WAKEUP', timeout=20)
                dut_board.expect('VDDBAT protection enabled, waiting for under voltage', timeout=20)
            finally:
                # Release both ports before the supply helper opens the controller again.
                tps55288_close_dut(dut_board)
                tps55288_close_dut(console)
    finally:
        # The report hook reads a list of opened boards after the test returns.
        request.node.funcargs['dut'] = [board for board in (console, dut_board) if board is not None]
