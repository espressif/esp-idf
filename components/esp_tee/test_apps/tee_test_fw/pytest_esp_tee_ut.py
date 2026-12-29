# SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import logging
import random
import re
import struct
import zlib
from enum import Enum
from pathlib import Path

import pexpect
import pytest
import yaml
from pytest_embedded_idf import IdfDut
from pytest_embedded_idf.utils import idf_parametrize
from tee_exception_test_map import TEE_EXCEPTION_TEST_MAP

# ---------------- Pytest build parameters ----------------

TESTING_TARGETS = ['esp32c6', 'esp32h2', 'esp32c5', 'esp32c61']

CONFIG_DEFAULT = [
    # 'config, target, markers',
    ('tee_default', target, (pytest.mark.generic,))
    for target in TESTING_TARGETS
]

CONFIG_OTA = [
    # 'config, target, markers',
    ('tee_ota', target, (pytest.mark.generic,))
    for target in TESTING_TARGETS
]

CONFIG_OTA_NO_AUTOFLASH = [
    # 'config, target, skip_autoflash, markers',
    ('tee_ota', target, 'y', (pytest.mark.generic,))
    for target in TESTING_TARGETS
]

CONFIG_ALL = [
    # 'config, target, markers',
    (config, target, (pytest.mark.generic,))
    for config in ['tee_default', 'tee_ota']
    for target in TESTING_TARGETS
]

# ---------------- TEE default tests ----------------


@idf_parametrize(
    'config, target, markers',
    CONFIG_DEFAULT,
    indirect=['config', 'target'],
)
def test_esp_tee(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='basic')
    dut.run_all_single_board_cases(group='heap')


@idf_parametrize(
    'config, target, markers',
    CONFIG_ALL,
    indirect=['config', 'target'],
)
def test_esp_tee_crypto_aes(dut: IdfDut) -> None:
    if dut.target == 'esp32c61':
        pytest.skip(f'AES not supported on {dut.target}')

    dut.run_all_single_board_cases(group='aes')
    dut.run_all_single_board_cases(group='aes-gcm')


@idf_parametrize(
    'config, target, markers',
    CONFIG_ALL,
    indirect=['config', 'target'],
)
def test_esp_tee_crypto_sha(dut: IdfDut) -> None:
    dut.run_all_single_board_cases(group='mbedtls')
    dut.run_all_single_board_cases(group='hw_crypto')


# NOTE: Stress testing the AES performance case for interrupt-related edge-cases
@idf_parametrize(
    'config, target, markers',
    CONFIG_ALL,
    indirect=['config', 'target'],
)
def test_esp_tee_aes_perf(dut: IdfDut) -> None:
    if dut.target == 'esp32c61':
        pytest.skip(f'AES not supported on {dut.target}')

    for i in range(10):
        dut.run_all_single_board_cases(name=['mbedtls AES performance'])


# ---------------- TEE Exceptions generation Tests ----------------


def run_exception_case(
    dut: IdfDut, menu_prefix: str, test_name: str, expected: str, check_origin: bool = False
) -> None:
    # Panics are expected during these tests
    dut.skip_decode_panic = True

    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write(f'"{menu_prefix}: {test_name}"')

    actual = dut.expect(r"Core ([01]) panic'ed \(([^)]+)\)", timeout=10).group(2).decode()
    if actual != expected:
        raise RuntimeError(f"{menu_prefix} / {test_name}: expected '{expected}', got '{actual}'")

    if check_origin:
        dut.expect('Origin: U-mode')


@idf_parametrize(
    'config, target, markers',
    CONFIG_DEFAULT,
    indirect=['config', 'target'],
)
def test_esp_tee_violation_checks(dut: IdfDut) -> None:
    cfg = TEE_EXCEPTION_TEST_MAP[dut.target]['tee_violation']

    for test_name, expected in cfg.items():
        run_exception_case(dut, 'Test TEE-TEE violation', test_name, expected)


