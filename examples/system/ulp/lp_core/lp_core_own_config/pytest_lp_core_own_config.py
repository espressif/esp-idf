# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded_idf.dut import IdfDut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@idf_parametrize('target', ['esp32c6'], indirect=['target'])
def test_lp_core_own_config(dut: IdfDut) -> None:
    # main/sensor/sdkconfig.defaults sets the sample rate in the sensor
    # program's own configuration.
    dut.expect(r'application: sensor samples at 100 Hz\r?\n')
    dut.expect(r'application: sensor buffer holds 100 samples\r?\n')
    # 0 + 1 + ... + 99, read from the buffer that sample_buffer.lf places.
    dut.expect(r'application: sensor checksum 4950\r?\n')
