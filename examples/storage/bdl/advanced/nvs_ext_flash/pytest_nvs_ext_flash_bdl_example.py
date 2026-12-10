# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def _expect_example_flow(dut: Dut) -> None:
    dut.expect('example: Flash BDL: ', timeout=90)
    dut.expect('example: Generic-partition BDL: ', timeout=90)
    dut.expect('example: NVS initialized', timeout=90)
    dut.expect('example: Wrote restart_counter=1', timeout=90)
    dut.expect('example: Read restart_counter=1', timeout=90)
    dut.expect('example: BDL stack destroyed', timeout=90)


@pytest.mark.external_flash
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_nvs_ext_flash_bdl(dut: Dut) -> None:
    _expect_example_flow(dut)