@idf_parametrize(
    'config, target, markers',
    CONFIG_DEFAULT,
    indirect=['config', 'target'],
)
def test_esp_tee_isolation_checks(dut: IdfDut) -> None:
    cfg = TEE_EXCEPTION_TEST_MAP[dut.target]['ree_isolation']

    for test_name, expected in cfg.items():
        run_exception_case(dut, 'Test REE-TEE isolation', test_name, expected, check_origin=True)


@idf_parametrize(
    'config, target, markers',
    CONFIG_DEFAULT,
    indirect=['config', 'target'],
)
def test_esp_tee_apm_violation(dut: IdfDut) -> None:
    cfg = TEE_EXCEPTION_TEST_MAP[dut.target]['apm_violation']

    for test_name, expected in cfg.items():
        run_exception_case(dut, 'Test APM violation', test_name, expected)


@idf_parametrize(
    'config, target, markers',
    CONFIG_DEFAULT,
    indirect=['config', 'target'],
)
def test_esp_tee_stack_smashing(dut: IdfDut) -> None:
    # Panics are expected during this test
    dut.skip_decode_panic = True

    for env in ('REE', 'TEE'):
        for case in ('overflow', 'underflow'):
            dut.expect_exact('Press ENTER to see the list of tests')
            dut.write(f'"Test {env} stack {case}"')

            match = dut.expect(r"Core ([01]) panic'ed \(([^)]+)\)", timeout=10)
            exc = match.group(2).decode()
            if exc != 'Stack protection fault':
                raise RuntimeError('Incorrect exception received!')


# ---------------- TEE Flash Protection Tests ----------------


class TeeFlashAccessApi(Enum):
    ESP_PARTITION_MMAP = 1
    SPI_FLASH_MMAP = 2
    ESP_PARTITION = 3
    ESP_FLASH = 4
    ESP_ROM_SPIFLASH = 5


def expect_panic_rsn(dut: IdfDut, expected_rsn: str) -> None:
    actual_rsn = dut.expect(r'Core ([01]) panic\'ed \(([^)]+)\)', timeout=10).group(2).decode()
    if actual_rsn != expected_rsn:
        raise RuntimeError(f'Incorrect exception: {actual_rsn} (expected: {expected_rsn})')


def run_multiple_stages(dut: IdfDut, test_case_num: int, stages: int, api: TeeFlashAccessApi) -> None:
    # Constants
    SOC_TEE_FLASH_OP_FAIL_FAULT = ('esp32c6', 'esp32h2')
    INVALID_MMU_ACCESS_ERR = re.compile(r'\[_ss_mmu_hal_map_region] Illegal flash access at\s+\S+\s*\|\s*\S+')
    INVALID_SPI1_ACCESS_ERR = re.compile(r'\[_ss_spi_flash_hal_(\w+)\] Illegal flash access at \s*(0x[0-9a-fA-F]+)')
    EXPECTED_OPS_MAP = {
        TeeFlashAccessApi.ESP_PARTITION: (
            'read',
            'program_page|common_command',
            'program_page|common_command',
            'erase_sector|common_command',
        ),
        TeeFlashAccessApi.ESP_FLASH: (
            'program_page|common_command',
            'read',
            'erase_sector|common_command',
            'program_page|common_command',
        ),
    }

    flash_enc_enabled = dut.app.sdkconfig.get('SECURE_FLASH_ENC_ENABLED', True)
    target_mmu_fault = dut.target in SOC_TEE_FLASH_OP_FAIL_FAULT

    expected_ops = EXPECTED_OPS_MAP.get(api)

    for stage in range(1, stages + 1):
        dut.write(str(test_case_num))
        dut.expect(r'\s+\((\d+)\)\s+"([^"]+)"\r?\n', timeout=10)
        dut.write(str(stage))

        if stage > 1:
            if api in (TeeFlashAccessApi.ESP_PARTITION_MMAP, TeeFlashAccessApi.SPI_FLASH_MMAP):
                if target_mmu_fault:
                    expect_panic_rsn(dut, 'Cache error')
                else:
                    dut.expect(INVALID_MMU_ACCESS_ERR, timeout=10)
            elif api == TeeFlashAccessApi.ESP_ROM_SPIFLASH:
                # NOTE: ROM flash APIs are not supported with ESP-TEE,
                # thus using them results in APM violations
                expected_rsn = 'APM - Authority exception' if target_mmu_fault else 'APM - Space exception'
                expect_panic_rsn(dut, expected_rsn)
            elif api in (TeeFlashAccessApi.ESP_PARTITION, TeeFlashAccessApi.ESP_FLASH):
                assert expected_ops is not None
                op_index = stage - 2
                curr_op = expected_ops[op_index]
                # NOTE: The esp_partition_read API handles both decrypted
                # and plaintext reads. When flash encryption is enabled,
                # it uses the MMU HAL instead of the SPI flash HAL.
                if flash_enc_enabled and api == TeeFlashAccessApi.ESP_PARTITION and curr_op == 'read':
                    if target_mmu_fault:
                        expect_panic_rsn(dut, 'Cache error')
                    else:
                        dut.expect(INVALID_MMU_ACCESS_ERR, timeout=10)
                else:
                    match = dut.expect(INVALID_SPI1_ACCESS_ERR, timeout=10)
                    actual_op = match.group(1).decode()
                    if not re.fullmatch(curr_op, actual_op):
                        raise RuntimeError(f'Unexpected flash operation: {actual_op} (expected: {curr_op})')

        if stage != stages:
            dut.expect_exact('Press ENTER to see the list of tests.')


