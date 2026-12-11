# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def _expect_example_flow(dut: Dut) -> None:
    dut.expect('example: SDMMC BDL: ', timeout=90)
    # The shared sdcard_sdmode card already has a partition over 1–17 MiB.
    # The example must stop there instead of formatting that partition.
    # dut.expect() returns the re.Match, not the pattern index.
    matched = dut.expect(['example: Generic-partition BDL: ', 'slice overlaps partition'], timeout=90)
    if b'slice overlaps partition' in matched.group(0):
        return
    dut.expect('example: Journal BDL: ', timeout=90)
    dut.expect('example: FAT volume mounted at ', timeout=90)
    dut.expect('example: File written', timeout=90)
    dut.expect('example: Journal transaction committed', timeout=90)
    dut.expect("example: Read from file: 'Hello from journaled FatFS on an SD slice!'", timeout=90)
    dut.expect('example: BDL stack destroyed', timeout=90)


@pytest.mark.sdcard_sdmode
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_fatfs_sdmmc_gpart_jrnl_bdl(dut: Dut) -> None:
    _expect_example_flow(dut)
