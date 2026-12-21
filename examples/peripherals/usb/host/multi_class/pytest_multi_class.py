# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import logging

import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.disable_test(
    targets=['esp32s2', 'esp32s31', 'esp32h4'], reason='lack of runners with usb_host_flash_disk tag'
)
@pytest.mark.usb_host_flash_disk
@idf_parametrize('target', ['esp32s2', 'esp32s3', 'esp32p4', 'esp32s31', 'esp32h4'], indirect=['target'])
def test_usb_host_multi_class_example(dut: Dut) -> None:
    dut.expect_exact('USB multi_class example')
    dut.expect_exact('Class drivers installed, entering shared client-event loop')
    dut.expect_exact('Press BOOT to close devices and uninstall the USB host')

    mounted = r'MSC mounted: addr=\d+ path=/usb0\b'
    if dut.target not in ('esp32s2', 'esp32s3'):
        dut.expect(mounted)
        return

    no_channels = 'No more HCD channels available'
    match = dut.expect([mounted, no_channels])
    if match[0] == no_channels.encode():
        reason = f'{dut.target} ran out of USB host channels. This setup needs a board with more than 8 channels.'
        logging.info('Skipping MSC mount test: %s', reason)
        pytest.skip(reason)
