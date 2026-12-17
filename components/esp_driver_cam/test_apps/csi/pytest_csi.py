# SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def _run_driver_cases(case_tester) -> None:  # type: ignore
    for case in case_tester.test_menu:
        if 'camera' in case.groups:
            continue
        case_tester.run_normal_case(case=case, reset=True)


@pytest.mark.generic
@pytest.mark.parametrize(
    'config',
    ['cache_safe', 'release', 'pm_enable'],
    indirect=True,
)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_csi_driver(case_tester) -> None:  # type: ignore
    _run_driver_cases(case_tester)


@pytest.mark.generic
@pytest.mark.esp32p4_rev1
@pytest.mark.parametrize('config', ['esp32p4_rev1'], indirect=True)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_csi_driver_esp32p4_rev1(case_tester) -> None:  # type: ignore
    _run_driver_cases(case_tester)


@pytest.mark.camera
@pytest.mark.ov5647
@pytest.mark.parametrize(
    'config',
    ['cache_safe', 'release'],
    indirect=True,
)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_csi_camera(dut: Dut) -> None:
    dut.run_all_single_board_cases()


@pytest.mark.camera
@pytest.mark.ov5647
@pytest.mark.esp32p4_rev1
@pytest.mark.parametrize('config', ['esp32p4_rev1'], indirect=True)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_csi_camera_esp32p4_rev1(dut: Dut) -> None:
    dut.run_all_single_board_cases()
