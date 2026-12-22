# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import logging
import os.path
from typing import Any

import pexpect
import pytest
from pytest_embedded_idf import IdfDut


def _pair(host_target: str, slave_target: str) -> list[str]:
    host = os.path.join(os.path.dirname(__file__), 'host')
    slave = os.path.join(os.path.dirname(__file__), 'slave')
    return [
        f'{host}|{slave}',
        f'{host_target}|{slave_target}',
        'default|default',
    ]


def _expect_or_script_err(
    dut: IdfDut,
    pattern: str,
    step: str,
    timeout: int = 60,
    exact: bool = False,
) -> Any:
    try:
        if exact:
            return dut.expect_exact(pattern, timeout=timeout)
        return dut.expect(pattern, timeout=timeout)
    except pexpect.exceptions.TIMEOUT as exc:
        logging.error('[SCRIPT/HARNESS ERROR] Timed out during %s (expected %r)', step, pattern)
        pytest.fail(f'[SCRIPT/HARNESS ERROR] Timed out during {step} (expected {pattern!r}): {exc}')


def _check_restart(dut: tuple[IdfDut, IdfDut], expect_psram: bool, cycles: int = 10) -> None:
    expected_loc = 'psram' if expect_psram else 'internal'

    for cycle in range(cycles):
        _expect_or_script_err(
            dut[1],
            'SLAVE_READY',
            f'cycle {cycle + 1}/{cycles} waiting for slave ready',
            exact=True,
        )
        _expect_or_script_err(
            dut[0],
            'HOST_WAIT_SLAVE',
            f'cycle {cycle + 1}/{cycles} waiting for host ready',
            exact=True,
        )
        dut[0].write('G')

        armed = _expect_or_script_err(
            dut[0],
            r'(?:RESTART_ARMED buf=(0x[0-9a-fA-F]+) (psram|internal)|RESTART_SETUP_ERR: ([^\r\n]*))',
            f'cycle {cycle + 1}/{cycles} arming mid-transfer restart',
            timeout=30,
        )
        if armed.group(3) is not None:
            err_msg = armed.group(3).decode()
            logging.error(
                '[SCRIPT/SETUP ERROR] Cycle %d/%d pre-restart setup failed: %s',
                cycle + 1,
                cycles,
                err_msg,
            )
            pytest.fail(f'[SCRIPT/SETUP ERROR] Cycle {cycle + 1}/{cycles} pre-restart setup failed: {err_msg}')

        buf_addr = armed.group(1).decode()
        mem_loc = armed.group(2).decode()
        if mem_loc != expected_loc:
            logging.error(
                '[SCRIPT/SETUP ERROR] Cycle %d/%d wrong DMA buffer location: expected %s, got %s (%s)',
                cycle + 1,
                cycles,
                expected_loc,
                mem_loc,
                buf_addr,
            )
            pytest.fail(
                f'[SCRIPT/SETUP ERROR] Cycle {cycle + 1}/{cycles} expected {expected_loc} DMA buffer, '
                f'got {mem_loc} ({buf_addr})'
            )
        logging.info(
            '[cycle %d/%d] Mid-CMD53 restart armed (DMA buffer=%s in %s)',
            cycle + 1,
            cycles,
            buf_addr,
            mem_loc,
        )

        post = _expect_or_script_err(
            dut[0],
            r'(?:RESTART_SNAP cycle=(\d+) bytes=(\d+) fsm=(\d+) fifo=(\d+)'
            r'|RESTART_RESULT: (FAIL_[^\r\n]*)'
            r'|RESTART_SETUP_ERR: ([^\r\n]*))',
            f'cycle {cycle + 1}/{cycles} waiting for host reboot after mid-transfer esp_restart()',
            timeout=60,
        )
        if post.group(6) is not None:
            err_msg = post.group(6).decode()
            logging.error(
                '[SCRIPT/SETUP ERROR] Cycle %d/%d pre-restart trigger failed: %s',
                cycle + 1,
                cycles,
                err_msg,
            )
            pytest.fail(f'[SCRIPT/SETUP ERROR] Cycle {cycle + 1}/{cycles} pre-restart trigger failed: {err_msg}')
        if post.group(5) is not None:
            detail = post.group(5).decode()
            logging.error('[TARGET BUG REPRODUCED] Cycle %d/%d: %s', cycle + 1, cycles, detail)
            pytest.fail(f'[TARGET BUG REPRODUCED] Cycle {cycle + 1}/{cycles}: {detail}')

        snap_bytes = post.group(2).decode()
        snap_fsm = post.group(3).decode()
        snap_fifo = post.group(4).decode()
        logging.info(
            '[cycle %d/%d] Host rebooted from mid-transfer SW restart '
            '(bytes=%s, idmac_fsm=%s, fifo=%s); verifying post-restart SDMMC communication...',
            cycle + 1,
            cycles,
            snap_bytes,
            snap_fsm,
            snap_fifo,
        )

        _expect_or_script_err(
            dut[0],
            'HOST_WAIT_SLAVE_POST',
            f'cycle {cycle + 1}/{cycles} waiting for HOST_WAIT_SLAVE_POST',
            timeout=30,
            exact=True,
        )

        # Reset the slave so its SDIO block clears the interrupted CMD53 before
        # the rebooted host re-enumerates the bus and reads another 15 KiB packet.
        dut[1].write('R')
        _expect_or_script_err(
            dut[1],
            'SLAVE_READY',
            f'cycle {cycle + 1}/{cycles} waiting for slave ready after reset',
            timeout=30,
            exact=True,
        )
        dut[0].write('R')

        res = _expect_or_script_err(
            dut[0],
            r'(?:RESTART_RESULT: (PASS[^\r\n]*|CYCLE_PASS[^\r\n]*|FAIL_[^\r\n]*)'
            r'|RESTART_SETUP_ERR: ([^\r\n]*))',
            f'cycle {cycle + 1}/{cycles} waiting for post-restart SDMMC communication result',
            timeout=60,
        )
        if res.group(2) is not None:
            err_msg = res.group(2).decode()
            logging.error(
                '[SCRIPT/SETUP ERROR] Cycle %d/%d post-restart setup failed: %s',
                cycle + 1,
                cycles,
                err_msg,
            )
            pytest.fail(f'[SCRIPT/SETUP ERROR] Cycle {cycle + 1}/{cycles} post-restart setup failed: {err_msg}')

        outcome = res.group(1).decode()
        if outcome.startswith('FAIL_'):
            logging.error(
                '[TARGET BUG REPRODUCED] Cycle %d/%d post-restart SDMMC communication failed: %s '
                '(pre-restart snapshot: bytes=%s, idmac_fsm=%s, fifo=%s)',
                cycle + 1,
                cycles,
                outcome,
                snap_bytes,
                snap_fsm,
                snap_fifo,
            )
            pytest.fail(
                f'[TARGET BUG REPRODUCED] Cycle {cycle + 1}/{cycles} post-restart SDMMC communication failed: '
                f'{outcome} (pre-restart snapshot: bytes={snap_bytes}, idmac_fsm={snap_fsm}, fifo={snap_fifo})'
            )

        if outcome.startswith('PASS'):
            logging.info(
                '[TARGET TEST PASSED] All %d/%d mid-transfer restart cycles recovered cleanly (DMA buffer in %s): %s',
                cycle + 1,
                cycles,
                mem_loc,
                outcome,
            )
            return

        logging.info('[cycle %d/%d] Post-restart SDMMC communication OK (%s)', cycle + 1, cycles, outcome)
        # Reset the slave before the next restart cycle so its stream ring starts full.
        dut[1].write('R')

    logging.error('[SCRIPT/HARNESS ERROR] Completed %d cycles without receiving RESTART_RESULT: PASS', cycles)
    pytest.fail(f'[SCRIPT/HARNESS ERROR] Completed {cycles} cycles without receiving RESTART_RESULT: PASS')


