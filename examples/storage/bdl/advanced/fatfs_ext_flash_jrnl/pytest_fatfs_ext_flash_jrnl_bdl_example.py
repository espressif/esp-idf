# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def _expect_example_flow(dut: Dut) -> None:
    dut.expect('example: Flash BDL: ', timeout=90)
    dut.expect('example: Generic-partition BDL: ', timeout=90)
    dut.expect('example: WL BDL: ', timeout=90)
    dut.expect('example: Journal BDL: ', timeout=90)
    dut.expect('example: FAT volume mounted at ', timeout=90)
    dut.expect('example: File written', timeout=90)
    dut.expect('example: Journal transaction committed', timeout=90)
    dut.expect("example: Read from file: 'Hello from journaled FatFS on extra flash!'", timeout=90)
    dut.expect('example: BDL stack destroyed', timeout=90)


@pytest.mark.external_flash
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_fatfs_ext_flash_jrnl_bdl(dut: Dut) -> None:
    _expect_example_flow(dut)
