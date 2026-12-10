# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def _expect_example_flow(dut: Dut) -> None:
    dut.expect('example: SDMMC BDL: ', timeout=90)
    dut.expect('example: Generic-partition BDL: ', timeout=90)
    dut.expect('example: FAT volume mounted at ', timeout=90)
    dut.expect('example: File written', timeout=90)
    dut.expect("example: Read from file: 'Hello from FatFS over an SD slice!'", timeout=90)
    dut.expect('example: BDL stack destroyed', timeout=90)


@pytest.mark.sdcard_sdmode
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_fatfs_sdmmc_gpart_bdl(dut: Dut) -> None:
    _expect_example_flow(dut)