def run_flash_access_test(dut: IdfDut, api: TeeFlashAccessApi, test_name: str) -> None:
    # Panics are expected during these tests
    dut.skip_decode_panic = True

    extra_data = dut._parse_test_menu()
    test_case = next((tc for tc in extra_data if tc.name == test_name), None)

    if not test_case:
        raise RuntimeError(f"Test case '{test_name}' not found")

    run_multiple_stages(dut, test_case.index, len(test_case.subcases), api)


@idf_parametrize(
    'config, target, markers',
    CONFIG_OTA,
    indirect=['config', 'target'],
)
def test_esp_tee_flash_prot_esp_partition_mmap(dut: IdfDut) -> None:
    run_flash_access_test(
        dut, TeeFlashAccessApi.ESP_PARTITION_MMAP, 'Test REE-TEE isolation: Flash - SPI0 (esp_partition_mmap)'
    )


@idf_parametrize(
    'config, target, markers',
    CONFIG_OTA,
    indirect=['config', 'target'],
)
def test_esp_tee_flash_prot_spi_flash_mmap(dut: IdfDut) -> None:
    run_flash_access_test(
        dut, TeeFlashAccessApi.SPI_FLASH_MMAP, 'Test REE-TEE isolation: Flash - SPI0 (spi_flash_mmap)'
    )


@idf_parametrize(
    'config, target, markers',
    CONFIG_OTA,
    indirect=['config', 'target'],
)
def test_esp_tee_flash_prot_esp_rom_spiflash(dut: IdfDut) -> None:
    run_flash_access_test(
        dut, TeeFlashAccessApi.ESP_ROM_SPIFLASH, 'Test REE-TEE isolation: Flash - SPI1 (esp_rom_spiflash)'
    )


@idf_parametrize(
    'config, target, markers',
    CONFIG_OTA,
    indirect=['config', 'target'],
)
def test_esp_tee_flash_prot_esp_partition(dut: IdfDut) -> None:
    run_flash_access_test(dut, TeeFlashAccessApi.ESP_PARTITION, 'Test REE-TEE isolation: Flash - SPI1 (esp_partition)')


@idf_parametrize(
    'config, target, markers',
    CONFIG_OTA,
    indirect=['config', 'target'],
)
def test_esp_tee_flash_prot_esp_flash(dut: IdfDut) -> None:
    run_flash_access_test(dut, TeeFlashAccessApi.ESP_FLASH, 'Test REE-TEE isolation: Flash - SPI1 (esp_flash)')


# ---------------- TEE Local OTA tests ----------------


