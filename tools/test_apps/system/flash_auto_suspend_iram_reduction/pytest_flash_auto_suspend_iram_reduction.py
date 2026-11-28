# SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize
from pytest_embedded_idf.utils import soc_filtered_targets


@pytest.mark.flash_suspend
@idf_parametrize('config', ['default', 'rtc_clk'], indirect=['config'])
@idf_parametrize(
    'target,markers',
    [
        (
            target,
            (
                pytest.mark.temp_skip_ci(targets=['esp32h2'], reason='flash clock lose in startup'),  # TODO: IDF-15212
                pytest.mark.temp_skip_ci(targets=['esp32h21'], reason='lack of runners'),  # TODO: IDF-16185
                pytest.mark.temp_skip_ci(targets=['esp32h4'], reason='lack of runners'),  # TODO: IDFCI-11111
                pytest.mark.temp_skip_ci(
                    targets=['esp32s3'], reason='memprot split addr out of range (IRAM < 16KB)'
                ),  # TODO: IDF-16823
                pytest.mark.temp_skip_ci(targets=['esp32s31'], reason='lack of runners'),  # TODO: IDF-15531
            ),
        )
        for target in soc_filtered_targets('SOC_SPI_MEM_SUPPORT_AUTO_SUSPEND == 1')
    ],
    indirect=['target'],
)
def test_flash_auto_suspend_minimize_iram_usage(dut: Dut) -> None:
    dut.expect_exact('Hello World!', timeout=30)


@pytest.mark.flash_suspend
@idf_parametrize('config', ['esp32s3_low_iram'], indirect=['config'])
@idf_parametrize('target', ['esp32s3'], indirect=['target'])
def test_flash_auto_suspend_esp32s3_low_iram_memprot(dut: Dut) -> None:
    dut.expect_exact('ESP32-S3 low-IRAM memprot check passed', timeout=30)
    dut.expect_exact('Hello World!', timeout=30)
