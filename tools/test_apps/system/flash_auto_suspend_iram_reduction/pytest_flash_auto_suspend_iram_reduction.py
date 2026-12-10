# SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize
from pytest_embedded_idf.utils import soc_filtered_targets

DISABLED_TARGETS = {
    'esp32h2': 'flash clock lose in startup',  # TODO: IDF-15212
    'esp32h21': 'lack of runners',  # TODO: IDF-16185
    'esp32h4': 'lack of runners',  # TODO: IDFCI-11111
    'esp32s31': 'lack of runners',  # TODO: IDF-15531
}


@pytest.mark.flash_suspend
@idf_parametrize('config', ['default', 'rtc_clk'], indirect=['config'])
@idf_parametrize(
    'target,markers',
    [
        (
            target,
            (pytest.mark.disable_test(targets=[target], reason=DISABLED_TARGETS[target]),)
            if target in DISABLED_TARGETS
            else (),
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
