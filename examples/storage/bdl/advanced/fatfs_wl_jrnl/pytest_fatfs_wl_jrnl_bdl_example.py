# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def _expect_example_flow(dut: Dut) -> None:
    dut.expect('example: Partition BDL: ', timeout=90)
    dut.expect('example: WL BDL: ', timeout=90)
    dut.expect('example: Journal BDL: ', timeout=90)
    dut.expect('example: FAT volume mounted at ', timeout=90)
    dut.expect('example: File written', timeout=90)
    dut.expect('example: Journal transaction committed', timeout=90)
    dut.expect("example: Read from file: 'Hello from FatFS over BDL journal!'", timeout=90)
    dut.expect('example: BDL stack destroyed', timeout=90)


@pytest.mark.generic
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_fatfs_wl_jrnl_bdl(dut: Dut) -> None:
    dut.serial.erase_partition('storage')
    dut.serial.hard_reset()
    _expect_example_flow(dut)


# SPI flash only — QEMU emulates it, so this config can run without a board.
@pytest.mark.qemu
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_fatfs_wl_jrnl_bdl_qemu(dut: Dut) -> None:
    _expect_example_flow(dut)
