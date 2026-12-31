# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0

import pytest
from pytest_embedded_idf import IdfDut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic'], indirect=True)
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_sublayer_events(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_events', timeout=120)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic'], indirect=True)
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_sublayer_hooks(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_hooks', timeout=120)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic'], indirect=True)
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_sublayer_mtu(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_mtu', timeout=120)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['security_vlan'], indirect=True)
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_sublayer_security(dut: IdfDut) -> None:
    # Do not accept an empty Unity group as a successful security regression.
    security_cases = [case.name for case in dut.test_menu if 'sublayer_security' in case.groups]
    assert len(security_cases) >= 28, f'Expected 28 security Unity cases, found {len(security_cases)}'
    dut.run_all_single_board_cases(group='sublayer_security', timeout=600)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic_esp32p4'], indirect=True)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_sublayer_events_esp32p4(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_events', timeout=120)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic_esp32p4'], indirect=True)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_sublayer_hooks_esp32p4(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_hooks', timeout=120)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic'], indirect=True)
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_sublayer_switch(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_switch', timeout=120)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic_esp32p4'], indirect=True)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_sublayer_switch_esp32p4(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_switch', timeout=120)


@pytest.mark.eth_ip101
@pytest.mark.parametrize('config', ['default_generic_esp32p4'], indirect=True)
@idf_parametrize('target', ['esp32p4'], indirect=['target'])
def test_sublayer_mtu_esp32p4(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='sublayer_mtu', timeout=120)
