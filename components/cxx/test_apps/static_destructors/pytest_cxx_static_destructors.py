# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from elftools.elf.elffile import ELFFile
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize

# Linked only when the libc's __cxa_atexit() registers a destructor:
# _on_exit and on_exits with picolibc, __register_exitproc, __atexit0 and
# _on_exit_args_instance with newlib.
EXIT_HANDLER_SYMBOLS = {'_on_exit', 'on_exits', '__register_exitproc', '__atexit0', '_on_exit_args_instance'}


def linked_exit_handler_symbols(dut: Dut) -> set[str]:
    with open(dut.app.elf_file, 'rb') as binary:
        symbols = ELFFile(binary).get_section_by_name('.symtab')
        assert symbols is not None, 'The test requires an unstripped ELF'
        defined = {symbol.name for symbol in symbols.iter_symbols() if symbol['st_shndx'] != 'SHN_UNDEF'}
    return defined.intersection(EXIT_HANDLER_SYMBOLS)


@pytest.mark.require_elf
@pytest.mark.qemu
@pytest.mark.parametrize(
    'config',
    ['picolibc_disabled', 'picolibc_enabled', 'newlib_disabled', 'newlib_enabled'],
    indirect=True,
)
@idf_parametrize('target', ['esp32', 'esp32c3'], indirect=['target'])
def test_cxx_static_destructors(dut: Dut) -> None:
    linked = linked_exit_handler_symbols(dut)
    if dut.app.sdkconfig.get('COMPILER_CXX_STATIC_DESTRUCTORS'):
        assert linked, 'Static destructors are not registered with the libc'
    else:
        assert not linked, f'Static destructors are registered with the libc: {sorted(linked)} linked'
    dut.expect_exact('Static objects constructed: 1 2')