@pytest.mark.sdio_master_slave
@pytest.mark.parametrize('count', [2], indirect=True)
@pytest.mark.parametrize('app_path, target, config', [_pair('esp32', 'esp32')], indirect=True)
def test_sdmmc_restart_esp32_esp32(dut: tuple[IdfDut, IdfDut]) -> None:
    _check_restart(dut, expect_psram=False)


@pytest.mark.sdio_multidev_32_c6
@pytest.mark.parametrize('count', [2], indirect=True)
@pytest.mark.parametrize('app_path, target, config', [_pair('esp32', 'esp32c6')], indirect=True)
def test_sdmmc_restart_esp32_esp32c6(dut: tuple[IdfDut, IdfDut]) -> None:
    _check_restart(dut, expect_psram=False)


@pytest.mark.sdio_multidev_32_c61
@pytest.mark.parametrize('count', [2], indirect=True)
@pytest.mark.parametrize('app_path, target, config', [_pair('esp32', 'esp32c61')], indirect=True)
def test_sdmmc_restart_esp32_esp32c61(dut: tuple[IdfDut, IdfDut]) -> None:
    _check_restart(dut, expect_psram=False)


@pytest.mark.sdio_multidev_p4_c5
@pytest.mark.parametrize('count', [2], indirect=True)
@pytest.mark.parametrize('app_path, target, config', [_pair('esp32p4', 'esp32c5')], indirect=True)
def test_sdmmc_restart_esp32p4_esp32c5(dut: tuple[IdfDut, IdfDut]) -> None:
    _check_restart(dut, expect_psram=True)
