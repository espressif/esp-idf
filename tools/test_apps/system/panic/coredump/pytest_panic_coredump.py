# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0

import re
import struct
import sys
from pathlib import Path

import pytest
from elftools.elf.elffile import ELFFile
from pytest_embedded_idf.utils import idf_parametrize
from pytest_embedded_idf.utils import soc_filtered_targets

PANIC_BASE_APP = Path(__file__).resolve().parent.parent / 'panic_base'
sys.path.insert(0, str(PANIC_BASE_APP))

import pytest_panic as panic_tests  # noqa: E402
from pytest_panic import PANIC_ABORT_PREFIX  # noqa: E402
from pytest_panic import common_test  # noqa: E402
from pytest_panic import expect_coredump_flash_write_logs  # noqa: E402
from pytest_panic import expect_coredump_uart_write_logs  # noqa: E402
from pytest_panic import get_default_backtrace  # noqa: E402
from test_panic_util import PanicTestDut  # noqa: E402

TARGETS_ALL = panic_tests.TARGETS_ALL
TARGETS_DUAL_CORE = panic_tests.TARGETS_DUAL_CORE
TARGETS_RISCV = panic_tests.TARGETS_RISCV
TARGETS_RISCV_DUAL_CORE = panic_tests.TARGETS_RISCV_DUAL_CORE
COREDUMP_APP = str(Path(__file__).resolve().parent)

CONFIGS = panic_tests.configs_for_app(
    COREDUMP_APP,
    [
        'coredump_flash_default',
        'coredump_flash_soft_sha',
        'coredump_uart_default',
        'coredump_flash_custom_stack',
    ],
)

CONFIGS_DUAL_CORE = panic_tests.configs_for_app(
    COREDUMP_APP,
    [
        'coredump_flash_default',
        'coredump_uart_default',
    ],
)