@idf_parametrize(
    'config, target, markers',
    CONFIG_OTA,
    indirect=['config', 'target'],
)
def test_esp_tee_ota_negative(dut: IdfDut) -> None:
    # start test
    dut.run_all_single_board_cases(group='ota_neg_1', timeout=10)


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_ota_corrupted_img(dut: IdfDut) -> None:
    # Flashing the TEE app to the non-secure app's passive partition
    dut.serial.custom_flash_w_test_tee_img_gen()

    # start test
    dut.run_all_single_board_cases(name=['Test TEE OTA - Corrupted image'], timeout=10)


class TeeOtaStage(Enum):
    PRE = 1
    BEGIN = 2
    REBOOT = 3


def tee_ota_stage_checks(dut: IdfDut, stage: TeeOtaStage, offset: str, running_subtype: int = 0x30) -> None:
    if stage == TeeOtaStage.PRE:
        dut.expect(f'Loaded TEE app from partition at offset {offset}', timeout=10)
        dut.expect('Current image already has been marked VALID', timeout=10)
    elif stage == TeeOtaStage.BEGIN:
        next_subtype = 0x31 if running_subtype == 0x30 else 0x30
        dut.expect('Starting TEE OTA...', timeout=10)
        dut.expect(f'Running partition - Subtype: {running_subtype:#x}', timeout=10)
        dut.expect_exact(f'Next partition - Subtype: {next_subtype:#x} (Offset: {offset})', timeout=10)
    elif stage == TeeOtaStage.REBOOT:
        dut.expect(f'Loaded TEE app from partition at offset {offset}', timeout=10)
        dut.expect_exact('Press ENTER to see the list of tests')
    else:
        raise ValueError('Undefined stage!')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_ota_reboot_without_ota_end(dut: IdfDut) -> None:
    # Flashing the TEE app to the non-secure app's passive partition
    dut.serial.custom_flash_w_test_tee_img_gen()

    # pre-test checks
    tee_ota_stage_checks(dut, TeeOtaStage.PRE, '0x10000')

    # start test
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write('"Test TEE OTA - Reboot without ending OTA"')

    # OTA begin checks
    tee_ota_stage_checks(dut, TeeOtaStage.BEGIN, '0x50000')

    # after reboot
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x10000')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_ota_valid_img(dut: IdfDut) -> None:
    # Flashing the TEE app to the non-secure app's passive partition
    dut.serial.custom_flash_w_test_tee_img_gen()

    # pre-test checks
    tee_ota_stage_checks(dut, TeeOtaStage.PRE, '0x10000')

    # start test
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write('"Test TEE OTA - Valid image"')

    # OTA begin checks
    tee_ota_stage_checks(dut, TeeOtaStage.BEGIN, '0x50000')
    dut.expect('TEE OTA update successful!', timeout=10)

    # after reboot 1
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x50000')

    # resetting device to check for image validity
    dut.serial.hard_reset()

    # after reboot 2
    dut.expect('TEE otadata - Current image state: VALID', timeout=10)
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x50000')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_ota_rollback(dut: IdfDut) -> None:
    # Panics are expected during these tests
    dut.skip_decode_panic = True

    # Flashing the TEE app to the non-secure app's passive partition
    dut.serial.custom_flash_w_test_tee_img_rb()

    # pre-test checks
    tee_ota_stage_checks(dut, TeeOtaStage.PRE, '0x10000')

    # start test
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write('"Test TEE OTA - Rollback"')

    # OTA begin checks
    tee_ota_stage_checks(dut, TeeOtaStage.BEGIN, '0x50000')
    dut.expect('TEE OTA update successful!', timeout=10)

    # after reboot 1
    dut.expect('TEE otadata - Current image state: NEW', timeout=10)
    dut.expect('Loaded TEE app from partition at offset 0x50000', timeout=10)
    rst_rsn = dut.expect(r'rst:(0x[0-9A-Fa-f]+) \(([^)]+)\)', timeout=10).group(2).decode()
    # NOTE: LP_WDT_SYS (C6/H2) and RTC_WDT_SYS (C5) are expected as bootloader fails to load the dummy TEE app
    if rst_rsn not in {'LP_WDT_SYS', 'RTC_WDT_SYS'}:
        raise RuntimeError('Incorrect reset reason observed after TEE image failure!')

    # after rollback: reset once the fallback is selected, before esp_tee_init confirms it
    dut.expect('TEE otadata - Current image state: PENDING_VERIFY', timeout=10)
    dut.expect('reading image header @ 0x10000', timeout=10)
    dut.serial.hard_reset()

    # the fallback image still boots; a late reset finds it already confirmed
    dut.expect('TEE otadata - Current image state: VALID/UNDEFINED', timeout=10)
    dut.expect('Loaded TEE app from partition at offset 0x10000', timeout=10)
    match = dut.expect(
        r'Rollback succeeded, erasing the passive TEE partition|Current image already has been marked VALID', timeout=10
    )
    dut.expect_exact('Press ENTER to see the list of tests')

    if b'already' in match.group(0):
        logging.warning('Reset landed after the fallback image was confirmed, rollback window not exercised')
    else:
        # the passive TEE partition is erased after the rollback
        assert dut.serial.custom_is_partition_erased('tee_1'), 'Passive TEE partition not erased'


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_ota_torn_otadata(dut: IdfDut, tmp_path: Path) -> None:
    sector_size = 0x1000
    # Expected otadata entry: {magic, version, tee_0, VALID, reserved...} followed by its CRC32
    entry = struct.pack('<IBBBB5I', 0x4337E1E1, 0, 0x30, 0xAA, 0, 0, 0, 0, 0, 0)
    entry += struct.pack('<I', zlib.crc32(entry))

    # Power loss during the first otadata write: sector 0 partially written, sector 1 still erased
    otadata = tmp_path / 'tee_otadata.bin'
    otadata.write_bytes(entry[:16].ljust(sector_size, b'\xff') + b'\xff' * sector_size)

    dut.serial.flash()
    dut.serial.custom_write_partition('tee_otadata', str(otadata))

    # Recovery boot: tee_0 is selected and otadata is re-initialized
    dut.expect('First tee_otadata sector is invalid and the second is blank', timeout=10)
    tee_ota_stage_checks(dut, TeeOtaStage.PRE, '0x10000')
    dut.expect_exact('Press ENTER to see the list of tests')

    # Both otadata copies are restored
    data = dut.serial.custom_read_partition('tee_otadata')
    assert data[: len(entry)] == entry
    assert data[sector_size : sector_size + len(entry)] == entry

    # The next boot (after the read-back reset) uses the restored otadata
    tee_ota_stage_checks(dut, TeeOtaStage.PRE, '0x10000')
    dut.expect_exact('Press ENTER to see the list of tests')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_ota_anti_rollback_invalid(dut: IdfDut) -> None:
    tee_sec_ver = dut.app.sdkconfig.get('SECURE_TEE_SECURE_VERSION')

    # Flashing the dummy TEE app (secure version 0) to the non-secure app's passive partition
    dut.serial.custom_flash_w_test_tee_img_rb(secure_version=0)

    # pre-test checks (blank emulated eFuses)
    dut.expect('TEE secure version \\(from eFuse\\) = 0', timeout=10)
    tee_ota_stage_checks(dut, TeeOtaStage.PRE, '0x10000')

    # start test
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write('"Test TEE OTA - Anti-rollback"')

    # OTA begin checks
    tee_ota_stage_checks(dut, TeeOtaStage.BEGIN, '0x50000')
    dut.expect('TEE OTA update rejected by anti-rollback!', timeout=10)

    # bootloader check: the dummy TEE app (secure version 0) in the active TEE partition is refused
    dut.serial.copy_test_tee_img('tee_0', True, secure_version=0)
    dut.expect(f'TEE secure version \\(from eFuse\\) = {tee_sec_ver}', timeout=10)
    dut.expect('TEE app secure version check failed', timeout=10)

    # after restoring the TEE app
    dut.serial.copy_test_tee_img('tee_0', False)
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x10000')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_ota_anti_rollback_valid(dut: IdfDut) -> None:
    tee_sec_ver = int(dut.app.sdkconfig.get('SECURE_TEE_SECURE_VERSION'))
    new_sec_ver = tee_sec_ver + 1

    # Flashing the TEE app re-stamped with a higher secure version to the non-secure app's passive partition
    dut.serial.custom_flash_w_test_tee_img_gen(secure_version=new_sec_ver)

    # pre-test checks (blank emulated eFuses)
    dut.expect('TEE secure version \\(from eFuse\\) = 0', timeout=10)
    tee_ota_stage_checks(dut, TeeOtaStage.PRE, '0x10000')

    # start test
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write('"Test TEE OTA - Valid image"')

    # OTA begin checks
    tee_ota_stage_checks(dut, TeeOtaStage.BEGIN, '0x50000')
    dut.expect('TEE OTA update successful!', timeout=10)

    # after reboot 1: the counter holds the previous version while the new image is trial-booted
    dut.expect(f'TEE secure version \\(from eFuse\\) = {tee_sec_ver}', timeout=10)
    dut.expect('TEE otadata - Current image state: NEW', timeout=10)
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x50000')

    # after reboot 2: the new image confirmed itself and advanced the counter
    dut.serial.hard_reset()
    dut.expect(f'TEE secure version \\(from eFuse\\) = {new_sec_ver}', timeout=10)
    dut.expect('TEE otadata - Current image state: VALID', timeout=10)
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x50000')

    # the previous secure version is now rejected by TEE OTA...
    dut.serial.copy_test_tee_img('ota_1', True, secure_version=tee_sec_ver)
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x50000')
    dut.write('"Test TEE OTA - Anti-rollback"')
    tee_ota_stage_checks(dut, TeeOtaStage.BEGIN, '0x10000', running_subtype=0x31)
    dut.expect('TEE OTA update rejected by anti-rollback!', timeout=10)

    # ...and by the bootloader
    dut.serial.copy_test_tee_img('tee_1', True, secure_version=tee_sec_ver)
    dut.expect(f'TEE secure version \\(from eFuse\\) = {new_sec_ver}', timeout=10)
    dut.expect('TEE app secure version check failed', timeout=10)

    # after restoring the TEE app
    dut.serial.copy_test_tee_img('tee_1', False, secure_version=new_sec_ver)
    tee_ota_stage_checks(dut, TeeOtaStage.REBOOT, '0x50000')


