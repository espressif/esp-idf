# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import os
import time

import pytest
from pytest_embedded import DutFactory

_CONSOLE_DIR = os.path.normpath(
    os.path.join(os.path.dirname(__file__), '..', '..', 'peripherals', 'i2c', 'i2c_tps55288')
)
VDDBAT_APP_PATH = os.path.dirname(__file__)


@pytest.mark.tps55288
@pytest.mark.parametrize('count', [2], indirect=True)
@pytest.mark.parametrize(
    'app_path, target, config',
    [
        (f'{_CONSOLE_DIR}|{VDDBAT_APP_PATH}', 'esp32p4|esp32h4', 'factory_test_board|default'),
        (f'{_CONSOLE_DIR}|{VDDBAT_APP_PATH}', 'esp32p4|esp32h21', 'factory_test_board|default'),
    ],
    indirect=True,
)
def test_vddbat_example(
    request: pytest.FixtureRequest,
    app_path: tuple[str, str],
    target: tuple[str, str],
    build_dir: tuple[str, str],
) -> None:
    """Power an H4 or H21 board, drop below the VDDBAT threshold, then check recovery."""
    console = DutFactory.create(
        embedded_services='idf,esp', app_path=app_path[0], target=target[0], build_dir=build_dir[0]
    )
    opened_duts = [console]
    # Keep the factory-created DUT logs visible to ESP-IDF's failure report hook.
    request.node.funcargs['dut'] = opened_duts

    console.expect_exact('Module supply path on', timeout=20)
    console.expect_exact('Output disabled', timeout=20)
    console.expect_exact('tps55288>', timeout=20)
    console.write('vout 3300')
    console.expect_exact('VOUT target 3300 mV', timeout=10)
    try:
        console.write('output on')
        console.expect_exact('Output enabled', timeout=10)
        time.sleep(1.0)
        # Create the DUT only after the TPS55288 has powered it.
        dut_board = DutFactory.create(
            embedded_services='idf,esp', app_path=app_path[1], target=target[1], build_dir=build_dir[1]
        )
        opened_duts.append(dut_board)
        dut_board.expect_exact('VDDBAT protection enabled, waiting for under voltage', timeout=20)
        # 2800 mV is below the ~2.96 V comparator and still high enough for the UART receiver.
        console.write('vout 2800')
        console.expect_exact('VOUT target 2800 mV', timeout=10)
        dut_board.expect_exact('VDDBAT under voltage, shutting down', timeout=20)
        # Hold the low rail so deep sleep starts before the voltage rises again.
        time.sleep(0.5)
        console.write('vout 3300')
        console.expect_exact('VOUT target 3300 mV', timeout=10)
        dut_board.expect_exact('SLEEP_WAKEUP', timeout=20)
        dut_board.expect_exact('VDDBAT protection enabled, waiting for under voltage', timeout=20)
    finally:
        # Turn off the supply before the factory releases the controller's serial port.
        console.write('output off')
        console.expect_exact('Output disabled', timeout=10)
