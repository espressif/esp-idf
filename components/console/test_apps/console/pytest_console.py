# SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


def do_test_quit(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console repl test"', expect_str='esp>')

    dut.confirm_write('quit', expect_str='ByeBye')


def do_test_repl_deinit(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console repl deinit"', expect_str='esp>')


def do_test_help_generic(dut: Dut, registration_order: str) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write(f'"esp console help command - {registration_order} registration"', expect_str='esp>')

    dut.confirm_write('help', expect_str='aaa')

    dut.expect_exact('should appear first in help')

    dut.expect(r'help\s+\[<string>\]')

    # Note: repl seems to do the line breaks by itself, this needs to be adjusted if repl changes its line width
    dut.expect_exact('Print the summary of all registered commands if no arguments are given,')
    dut.expect_exact('otherwise print summary of given command.')
    dut.expect(r'<string>\s+Name of command')

    dut.expect_exact('quit')
    dut.expect_exact('Quit REPL environment')

    dut.expect_exact('zzz')
    dut.expect_exact('should appear last in help')
    dut.expect_exact('esp>')


def do_test_help_quit(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')

    dut.confirm_write('"esp console help command - sorted registration"', expect_str='esp>')

    dut.write('help quit')

    dut.expect(r'quit\s+Quit REPL environment\s+esp>')


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console(dut: Dut) -> None:
    dut.run_all_single_board_cases(group='!ignore', timeout=120)


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_repl(dut: Dut) -> None:
    do_test_quit(dut)


@idf_parametrize(
    'target,config,embedded_services,markers',
    [('linux', 'defaults', 'idf', ())],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_linenoise_cursor_position(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write(
        '"console linenoise cursor position"',
        expect_str='Running console linenoise cursor position...',
    )
    dut.expect_exact('console linenoise cursor position:PASS')


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_sorted_registration(dut: Dut) -> None:
    do_test_help_generic(dut, 'sorted')


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_reverse_registration(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console help command - reverse registration"', expect_str='esp>')

    dut.confirm_write('help', expect_str='zzz')

    dut.expect_exact('should appear last in help')

    dut.expect_exact('quit')
    dut.expect_exact('Quit REPL environment')

    dut.expect(r'help\s+\[<string>\]')

    # Note: repl seems to do the line breaks by itself, this needs to be adjusted if repl changes its line width
    dut.expect_exact('Print the summary of all registered commands if no arguments are given,')
    dut.expect_exact('otherwise print summary of given command.')
    dut.expect(r'<string>\s+Name of command')

    dut.expect_exact('aaa')
    dut.expect_exact('should appear first in help')
    dut.expect_exact('esp>')


@idf_parametrize('config', ['sorted'], indirect=['config'])
@idf_parametrize('target', ['linux'], indirect=['target'])
def test_console_sorted_help_sorted_registration(dut: Dut) -> None:
    do_test_help_generic(dut, 'sorted')


@idf_parametrize('config', ['sorted'], indirect=['config'])
@idf_parametrize('target', ['linux'], indirect=['target'])
def test_console_sorted_help_reverse_registration(dut: Dut) -> None:
    do_test_help_generic(dut, 'reverse')


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_quit(dut: Dut) -> None:
    do_test_help_quit(dut)


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_verbose_level_0(dut: Dut) -> None:
    help_verbose_info = 'Print the summary of all registered commands if no arguments are given,'
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console help command - set verbose level = 0"', expect_str='esp>')

    # verify help command
    dut.write('help')
    dut.write('help')
    dut.expect_exact('help', not_matching=help_verbose_info)


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_verbose_level_1(dut: Dut) -> None:
    help_verbose_info = 'Print the summary of all registered commands if no arguments are given,'
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console help command - set verbose level = 1"', expect_str='esp>')

    # verify help command
    dut.write('help')
    dut.expect_exact(help_verbose_info)


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_verbose_subcommand(dut: Dut) -> None:
    help_verbose_info = 'Print the summary of all registered commands if no arguments are given,'
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console help command - --verbose sub command"', expect_str='esp>')

    # verify help --verbose=0 subcommand
    dut.write('help --verbose=0')
    dut.write('help --verbose=0')
    dut.expect_exact('help --verbose=0', not_matching=help_verbose_info)

    # verify help --verbose=1 subcommand
    dut.write('help --verbose=1')
    dut.expect_exact(help_verbose_info)


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_deregister(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console deregister commands"', expect_str='esp>')

    dut.write('help')

    # in the test sequence, command a is registered before registering command z, then
    # command a is deregistered; therefore, console shall not print command a's description
    cmd_a_description, cmd_z_description = 'should appear first in help', 'should appear last in help'
    dut.expect_exact(cmd_z_description, not_matching=cmd_a_description)


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('linux', 'defaults', 'idf', ()),
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_help_re_register(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console re-register commands"', expect_str='esp>')

    dut.write('help')

    dut.expect_exact('should appear last in help')
    dut.expect_exact('should appear first in help')


@idf_parametrize(
    'target,config,embedded_services,markers',
    [
        ('esp32', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32c3', 'defaults', 'esp,idf', (pytest.mark.generic,)),
        ('esp32', 'defaults', 'idf,qemu', (pytest.mark.qemu,)),
    ],
    indirect=['target', 'config', 'embedded_services'],
)
def test_console_custom_uart_repl(dut: Dut) -> None:
    dut.expect_exact('Press ENTER to see the list of tests')
    dut.confirm_write('"esp console repl custom_uart test"', expect_str='Running repl on UART1')

    # make sure that global stdout has not been changed
    dut.expect_exact('ByeBye')