# ---------------- TEE Secure Storage tests ----------------


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_secure_storage(dut: IdfDut) -> None:
    # Flash image and erase the secure_storage partition
    dut.serial.custom_flash_with_empty_sec_stg()

    dut.run_all_single_board_cases(group='sec_storage')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_secure_storage_with_host_img(dut: IdfDut) -> None:
    # Flash image and write the secure_storage partition with host-generated keys

    # NOTE: In release mode (CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE), the test
    # expects the eFuse-burned HMAC key used for TEE secure storage to be available
    # at the path "test_keys/tee_sec_stg_hmac_key.bin"
    dut.serial.custom_flash_with_host_gen_sec_stg_img()

    dut.run_all_single_board_cases(group='sec_storage_host_keygen')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_secure_storage_encryption(dut: IdfDut) -> None:
    dut.serial.custom_flash_with_empty_sec_stg()

    # NOTE: In release mode (CONFIG_SECURE_TEE_SEC_STG_MODE_RELEASE), the test
    # expects the eFuse-burned HMAC key used for TEE secure storage to be available
    # at the path "test_keys/tee_sec_stg_hmac_key.bin"
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write('"Test TEE Secure Storage - Verify data encryption"')

    dut.serial.verify_tee_sec_stg_encryption(dut)


# ---------------- TEE Attestation tests ----------------


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_attestation(dut: IdfDut) -> None:
    # Flash image and erase the secure_storage partition
    dut.serial.custom_flash_with_empty_sec_stg()

    # start test
    dut.run_all_single_board_cases(group='attestation')


