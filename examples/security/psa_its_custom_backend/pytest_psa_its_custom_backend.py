# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
"""Pytest for PSA ITS custom storage backend example."""

import logging
import os
import re

import pexpect
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def erase_psa_keys(dut: Dut) -> None:
    # Flashing does not erase "psa_keys", and other apps on the runner may use
    # the same flash range; the app itself never erases it. Let the boot that
    # ran on the old contents finish, then consume its output: a TIMEOUT match
    # alone leaves it in the buffer, so match everything buffered. The erase
    # resets the chip, so all output read afterwards comes from the erased state.
    dut.expect(pexpect.TIMEOUT, timeout=5)
    dut.expect([re.compile(rb'[\s\S]+'), pexpect.TIMEOUT], timeout=1)
    dut.serial.erase_partition('psa_keys')


def check_example_output(dut: Dut) -> None:
    dut.expect(r'example: === PSA ITS Custom Storage Backend ===', timeout=60)
    # Printed by the library, so keys cannot fall back to "nvs" unnoticed
    dut.expect(r'esp_psa_its: PSA ITS uses NVS partition "psa_keys"', timeout=60)
    dut.expect(r'example: PSA ITS partition set to "psa_keys"', timeout=60)
    dut.expect(r'example: Custom ITS backend registered', timeout=60)

    dut.expect(r'example: --- Provisioning keys ---', timeout=60)

    # Default-backend key, stored in the "psa_keys" partition
    match = dut.expect(
        r'example: \[NVS\] Generated persistent key 0x1|example: \[NVS\] Key 0x1 already exists',
        timeout=60,
    )
    if b'Generated' in match.group(0):
        logging.info('NVS key generated for the first time')
    else:
        logging.info('NVS key already existed in storage')

    # Custom-backend key
    match = dut.expect(
        r'example: \[CUSTOM\] Generated persistent key 0x30000001|'
        r'example: \[CUSTOM\] Key 0x30000001 already exists',
        timeout=60,
    )
    if b'Generated' in match.group(0):
        logging.info('Custom-backend key generated for the first time')
    else:
        logging.info('Custom-backend key already existed in storage')

    dut.expect(r'example: --- Testing encryption/decryption ---', timeout=60)
    dut.expect(r'example: \[NVS\] Encrypt/decrypt OK with key 0x1', timeout=60)
    dut.expect(r'example: \[CUSTOM\] Encrypt/decrypt OK with key 0x30000001', timeout=60)

    dut.expect(r'example: === All tests passed ===', timeout=60)


@pytest.mark.generic
@pytest.mark.parametrize('config', ['default'], indirect=True)
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_psa_its_custom_backend(dut: Dut) -> None:
    binary_file = os.path.join(dut.app.binary_path, 'psa_its_custom_backend.bin')
    bin_size = os.path.getsize(binary_file)
    logging.info('psa_its_custom_backend_bin_size: %dKB', bin_size // 1024)
    erase_psa_keys(dut)
    check_example_output(dut)


# NVS encryption: "nvs" by nvs_flash_init(), "psa_keys" by
# esp_psa_its_set_custom_partition(), both with the eFuse HMAC key.
@pytest.mark.nvs_encr_hmac
@pytest.mark.parametrize('config', ['nvs_encr_hmac'], indirect=True)
@idf_parametrize('target', ['esp32c3'], indirect=['target'])
def test_psa_its_custom_backend_nvs_encr_hmac(dut: Dut) -> None:
    erase_psa_keys(dut)
    dut.expect(r'example: \[NVS\] Generated persistent key 0x1', timeout=60)
    dut.expect(r'example: === All tests passed ===', timeout=60)

    # After a reset both keys must be loaded from the encrypted partitions
    dut.serial.hard_reset()
    dut.expect(r'NVS partition "nvs" is encrypted\.', timeout=60)
    dut.expect(r'esp_psa_its: PSA ITS uses NVS partition "psa_keys" \(NVS-encrypted\)', timeout=60)
    dut.expect(r'example: PSA ITS partition set to "psa_keys"', timeout=60)
    dut.expect(r'example: \[NVS\] Key 0x1 already exists', timeout=60)
    dut.expect(r'example: \[CUSTOM\] Key 0x30000001 already exists', timeout=60)
    dut.expect(r'example: === All tests passed ===', timeout=60)