CONFIGS_HW_STACK_GUARD = panic_tests.configs_for_app(COREDUMP_APP, ['coredump_uart_default'])
CONFIGS_HW_STACK_GUARD_DUAL_CORE = panic_tests.configs_for_app(COREDUMP_APP, ['coredump_uart_default'])
CONFIG_CAPTURE_DRAM = panic_tests.configs_for_app(
    COREDUMP_APP, ['coredump_flash_capture_dram', 'coredump_uart_capture_dram']
)
CONFIG_COREDUMP_SUMMARY = panic_tests.configs_for_app(COREDUMP_APP, ['coredump_flash_default'])
CONFIG_COREDUMP_SUMMARY_FLASH_ENCRYPTED = panic_tests.configs_for_app(
    COREDUMP_APP, ['coredump_flash_encrypted', 'coredump_flash_encrypted_coredump_plain']
)
CONFIG_GDBSTUB_COREDUMP = panic_tests.configs_for_app(COREDUMP_APP, ['gdbstub_coredump'])
# Uses the dedicated coredump stack (CONFIG_ESP_COREDUMP_STACK_SIZE) on purpose: this test
# faults in idle-task context, whose small stack overflows the FreeRTOS end-of-stack watchpoint
# if the coredump runs in place, causing a double panic. Do not switch back to coredump_flash_default.
CONFIG_TCB_CORRUPTED = panic_tests.configs_for_app(COREDUMP_APP, ['coredump_flash_custom_stack'])
CONFIG_RISCV_TRACE = panic_tests.configs_for_app(COREDUMP_APP, ['coredump_flash_riscv_trace'])


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_task_wdt_cpu0(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_task_wdt_cpu0(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS_DUAL_CORE, indirect=True)
@idf_parametrize('target', TARGETS_DUAL_CORE, indirect=['target'])
def test_task_wdt_cpu1(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_task_wdt_cpu1(dut, config, test_func_name)


def _test_panic_extram_stack_impl(dut: PanicTestDut, config: str) -> None:
    if 'heap' in config:
        dut.run_test_func('test_panic_extram_stack_heap')
    else:
        dut.run_test_func('test_panic_extram_stack_bss')
    dut.expect_none('Allocated stack is not in external RAM')
    dut.expect_none('Guru Meditation')
    if dut.is_xtensa:
        dut.expect_backtrace()
    else:
        dut.expect_stack_dump()
    dut.expect_elf_sha256()

    if dut.target == 'esp32':
        # ESP32 External data memory range [0x3f800000-0x3fc00000)
        coredump_pattern = re.compile('.coredump.tasks.data (0x3[fF][8-9a-bA-B][0-9a-fA-F]{5}) (0x[a-fA-F0-9]+) RW')
    elif dut.target == 'esp32s2':
        # ESP32-S2 External data memory range [0x3f500000-0x3ff80000)
        coredump_pattern = re.compile(
            '.coredump.tasks.data (0x3[fF][5-9a-fA-F][0-7][0-9a-fA-F]{4}) (0x[a-fA-F0-9]+) RW'
        )
    elif dut.target == 'esp32s3':
        # ESP32-S3 External data memory range [0x3c000000-0x3e000000)
        coredump_pattern = re.compile('.coredump.tasks.data (0x3[c-dC-D][0-9a-fA-F]{6}) (0x[a-fA-F0-9]+) RW')
    elif dut.target == 'esp32s31':
        # ESP32-S31 External data memory range [0x50000000-0x54000000)
        coredump_pattern = re.compile('.coredump.tasks.data (0x5[0-9a-fA-F]{7}) (0x[a-fA-F0-9]+) RW')
    elif dut.target == 'esp32p4':
        # ESP32-P4 External data memory range [0x48000000-0x4c000000)
        coredump_pattern = re.compile('.coredump.tasks.data (0x4[8-9a-bA-B][0-9a-fA-F]{6}) (0x[a-fA-F0-9]+) RW')
    else:
        # RISC-V targets (esp32c5, esp32c61, etc.) External data memory range [0x42000000-0x44000000)
        coredump_pattern = re.compile('.coredump.tasks.data (0x4[2-3][0-9a-fA-F]{6}) (0x[a-fA-F0-9]+) RW')

    common_test(dut, config, expected_backtrace=None, expected_coredump=[coredump_pattern])


def get_psram_marker(target: str) -> pytest.mark:
    if target == 'esp32':
        return pytest.mark.psram
    elif target == 'esp32s3':
        return pytest.mark.quad_psram

    return pytest.mark.generic


@pytest.mark.parametrize(
    'app_path, config, target',
    [
        pytest.param(COREDUMP_APP, 'coredump_flash_extram_stack_heap', target, marks=(get_psram_marker(target),))
        for target in soc_filtered_targets('SOC_SPIRAM_SUPPORTED == 1')
    ],
    indirect=True,
)
def test_panic_extram_stack_heap_psram(dut: PanicTestDut, config: str) -> None:
    _test_panic_extram_stack_impl(dut, config)


@pytest.mark.parametrize(
    'app_path, config, target',
    [
        pytest.param(COREDUMP_APP, 'coredump_flash_extram_stack_bss', target, marks=(get_psram_marker(target),))
        for target in soc_filtered_targets('SOC_SPIRAM_SUPPORTED == 1')
    ],
    indirect=True,
)
def test_panic_extram_stack_heap_bss(dut: PanicTestDut, config: str) -> None:
    _test_panic_extram_stack_impl(dut, config)


@pytest.mark.parametrize(
    'app_path, config, target',
    [
        pytest.param(COREDUMP_APP, 'coredump_flash_extram_stack_bss_xip', target, marks=(get_psram_marker(target),))
        for target in soc_filtered_targets('SOC_SPIRAM_XIP_SUPPORTED == 1')
    ],
    indirect=True,
)
def test_panic_extram_stack_heap_bss_xip(dut: PanicTestDut, config: str) -> None:
    _test_panic_extram_stack_impl(dut, config)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_int_wdt(dut: PanicTestDut, target: str, config: str, test_func_name: str) -> None:
    panic_tests.test_int_wdt(dut, target, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_int_wdt_cache_disabled(dut: PanicTestDut, target: str, config: str, test_func_name: str) -> None:
    panic_tests.test_int_wdt_cache_disabled(dut, target, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_cache_error(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_cache_error(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_stack_overflow(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_stack_overflow(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_instr_fetch_prohibited(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_instr_fetch_prohibited(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_illegal_instruction(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_illegal_instruction(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_storeprohibited(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_storeprohibited(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_loadprohibited(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_loadprohibited(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_abort(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_abort(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_abort_cache_disabled(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_abort_cache_disabled(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_assert(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_assert(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_assert_cache_disabled(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_assert_cache_disabled(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIG_GDBSTUB_COREDUMP, indirect=True)
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_gdbstub_coredump(dut: PanicTestDut) -> None:
    test_func_name = 'test_storeprohibited'
    dut.run_test_func(test_func_name)
    common_test(dut, 'gdbstub_coredump', get_default_backtrace(test_func_name))


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS_HW_STACK_GUARD, indirect=True)
@idf_parametrize('target', TARGETS_RISCV, indirect=['target'])
def test_hw_stack_guard_cpu0(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_hw_stack_guard_cpu0(dut, config, test_func_name)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS_HW_STACK_GUARD_DUAL_CORE, indirect=True)
@idf_parametrize('target', TARGETS_RISCV_DUAL_CORE, indirect=['target'])
def test_hw_stack_guard_cpu1(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    panic_tests.test_hw_stack_guard_cpu1(dut, config, test_func_name)


def _test_isr_crash(dut: PanicTestDut, test_func_name: str, core: int) -> None:
    dut.run_test_func(test_func_name)
    dut.expect_gme('Store access fault', core)
    dut.expect_reg_dump(core)
    dut.expect_stack_dump()
    dut.expect_elf_sha256()
    dut.expect_none('Guru Meditation')
    coredump_base64 = expect_coredump_uart_write_logs(dut)
    coredump_elf_file = dut.process_coredump_uart(coredump_base64, ['Crash happened in the interrupt context'])

    # The core dump saves the ISR stack of the crashed core as the task stack.
    # The saved segment must end at the upper end of that ISR stack.
    with open(dut.app.elf_file, 'rb') as f:
        isr_stack = ELFFile(f).get_section_by_name('.symtab').get_symbol_by_name('xIsrStack')[0]
    isr_stack_start = isr_stack['st_value']
    isr_stack_size = isr_stack['st_size'] // (2 if dut.is_multi_core else 1)
    with open(coredump_elf_file, 'rb') as f:
        segments = [
            (seg['p_vaddr'], seg['p_vaddr'] + seg['p_memsz'])
            for seg in ELFFile(f).iter_segments()
            if seg['p_type'] == 'PT_LOAD' and isr_stack_start <= seg['p_vaddr'] < isr_stack_start + isr_stack['st_size']
        ]
    assert len(segments) == 1
    assert segments[0][1] == isr_stack_start + (core + 1) * isr_stack_size


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS_HW_STACK_GUARD, indirect=True)
@idf_parametrize('target', TARGETS_RISCV, indirect=['target'])
def test_isr_crash_cpu0(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    _test_isr_crash(dut, test_func_name, 0)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIGS_HW_STACK_GUARD_DUAL_CORE, indirect=True)
@idf_parametrize('target', TARGETS_RISCV_DUAL_CORE, indirect=['target'])
def test_isr_crash_cpu1(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    _test_isr_crash(dut, test_func_name, 1)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIG_CAPTURE_DRAM, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_capture_dram(dut: PanicTestDut, config: str, test_func_name: str) -> None:
    dut.run_test_func(test_func_name)
    regex_pattern = rb'assert failed:[\s\w()]*?\s[.\w/]*\.(?:c|cpp|h|hpp):\d.*$'
    dut.expect(re.compile(regex_pattern, re.MULTILINE))
    if dut.is_xtensa:
        dut.expect_backtrace()
    else:
        dut.expect_stack_dump()
    dut.expect_elf_sha256()
    dut.expect_none(['Guru Meditation', 'Re-entered core dump'])

    # --print-all-vars prints the tagged variables in hex, --print-var prints any expression.
    # esp-coredump reads the values without the program ELF, so they must come from the core dump.
    print_var_args = ['--print-all-vars']
    for expr in ['g_data_var', '/x g_bss_var', 'g_heap_ptr', 'g_noinit_buffer', 'no_such_symbol']:
        print_var_args += ['--print-var', expr]
    print_var_expected: list[str | re.Pattern] = [
        'g_cd_iram = 0x4243',
        'g_cd_dram = 0x4344',
        'g_noinit_var = 0xcafebabe',
        'g_data_var = 43',
        '/x g_bss_var = 0x37',
        # GDB adds <symbol+offset> when the heap block is in the range of a symbol
        re.compile(r'^g_heap_ptr = 0x[0-9a-f]+ (<[^>]+> )?"Coredump Test"$', re.MULTILINE),
        'g_noinit_buffer = "NOINIT_TEST_STRING',
        'no_such_symbol = <error: No symbol "no_such_symbol" in current context.>',
    ]
    if dut.target in soc_filtered_targets('SOC_RTC_MEM_SUPPORTED == 1'):
        print_var_expected += ['g_rtc_data_var = 0x55aa', 'g_rtc_fast_var = 0xaabbccdd']

    if 'flash' in config:
        expect_coredump_flash_write_logs(dut, config)
        dut.process_coredump_flash(print_var_expected, print_var_args)
    else:
        coredump_base64 = expect_coredump_uart_write_logs(dut)
        dut.process_coredump_uart(coredump_base64, print_var_expected, print_var_args)


def _test_coredump_summary(dut: PanicTestDut, flash_encrypted: bool, coredump_encrypted: bool) -> None:
    dut.run_test_func('test_setup_coredump_summary')
    dut.expect_cpu_reset()
    if flash_encrypted:
        dut.expect_exact('Flash encryption mode is DEVELOPMENT (not secure)')
    dut.run_test_func('test_coredump_summary')
    if flash_encrypted and not coredump_encrypted:
        dut.expect_exact('Flash encryption enabled in hardware and core dump partition is not encrypted!')
        return
    dut.expect_elf_sha256('App ELF file SHA256: ')
    dut.expect_exact('Crashed task: main')
    if dut.is_xtensa:
        dut.expect_exact('Exception cause: 0')
    else:
        dut.expect_exact('Exception cause: 2')
    dut.expect(PANIC_ABORT_PREFIX + r'assert failed:[\s\w()]*?\s[.\w/]*\.(?:c|cpp|h|hpp):\d.*$')


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIG_COREDUMP_SUMMARY, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_coredump_summary(dut: PanicTestDut) -> None:
    _test_coredump_summary(dut, False, False)


@pytest.mark.flash_encryption
@pytest.mark.parametrize('app_path, config', CONFIG_COREDUMP_SUMMARY_FLASH_ENCRYPTED, indirect=True)
@idf_parametrize('target', ['esp32', 'esp32c3'], indirect=['target'])
def test_coredump_summary_flash_encrypted(dut: PanicTestDut, config: str) -> None:
    _test_coredump_summary(dut, True, config == 'coredump_flash_encrypted')


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIG_TCB_CORRUPTED, indirect=True)
@idf_parametrize('target', TARGETS_ALL, indirect=['target'])
def test_tcb_corrupted(dut: PanicTestDut, target: str, config: str, test_func_name: str) -> None:
    dut.run_test_func(test_func_name)
    if dut.is_xtensa:
        dut.expect(re.compile(rb"Guru Meditation Error: Core\s+\d\s+panic'ed \((LoadProhibited|StoreProhibited)\)"))
        dut.expect_reg_dump()
        dut.expect_backtrace()
    else:
        dut.expect(re.compile(rb"Guru Meditation Error: Core\s+\d\s+panic'ed \((Load|Store) access fault\)"))
        dut.expect_reg_dump()
        dut.expect_stack_dump()

    dut.expect_elf_sha256()
    dut.expect_none('Guru Meditation')

    # Verify that valid tasks are captured in coredump despite IDLE task corruption
    #        TCB             NAME
    # ---------- ----------------
    if dut.is_multi_core:
        regex_patterns = [
            rb'[0-9xa-fA-F]             main',
            rb'[0-9xa-fA-F]             ipc0',
            rb'[0-9xa-fA-F]             ipc1',
        ]
    else:
        regex_patterns = [rb'[0-9xa-fA-F]             main']

    coredump_pattern = [re.compile(pattern.decode('utf-8')) for pattern in regex_patterns]

    common_test(dut, config, expected_backtrace=None, expected_coredump=coredump_pattern)


ESP_RISCV_TRACE_NOTE_NAME = 'ESP_RISCV_TRACE'
ESP_RISCV_TRACE_NOTE_TYPE = 680
ESP_RISCV_TRACE_NOTE_MAGIC = 0x53545652
ESP_RISCV_TRACE_NOTE_HEADER_SIZE = 80
ESP_RISCV_TRACE_NOTE_RECORD_SIZE = 44
ESP_RISCV_TRACE_NOTE_NO_SEGMENT = 0xFFFFFFFF
ESP_RISCV_TRACE_CAPTURE_REASON_PANIC = 2
ESP_RISCV_TRACE_SNAPSHOT_STATE_FROZEN = 4


def _riscv_trace_note_desc(elf: ELFFile) -> bytes:
    for seg in elf.iter_segments():
        if seg.header['p_type'] != 'PT_NOTE':
            continue
        for note in seg.iter_notes():
            name = note['n_name'].rstrip('\x00')
            if name == ESP_RISCV_TRACE_NOTE_NAME and note['n_type'] == ESP_RISCV_TRACE_NOTE_TYPE:
                desc = note['n_desc']
                return desc.encode('latin1') if isinstance(desc, str) else bytes(desc)
    raise AssertionError('coredump ELF has no ESP_RISCV_TRACE note')


def _check_riscv_trace_coredump(core_path: str, expected_cores: int) -> None:
    with open(core_path, 'rb') as f:
        assert f.read(4) == b'\x7fELF', f'{core_path} is not an ELF file'
        f.seek(0)
        elf = ELFFile(f)
        desc = _riscv_trace_note_desc(elf)
        assert len(desc) >= ESP_RISCV_TRACE_NOTE_HEADER_SIZE

        magic, write_seq = struct.unpack_from('<II', desc, 0)
        abi_major, abi_minor, hdr_sz, rec_sz, core_count, reason, sha_sz, params_sz = struct.unpack_from(
            '<8B', desc, 12
        )
        assert magic == ESP_RISCV_TRACE_NOTE_MAGIC
        assert (write_seq & 1) == 0
        assert abi_major == 1 and abi_minor == 0
        assert hdr_sz == ESP_RISCV_TRACE_NOTE_HEADER_SIZE
        assert rec_sz == ESP_RISCV_TRACE_NOTE_RECORD_SIZE
        assert core_count == expected_cores
        assert reason == ESP_RISCV_TRACE_CAPTURE_REASON_PANIC
        assert sha_sz == 32 and params_sz == 28
        assert len(desc) == ESP_RISCV_TRACE_NOTE_HEADER_SIZE + core_count * ESP_RISCV_TRACE_NOTE_RECORD_SIZE

        for i in range(core_count):
            off = ESP_RISCV_TRACE_NOTE_HEADER_SIZE + i * ESP_RISCV_TRACE_NOTE_RECORD_SIZE
            core_id, state, _mem, _pkt, _addr, _resync, reserved0, head_valid, fifo_empty = struct.unpack_from(
                '<9B', desc, off
            )
            seg_index, buf_addr, capacity, seg_size, head_offset = struct.unpack_from('<5I', desc, off + 12)

            assert core_id == i
            assert state == ESP_RISCV_TRACE_SNAPSHOT_STATE_FROZEN
            assert reserved0 == 0
            assert head_valid == 1
            assert fifo_empty == 1
            assert seg_index != ESP_RISCV_TRACE_NOTE_NO_SEGMENT
            assert buf_addr != 0
            assert capacity >= 2048 and capacity % 4 == 0
            assert seg_size == capacity
            assert 0 < head_offset <= capacity

            # Match the trace buffer by address and size.
            matches = [
                seg
                for seg in elf.iter_segments()
                if seg.header['p_type'] == 'PT_LOAD'
                and seg.header['p_vaddr'] == buf_addr
                and seg.header['p_filesz'] == capacity
            ]
            assert len(matches) == 1, f'core {core_id} expected one PT_LOAD at 0x{buf_addr:x} size {capacity}'
            assert len(matches[0].data()) == capacity


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIG_RISCV_TRACE, indirect=True)
@idf_parametrize('target', soc_filtered_targets('SOC_RISCV_TRACE_SUPPORTED == 1'), indirect=['target'])
def test_riscv_trace_coredump(dut: PanicTestDut, config: str) -> None:
    dut.run_test_func('test_abort')
    regex_pattern = rb'abort\(\) was called at PC [0-9xa-f]+ on core 0'
    dut.expect(regex_pattern)
    dut.expect_stack_dump()
    dut.expect_elf_sha256()
    dut.expect_none(['Guru Meditation', 'Re-entered core dump'])

    coredump_pattern = re.compile(PANIC_ABORT_PREFIX + regex_pattern.decode('utf-8'))
    expect_coredump_flash_write_logs(dut, config)
    core_path = dut.process_coredump_flash([coredump_pattern])
    _check_riscv_trace_coredump(core_path, 2 if dut.is_multi_core else 1)


@pytest.mark.generic
@pytest.mark.parametrize('app_path, config', CONFIG_RISCV_TRACE, indirect=True)
@idf_parametrize('target', soc_filtered_targets('SOC_RISCV_TRACE_SUPPORTED == 1'), indirect=['target'])
def test_riscv_trace_coredump_stack_overflow_recursion(dut: PanicTestDut, config: str) -> None:
    dut.run_test_func('test_stack_overflow_recursion')
    # Either the end-of-stack watchpoint or the hardware stack guard can catch the overflow first
    dut.expect(r"Guru Meditation Error: Core  0 panic'ed \((Breakpoint|Stack protection fault)\)")
    dut.expect_stack_dump()
    dut.expect_elf_sha256()
    dut.expect_none(['Guru Meditation', 'Re-entered core dump'])

    expect_coredump_flash_write_logs(dut, config)
    core_path = dut.process_coredump_flash()
    _check_riscv_trace_coredump(core_path, 2 if dut.is_multi_core else 1)