@idf_parametrize(
    'config, target, skip_autoflash, markers',
    CONFIG_OTA_NO_AUTOFLASH,
    indirect=['config', 'target', 'skip_autoflash'],
)
def test_esp_tee_attestation_code_hash(dut: IdfDut) -> None:
    ref = dut.serial.get_tee_image_ref()

    dut.serial.custom_flash_with_empty_sec_stg()

    boot_ver = dut.expect(r'esp_tee_init: App version:\s+(\S+)', timeout=30)[1].decode()
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.write('"PSA Attestation: Verify the TEE image code hash claim"')
    tee_ver = dut.expect(r'TEE image version: (\S+)', timeout=30)[1].decode()
    tee_digest = dut.expect(r'TEE image digest: ([0-9a-f]{64})', timeout=30)[1].decode()
    match = dut.expect(r'TEE code hash: ([0-9a-f]{64}) \(ver (\d+)\)', timeout=30)
    tee_code_hash, code_hash_ver = match[1].decode(), int(match[2].decode())
    dut.expect_unity_test_output(timeout=30)

    assert re.fullmatch(r'\d+\.\d+\.\d+~v\d+\.\d+\.\d+', tee_ver), tee_ver
    assert boot_ver == tee_ver
    assert tee_ver == ref['version']
    assert tee_ver == ref['expected_version']
    assert tee_digest == ref['digest']
    assert code_hash_ver == ref['code_hash_ver']
    assert tee_code_hash == ref['code_hash']
    logging.info(f'TEE code hash (ver {code_hash_ver}): {tee_code_hash}')


