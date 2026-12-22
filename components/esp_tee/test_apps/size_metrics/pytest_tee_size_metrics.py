# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded_idf.dut import IdfDut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@pytest.mark.skip(reason='Build-only configuration used for size metrics')
@idf_parametrize('config,target', [('pl3', 'esp32c5'), ('pl2', 'esp32c6')], indirect=['config', 'target'])
def test_esp_tee_size_metrics_build_only(dut: IdfDut) -> None:
    pass
