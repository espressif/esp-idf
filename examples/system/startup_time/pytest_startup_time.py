# SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import typing as t

import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@pytest.mark.parametrize(
    'config',
    [
        'defaults',
        'always_skip',
    ],
    indirect=True,
)
@idf_parametrize('target', ['supported_targets'], indirect=['target'])
def test_startup_time_example(dut: Dut, log_performance: t.Callable[..., None]) -> None:
    res = dut.expect(r'\((\d+)\) [^:]+: App started!')
    time = int(res[1])

    log_performance('startup_time', time, 'ms')
