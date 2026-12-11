# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
# The real check of this app runs while it is built: CMake fails on unexpected component dependencies.
# This test case is disabled in CI by `disable_test` in .build-test-rules.yml. It exists so that CI
# treats this app as test-related. Otherwise MR pipelines build it only when files inside the app change,
# and a dependency change in a component is not caught until after it is merged.
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@idf_parametrize('target', ['supported_targets'], indirect=['target'])
def test_g1_components_cmakev2(dut: Dut) -> None:
    dut.expect_exact('Returned from app_main()')
