# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@idf_parametrize('target', ['esp32p4', 'esp32s31'], indirect=['target'])
def test_cache_arbiter_livelock(dut: Dut) -> None:
    dut.run_all_single_board_cases(timeout=180)