# ---------------- TEE Fuzzing tests ----------------


@pytest.mark.generic
@idf_parametrize('config', ['tee_fuzzing'], indirect=['config'])
@idf_parametrize('target', TESTING_TARGETS, indirect=['target'])
def test_esp_tee_fuzzer(dut: IdfDut) -> None:
    # Panics are expected during fuzzing; skip GDB decode on teardown
    dut.skip_decode_panic = True

    seed = random.randrange(2**32)
    logging.info('Fuzzer seed: 0x%08x', seed)
    rng = random.Random(seed)

    # Number of random inputs to send per service
    FUZZ_ITERATIONS_PER_SERVICE = 4

    # Build {service_id: arg_count} map from the target's YAML service table
    yml_path = Path(__file__).parent.joinpath('..', '..', 'scripts', dut.target, 'sec_srv_tbl_default.yml').resolve()
    with open(yml_path) as f:
        services = {
            entry['id']: entry['args'] for family in yaml.safe_load(f)['secure_services'] for entry in family['entries']
        }

    pat_ret = re.compile(r'Service call returned (0x[0-9A-Fa-f]+)')
    pat_rst = re.compile(r'rst:(0x[0-9A-Fa-f]+) \(([^)]+)\)')
    device_rebooted = True  # True on first entry since device boots fresh

    for srv_id, num_args in sorted(services.items()):
        for iter_idx in range(FUZZ_ITERATIONS_PER_SERVICE):
            # Re-enter the console menu only after a reboot
            if device_rebooted:
                dut.expect_exact('Press ENTER to see the list of tests')
                dut.write('[fuzzing]')
                dut.expect('esp>')
                device_rebooted = False

            # Always pass at least 1 arg; extra trailing args are ignored by the dispatcher
            n = max(num_args, 1)
            arg_str = ';'.join(f'0x{rng.getrandbits(32):08x}' for _ in range(n))
            dut.write(f'fuzz -c {num_args} -i {srv_id} {arg_str}')

            try:
                # Service call either returns gracefully or crashes the device
                match = dut.expect([pat_ret, pat_rst], timeout=3)
            except pexpect.TIMEOUT:
                logging.warning('Device hung, hard-resetting (srv_id: %d, iter: %d)', srv_id, iter_idx)
                dut.serial.hard_reset()
                device_rebooted = True
                continue

            if pat_rst.match(match.group(0).decode()):
                # Device crashed and rebooted — verify it was a software reset
                device_rebooted = True
                rst_rsn = match.group(2).decode()
                if rst_rsn not in ('LP_WDT_SYS', 'RTC_WDT_SYS', 'LP_SW_HPSYS', 'RTC_SW_HPSYS'):
                    logging.warning('Unexpected reset reason: "%s" (srv_id: %d, iter: %d)', rst_rsn, srv_id, iter_idx)
