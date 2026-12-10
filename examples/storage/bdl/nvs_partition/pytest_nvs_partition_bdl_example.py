# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def _expect_example_flow(dut: Dut) -> None:
    dut.expect('example: Partition BDL: ', timeout=90)
    dut.expect('example: NVS initialized', timeout=90)
    dut.expect('example: Wrote restart_counter=1', timeout=90)
    dut.expect('example: Read restart_counter=1', timeout=90)
    dut.expect('example: BDL stack destroyed', timeout=90)


@pytest.mark.generic
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_nvs_partition_bdl(dut: Dut) -> None:
    dut.serial.erase_partition('nvs')
    dut.serial.hard_reset()
    _expect_example_flow(dut)


# SPI flash only — QEMU emulates it, so this config can run without a board.
@pytest.mark.qemu
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_nvs_partition_bdl_qemu(dut: Dut) -> None:
    _expect_example_flow(dut)
