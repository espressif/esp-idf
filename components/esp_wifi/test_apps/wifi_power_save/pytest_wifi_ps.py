# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import pytest
from pytest_embedded_idf.unity_tester import CaseTester
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.two_duts
@pytest.mark.parametrize(
    'count, config',
    [
        (2, 'default'),
        (2, 'macbb'),
        (2, 'macbb_enhanced'),
    ],
    indirect=True,
)
@idf_parametrize(
    'target',
    ['esp32c5', 'esp32c6', 'esp32c61', 'esp32s31'],
    indirect=['target'],
)
def test_wifi_ps(case_tester: CaseTester) -> None:
    case_tester.run_all_cases()


@pytest.mark.two_duts
@pytest.mark.parametrize(
    'count, config',
    [
        (2, 'pd_top'),
        (2, 'pd_top_enhanced'),
    ],
    indirect=True,
)
@idf_parametrize(
    'target',
    ['esp32c6', 'esp32c61', 'esp32s31'],
    indirect=['target'],
)
def test_wifi_ps_pd_top(case_tester: CaseTester) -> None:
    case_tester.run_all_cases()


# ESP32-C5 TOP power-down needs chip rev >= v1.2. Those runners are marked esp32c5_rev1.
@pytest.mark.two_duts
@pytest.mark.esp32c5_rev1
@pytest.mark.parametrize(
    'count, config',
    [
        (2, 'pd_top'),
        (2, 'pd_top_enhanced'),
    ],
    indirect=True,
)
@idf_parametrize('target', ['esp32c5'], indirect=['target'])
def test_wifi_ps_pd_top_esp32c5_eco3(case_tester: CaseTester) -> None:
    case_tester.run_all_cases()
