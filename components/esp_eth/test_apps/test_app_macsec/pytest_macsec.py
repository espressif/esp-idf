# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded_idf import IdfDut
from pytest_embedded_idf.utils import idf_parametrize

MACSEC_CASES = {
    'MACsec IEEE 802.1AE known-answer vectors',
    'MACsec RX requires FCS to be stripped by the MAC driver',
    'MACsec Crypto and Integrity',
    'MACsec Packet Flow and Stats',
    'MACsec Replay and SecTAG Regressions',
    'MACsec Confidentiality Offsets and Explicit SCI',
    'MACsec directional SAs are independent',
    'MACsec Key Rotation and Thread Safety',
}


def run_macsec_cases(dut: IdfDut) -> None:
    # pytest-embedded treats an empty group selection as a pass, so make sure
    # every expected Unity case is in the firmware before running the group.
    discovered = {case.name for case in dut.test_menu if 'macsec' in case.groups}
    missing = MACSEC_CASES - discovered
    assert not missing, f'MACsec Unity tests missing from firmware: {sorted(missing)}'
    dut.run_all_single_board_cases(group='macsec', timeout=180)


@pytest.mark.generic
@idf_parametrize('target', ['esp32', 'esp32s31'], indirect=['target'])
def test_macsec(dut: IdfDut) -> None:
    run_macsec_cases(dut)


@pytest.mark.qemu
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_macsec_qemu(dut: IdfDut) -> None:
    run_macsec_cases(dut)
