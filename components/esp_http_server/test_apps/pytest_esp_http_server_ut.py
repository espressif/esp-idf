# SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@idf_parametrize(
    'config,target',
    [
        ('default', 'supported_targets'),
        ('blocking', 'esp32s3'),  # dual core
        ('blocking', 'esp32c5'),  # single core
    ],
    indirect=['config', 'target'],
)
def test_esp_http_server(dut: Dut) -> None:
    dut.run_all_single_board_cases()
