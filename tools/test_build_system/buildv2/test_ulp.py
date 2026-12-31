# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import hashlib
import json
import os
import re
import subprocess
from pathlib import Path

import pytest
from test_build_system_helpers import EnvDict
from test_build_system_helpers import IdfPyFunc
from test_build_system_helpers import append_to_file
from test_build_system_helpers import normalize_output
from test_build_system_helpers import replace_in_file
from test_build_system_helpers import run_idf_py

FULL_PROJECT_APIS = (
    'ulp_project_init',
    'ulp_project_default',
    'ulp_build_executable',
)

LEGACY_PROJECT_APIS = (
    'ulp_apply_default_options',
    'ulp_apply_default_sources',
)

ALL_APIS = FULL_PROJECT_APIS + LEGACY_PROJECT_APIS


def _cmake_path(path: Path) -> str:
    return path.resolve().as_posix()


def _write_api_probe_project(project_dir: Path, entry_point: str, add_native_executable: bool) -> None:
    native_executable = 'add_executable(${ULP_APP_NAME} main.c)' if add_native_executable else ''
    if entry_point == 'ulp_project':
        pre_project_include = f'include({entry_point})'
        post_project_include = ''
    else:
        pre_project_include = ''
        post_project_include = f'include({entry_point})'

    (project_dir / 'sdkconfig.h').write_text('', encoding='utf-8')
    (project_dir / 'main.c').write_text('int main(void) { return 0; }\n', encoding='utf-8')
    (project_dir / 'sdkconfig.cmake').write_text(
        '\n'.join(
            (
                'set(CONFIG_ULP_COPROC_ENABLED y)',
                'set(CONFIG_ULP_COPROC_TYPE_LP_CORE y)',
                '',
            )
        ),
        encoding='utf-8',
    )
    (project_dir / 'CMakeLists.txt').write_text(
        f"""
cmake_minimum_required(VERSION 3.22)

{pre_project_include}
project(ulp_api_probe C CXX ASM)
{native_executable}

{post_project_include}

set(api_commands_file "${{CMAKE_BINARY_DIR}}/api_commands.txt")
file(WRITE "${{api_commands_file}}" "")
foreach(name IN ITEMS {' '.join(ALL_APIS)})
    if(COMMAND ${{name}})
        file(APPEND "${{api_commands_file}}" "${{name}}=1\\n")
    else()
        file(APPEND "${{api_commands_file}}" "${{name}}=0\\n")
    endif()
endforeach()
""",
        encoding='utf-8',
    )


def _read_api_commands(commands_file: Path) -> dict[str, bool]:
    return {
        name: value == '1'
        for name, value in (line.split('=', 1) for line in commands_file.read_text(encoding='utf-8').splitlines())
    }


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


# The configuration the lp_core full subproject test app's ULP program is
# built with.
ULP_CONFIG_DIR = Path('build/subprojects/ulp_build_system_example/config')


def _assert_import_is_clean(output: str) -> None:
    assert 'resolves them to other values' not in output and 'Check that the names are right' not in output, output


def _add_with_ulp_subproject_add(app_dir: Path) -> None:
    # ulp_subproject_add() gives the ULP project a configuration of its own.
    replace_in_file(app_dir / 'main/CMakeLists.txt', 'ulp_add_project(', 'ulp_subproject_add(')


@pytest.mark.parametrize(
    'entry_point,add_native_executable,expected_available,expected_unavailable',
    (
        (
            'ulp_project',
            False,
            FULL_PROJECT_APIS,
            LEGACY_PROJECT_APIS,
        ),
        (
            'IDFULPProject',
            True,
            LEGACY_PROJECT_APIS,
            FULL_PROJECT_APIS,
        ),
    ),
    ids=('full_project_entry_point', 'legacy_project_entry_point'),
)
def test_ulp_cmake_api_availability(
    tmp_path: Path,
    entry_point: str,
    add_native_executable: bool,
    expected_available: tuple[str, ...],
    expected_unavailable: tuple[str, ...],
) -> None:
    # Full ULP subprojects and legacy ULP child projects intentionally expose
    # different CMake API surfaces. Configure a minimal child project through
    # each entry point and verify that only the expected commands exist.
    idf_path = Path(os.environ['IDF_PATH'])
    project_dir = tmp_path / 'project'
    build_dir = tmp_path / 'build'
    project_dir.mkdir()
    _write_api_probe_project(project_dir, entry_point, add_native_executable)
    ulp_subproject_dir = idf_path / 'components' / 'ulp' / 'subproject'
    lp_core_toolchain = ulp_subproject_dir / 'components' / 'lp_core' / 'toolchain-lp-core-riscv.cmake'

    cmake_args = (
        'cmake',
        '-G',
        'Ninja',
        '-S',
        _cmake_path(project_dir),
        '-B',
        _cmake_path(build_dir),
        f'-DCMAKE_MODULE_PATH={_cmake_path(ulp_subproject_dir)}',
        f'-DCMAKE_TOOLCHAIN_FILE={_cmake_path(lp_core_toolchain)}',
        f'-DIDF_PATH={_cmake_path(idf_path)}',
        '-DIDF_TARGET=esp32c6',
        f'-DSDKCONFIG_CMAKE={_cmake_path(project_dir / "sdkconfig.cmake")}',
        f'-DSDKCONFIG_HEADER={_cmake_path(project_dir / "sdkconfig.h")}',
        '-D__ULP_BUILDV2=1',
        '-DULP_APP_NAME=ulp_api_probe',
        '-DULP_TYPE=lp_core',
        '-DIDF_BUILD_V2=y',
        '-DIDF_CUSTOM_TOOLCHAIN=1',
    )
    result = subprocess.run(
        cmake_args,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=False,
    )

    assert result.returncode == 0, result.stdout

    command_availability = _read_api_commands(build_dir / 'api_commands.txt')
    for name in expected_available:
        assert command_availability[name], f'{name} should be available'
    for name in expected_unavailable:
        assert not command_availability[name], f'{name} should not be available'


@pytest.mark.test_app_copy('components/ulp/test_apps/ulp_fsm')
def test_ulp_embed_binary_builds_v2_child_project(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # Legacy ulp_embed_binary() callers are built through the builtin ULP child
    # project as a CMake v2 subproject. The child references parent-owned ULP
    # sources by path, so editing those sources must still rebuild the child
    # artifact on the next parent build.
    idf_py('-DIDF_TARGET=esp32', '-DSDKCONFIG=build/sdkconfig', 'build')

    ulp_binary_dirs = sorted(p for p in Path('build/subprojects').glob('*') if p.is_dir())
    assert len(ulp_binary_dirs) == 1

    ulp_binary_dir = ulp_binary_dirs[0]
    ulp_binary = ulp_binary_dir / f'{ulp_binary_dir.name}.bin'
    assert ulp_binary.exists()
    original_ulp_binary_hash = _sha256(ulp_binary)

    ulp_source = test_app_copy / 'main/ulp/test_jumps.S'
    ulp_source.write_text(
        ulp_source.read_text(encoding='utf-8')
        + '\n\t.global rebuild_dependency_probe\n'
        + 'rebuild_dependency_probe:\n'
        + '\t.long 0x1234\n',
        encoding='utf-8',
    )

    idf_py('build')
    assert _sha256(ulp_binary) != original_ulp_binary_hash


@pytest.mark.test_app_copy('examples/system/ulp/ulp_riscv/interrupts')
def test_ulp_embed_binary_uses_parent_project_config(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # Legacy ulp_embed_binary() sources are compiled as part of the builtin ULP
    # child project, but still rely on project-local CONFIG_* symbols from the
    # parent app's Kconfig.projbuild.
    idf_py('-DIDF_TARGET=esp32s2', '-DSDKCONFIG=build/sdkconfig', 'build')

    # The ulp component, which the ULP project discovers, declares the config
    # options that describe the ULP program. The ULP project reads the values
    # the application sets.
    assert 'CONFIG_ULP_RISCV_INTERRUPT_ENABLE=y' in Path('build/sdkconfig').read_text()
    resolved = sorted(Path('build/subprojects').glob('*/config/sdkconfig.h'))
    assert resolved, 'the ULP program was built without a configuration'
    assert '#define CONFIG_ULP_RISCV_INTERRUPT_ENABLE 1' in resolved[0].read_text(), (
        "a ULP program that keeps no configuration of its own is missing the application's config value"
    )


@pytest.mark.test_app_copy('examples/system/ulp/lp_core/lp_uart/lp_uart_echo')
def test_ulp_embed_binary_builds_with_tee(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    append_to_file(Path('sdkconfig.defaults'), '\nCONFIG_SECURE_ENABLE_TEE=y\n')
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'lp_core_main')

    assert 'CONFIG_SECURE_ENABLE_TEE=y' in Path('build/sdkconfig').read_text().splitlines()
    assert Path('build/subprojects/lp_core_main/lp_core_main.bin').exists()


@pytest.mark.test_app_copy('examples/system/ulp/lp_core/lp_uart/lp_uart_echo')
def test_ulp_program_can_provide_its_own_log_function(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # ESP_LOGI() calls esp_log(), which this ULP program defines itself.
    append_to_file(
        Path('main/lp_core/main.c'),
        """
#include "esp_log.h"
void esp_log(esp_log_config_t config, const char *tag, const char *format, ...) { }
uint32_t esp_log_timestamp(void) { return 0; }
__attribute__((used, retain)) void log_hello(void) { ESP_LOGI("ulp", "hello"); }
""",
    )
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'lp_core_main')

    assert Path('build/subprojects/lp_core_main/lp_core_main.bin').exists()


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_regenerates_config_from_parent_sdkconfig(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # Full ULP subprojects use the parent sdkconfig as their source of truth.
    # Changing the parent config should regenerate the child's sdkconfig.cmake.
    assert test_app_copy.exists()

    sdkconfig = Path('build/sdkconfig')

    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'build')
    ulp_sdkconfig_cmake_files = sorted(Path('build/subprojects').glob('*/config/sdkconfig.cmake'))
    assert len(ulp_sdkconfig_cmake_files) == 1
    ulp_sdkconfig_cmake = ulp_sdkconfig_cmake_files[0]
    assert 'set(CONFIG_ULP_COPROC_RESERVE_MEM "4096")' in ulp_sdkconfig_cmake.read_text()

    replace_in_file(sdkconfig, 'CONFIG_ULP_COPROC_RESERVE_MEM=4096', 'CONFIG_ULP_COPROC_RESERVE_MEM=8192')

    idf_py('build')
    assert 'set(CONFIG_ULP_COPROC_RESERVE_MEM "8192")' in ulp_sdkconfig_cmake.read_text()


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_keeps_its_own_configuration(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # Options declared by the ULP project's own components, one of them resolved
    # by the component manager from a path, can be set, are written back, and
    # do not appear in the application's configuration.
    _add_with_ulp_subproject_add(test_app_copy)
    app_sdkconfig = Path('build/sdkconfig')
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')

    # The ULP program is listed in the application's project_description.json
    # under the name given to ulp_subproject_add(), so that an IDE can open its
    # configuration, and the application has the <name>-config-report target
    # and the other configuration targets.
    description = json.loads(Path('build/project_description.json').read_text())
    subprojects = description['subprojects']
    assert [s['name'] for s in subprojects] == ['ulp_build_system_example'], subprojects
    assert Path(subprojects[0]['config_file']) == (test_app_copy / 'main/ulp/sdkconfig').resolve(), subprojects
    idf_py('ulp_build_system_example-config-report')
    assert (ULP_CONFIG_DIR / 'kconfig_parse_report.json').exists()

    ulp_sdkconfig = Path('main/ulp/sdkconfig')
    assert ulp_sdkconfig.exists(), 'the ULP project has no configuration file in its project root'

    child_only = ('CONFIG_ULP_SUM_ENABLED', 'CONFIG_ULP_MATH_ENABLED', 'CONFIG_ULP_CLAMP_MAX_VALUE')
    written = ulp_sdkconfig.read_text()
    for option in child_only:
        assert option in written, f'{option} was not written back by the ULP project'

    for path in (app_sdkconfig, Path('build/config/sdkconfig.h')):
        contents = path.read_text()
        for option in child_only:
            assert option not in contents, f'{option} was found in {path}'
    # kconfgen writes the keys of sdkconfig.json without the CONFIG_ prefix.
    app_json = json.loads(Path('build/config/sdkconfig.json').read_text())
    assert 'IDF_TARGET' in app_json
    for option in child_only:
        assert option.removeprefix('CONFIG_') not in app_json, f'{option} was found in sdkconfig.json'

    # Setting one takes effect in the ULP project and stays out of the application.
    replace_in_file(ulp_sdkconfig, 'CONFIG_ULP_CLAMP_MAX_VALUE=255', 'CONFIG_ULP_CLAMP_MAX_VALUE=100')
    idf_py('ulp_build_system_example')

    assert '#define CONFIG_ULP_CLAMP_MAX_VALUE 100' in (ULP_CONFIG_DIR / 'sdkconfig.h').read_text()
    assert 'CONFIG_ULP_CLAMP_MAX_VALUE' not in app_sdkconfig.read_text()


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_config_is_regenerated_by_set_target(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # set-target moves the ULP project's sdkconfig to sdkconfig.old, and the
    # next configure generates it from scratch for the new target, as it does
    # the application's.
    _add_with_ulp_subproject_add(test_app_copy)
    idf_py('set-target', 'esp32c6')
    idf_py('ulp_build_system_example-configure')

    ulp_sdkconfig = Path('main/ulp/sdkconfig')
    replace_in_file(ulp_sdkconfig, 'CONFIG_ULP_CLAMP_MAX_VALUE=255', 'CONFIG_ULP_CLAMP_MAX_VALUE=100')

    idf_py('set-target', 'esp32p4')
    old = Path('main/ulp/sdkconfig.old').read_text()
    assert 'CONFIG_ULP_CLAMP_MAX_VALUE=100' in old, 'the value set before set-target is not in sdkconfig.old'
    assert 'CONFIG_IDF_TARGET="esp32c6"' in old
    idf_py('ulp_build_system_example-configure')

    written = ulp_sdkconfig.read_text()
    assert 'CONFIG_ULP_CLAMP_MAX_VALUE=255' in written, 'a value of the old sdkconfig was kept'
    assert 'CONFIG_IDF_TARGET="esp32p4"' in written, 'the ULP configuration was not generated for the new target'


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_links_against_the_application_reservation(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # The application reserves the memory the ULP program is linked into. The
    # ULP project imports that value from the application's configuration.
    _add_with_ulp_subproject_add(test_app_copy)
    sdkconfig = Path('build/sdkconfig')
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'reconfigure')

    replace_in_file(sdkconfig, 'CONFIG_ULP_COPROC_RESERVE_MEM=4096', 'CONFIG_ULP_COPROC_RESERVE_MEM=8192')
    idf_py('ulp_build_system_example')

    ulp_sdkconfig = Path('main/ulp/sdkconfig').read_text()
    assert 'CONFIG_ULP_COPROC_RESERVE_MEM=8192' in ulp_sdkconfig, ulp_sdkconfig

    scripts = sorted(Path('build/subprojects').glob('*/esp-idf/lp_core/ld/*.ld'))
    assert scripts, 'the ULP program was linked with no generated script'
    linked = '\n'.join(script.read_text() for script in scripts)
    assert '8192 & ~' in linked, 'the ULP program was not linked from the application reservation'


def _lp_core_mem_start() -> int:
    """Where the LP core program was linked, read from the map file.

    The linker script states this as a sum of everything reserved before the
    program, and how many terms that is depends on the target. The map file
    contains the resolved address instead.
    """
    maps = sorted(Path('build/subprojects').glob('*/*.map'))
    assert maps, 'the ULP program produced no map file'
    origin = re.search(r'^vector_table\s+(0x[0-9a-fA-F]+)', maps[0].read_text(errors='ignore'), re.M)
    assert origin, f'no vector_table origin in {maps[0]}'
    return int(origin.group(1), 0)


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_follows_the_application_rtc_reservation(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # The LP core program is linked above whatever the application reserved at
    # the start of RTC RAM. The program derives that reservation itself, in
    # esp_system's ld.common, from config options the bootloader declares, and
    # it imports their values from the application.
    # esp32p4 has an LP ROM, which puts the reservation in front of the program.
    _add_with_ulp_subproject_add(test_app_copy)
    idf_py('-DIDF_TARGET=esp32p4', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example')
    before = _lp_core_mem_start()

    # With the application's defaults the ULP program derives what the
    # application derives.
    _assert_derived_options_match()

    reserved = 0x200
    append_to_file(
        Path('build/sdkconfig'),
        f'\nCONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC=y\nCONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC_SIZE={reserved:#x}\n',
    )
    idf_py('ulp_build_system_example')

    ulp_sdkconfig = Path('main/ulp/sdkconfig').read_text()
    assert 'CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC=y' in ulp_sdkconfig, ulp_sdkconfig
    assert f'CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC_SIZE={reserved:#x}' in ulp_sdkconfig, ulp_sdkconfig
    assert _lp_core_mem_start() == before + reserved, 'the ULP program was not moved by what the application reserved'


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_reads_the_program_options_from_the_application(
    idf_py: IdfPyFunc, test_app_copy: Path
) -> None:
    # The config options describing the ULP program are set in the
    # application's configuration, as for a ULP program without a configuration
    # of its own, and the ULP project imports them.
    _add_with_ulp_subproject_add(test_app_copy)
    option = 'CONFIG_ULP_HP_UART_CONSOLE_PRINT'
    append_to_file(Path('sdkconfig.defaults'), f'\n{option}=y\n')
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')

    assert f'{option}=y' in Path('main/ulp/sdkconfig').read_text(), 'the ULP project did not import the config option'
    ulp_sdkconfig_h = (ULP_CONFIG_DIR / 'sdkconfig.h').read_text()
    assert f'#define {option} 1' in ulp_sdkconfig_h, ulp_sdkconfig_h
    # lp_core_print.c prints on the application's console UART.
    assert '#define CONFIG_ESP_CONSOLE_UART_NUM 0' in ulp_sdkconfig_h, ulp_sdkconfig_h


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_uses_the_application_clock_source(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # The LP core delay functions compute the clock frequency from the clock
    # source the application selects, a choice that the ULP project imports.
    _add_with_ulp_subproject_add(test_app_copy)
    append_to_file(Path('sdkconfig.defaults'), '\nCONFIG_RTC_FAST_CLK_SRC_XTAL=y\n')
    idf_py('-DIDF_TARGET=esp32p4', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')
    ulp_sdkconfig_h = (ULP_CONFIG_DIR / 'sdkconfig.h').read_text()
    assert '#define CONFIG_RTC_FAST_CLK_SRC_XTAL 1' in ulp_sdkconfig_h
    assert 'CONFIG_RTC_FAST_CLK_SRC_RC_FAST' not in ulp_sdkconfig_h


# Config options without a prompt that the ULP program reads. kconfgen derives
# them from other config options, so the ULP project imports those, and must
# derive the same values as the application. components/ulp/project_include.cmake
# lists them with the config options the ULP project imports.
DERIVED_ULP_OPTIONS = (
    'ULP_SHARED_MEM',
    'BOOTLOADER_RESERVE_RTC_MEM',
    'BOOTLOADER_RESERVE_RTC_SIZE',
    'SECURE_BOOT_ROM_FAST_WAKE_RESERVE_SIZE',
    'FREERTOS_NUMBER_OF_CORES',
    'P4_REV3_MSPI_CRASH_AFTER_POWER_UP_WORKAROUND',
    'P4_REV3_MSPI_WORKAROUND_SIZE',
    'ESP_CONSOLE_UART_NUM',
)


def _assert_derived_options_match(ulp_config_dir: Path = ULP_CONFIG_DIR) -> dict:
    application = json.loads(Path('build/config/sdkconfig.json').read_text())
    ulp: dict = json.loads((ulp_config_dir / 'sdkconfig.json').read_text())
    for option in DERIVED_ULP_OPTIONS:
        assert application.get(option) == ulp.get(option), (option, application.get(option), ulp.get(option))
    return ulp


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
@pytest.mark.parametrize(
    'target,settings,fast_wake_size',
    (
        (
            'esp32p4',
            'CONFIG_FREERTOS_UNICORE=y\nCONFIG_ESP_CONSOLE_UART_CUSTOM=y\nCONFIG_ESP_CONSOLE_UART_CUSTOM_NUM_1=y\n'
            'CONFIG_BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP=y\nCONFIG_ESP32P4_SELECTS_REV_LESS_V3=y\n'
            'CONFIG_ESP32P4_REV_MIN_100=y\nCONFIG_SECURE_BOOT=y\nCONFIG_SECURE_BOOT_INSECURE=y\n'
            'CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=n\n',
            0,
        ),
        ('esp32c6', 'CONFIG_BOOTLOADER_FACTORY_RESET=y\nCONFIG_ESP_CONSOLE_UART_CUSTOM=y\n', 0),
        # The ROM of the esp32c6 reserves memory for a secure boot fast wake up.
        ('esp32c6', 'CONFIG_SECURE_BOOT=y\nCONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=n\n', 32),
    ),
    ids=('p4-changed', 'c6-changed', 'c6-secure-boot'),
)
def test_ulp_full_project_derives_what_the_application_derives(
    idf_py: IdfPyFunc, test_app_copy: Path, target: str, settings: str, fast_wake_size: int
) -> None:
    # test_ulp_full_project_follows_the_application_rtc_reservation checks the
    # defaults of the esp32p4.
    _add_with_ulp_subproject_add(test_app_copy)
    append_to_file(Path('sdkconfig.defaults'), f'\n{settings}')
    configured = idf_py(f'-DIDF_TARGET={target}', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')
    _assert_import_is_clean(configured.stdout + configured.stderr)

    ulp = _assert_derived_options_match()
    assert ulp['FREERTOS_NUMBER_OF_CORES'] == 1
    assert ulp['SECURE_BOOT_ROM_FAST_WAKE_RESERVE_SIZE'] == fast_wake_size


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_follows_secure_boot_of_the_application(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # CONFIG_SECURE_BOOT without CONFIG_SECURE_BOOT_INSECURE hides the option
    # below. The ULP project imports CONFIG_SECURE_BOOT, so the option is hidden
    # in the ULP project too.
    _add_with_ulp_subproject_add(test_app_copy)
    option = 'CONFIG_BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP'
    append_to_file(Path('sdkconfig.defaults'), f'\n{option}=y\n')
    idf_py('-DIDF_TARGET=esp32p4', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')
    ulp_sdkconfig = test_app_copy / 'main/ulp/sdkconfig'
    assert f'{option}=y' in ulp_sdkconfig.read_text()

    append_to_file(Path('build/sdkconfig'), 'CONFIG_SECURE_BOOT=y\nCONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=n\n')
    idf_py('ulp_build_system_example-configure')
    assert f'{option}=y' not in Path('build/sdkconfig').read_text()
    assert f'{option}=y' not in ulp_sdkconfig.read_text()
    _assert_derived_options_match()


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_follows_tee_of_the_application(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # CONFIG_SECURE_ENABLE_TEE hides the option below. The ULP project imports
    # CONFIG_SECURE_ENABLE_TEE, so the option is hidden in the ULP project too.
    _add_with_ulp_subproject_add(test_app_copy)
    option = 'CONFIG_ULP_COPROC_RUN_FROM_HP_MEM'
    append_to_file(Path('sdkconfig.defaults'), f'\n{option}=y\n')
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')
    ulp_sdkconfig = test_app_copy / 'main/ulp/sdkconfig'
    assert f'{option}=y' in ulp_sdkconfig.read_text().splitlines()

    append_to_file(Path('build/sdkconfig'), 'CONFIG_SECURE_ENABLE_TEE=y\n')
    configured = idf_py('ulp_build_system_example-configure')
    _assert_import_is_clean(configured.stdout + configured.stderr)
    assert 'CONFIG_SECURE_ENABLE_TEE=y' in ulp_sdkconfig.read_text().splitlines()
    assert f'{option}=y' not in ulp_sdkconfig.read_text().splitlines()
    _assert_derived_options_match()
    idf_py('ulp_build_system_example')


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/fsm')
def test_ulp_fsm_project_configures_with_secure_boot_v2(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # Secure Boot V2 depends on the chip revision of the esp32, which the ULP
    # project does not import. The ROM of the esp32 reserves no memory for a
    # secure boot fast wake up, so the Secure Boot version is not imported.
    _add_with_ulp_subproject_add(test_app_copy)
    append_to_file(
        Path('sdkconfig.defaults'),
        '\nCONFIG_ESP32_REV_MIN_3=y\nCONFIG_SECURE_BOOT=y\nCONFIG_SECURE_BOOT_V2_ENABLED=y\n'
        'CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=n\n',
    )
    configured = idf_py('-DIDF_TARGET=esp32', '-DSDKCONFIG=build/sdkconfig', 'ulp_main-configure')
    _assert_import_is_clean(configured.stdout + configured.stderr)

    assert 'CONFIG_SECURE_BOOT_V2_ENABLED=y' in Path('build/sdkconfig').read_text()
    _assert_derived_options_match(Path('build/subprojects/ulp_main/config'))


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_uses_the_application_libc(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # The application's C library selects the specs the ULP program is compiled
    # with, so the ULP project imports the choice.
    _add_with_ulp_subproject_add(test_app_copy)
    append_to_file(Path('sdkconfig.defaults'), '\nCONFIG_LIBC_NEWLIB=y\n')
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')

    ulp_sdkconfig_h = (ULP_CONFIG_DIR / 'sdkconfig.h').read_text()
    assert '#define CONFIG_LIBC_NEWLIB 1' in ulp_sdkconfig_h
    assert 'CONFIG_LIBC_PICOLIBC' not in ulp_sdkconfig_h
    compile_commands = Path('build/subprojects/ulp_build_system_example/compile_commands.json').read_text()
    assert 'picolibc.specs' not in compile_commands


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_reads_the_config_options_the_application_lists(
    idf_py: IdfPyFunc, test_app_copy: Path
) -> None:
    # The application lists config options of its own components that the ULP
    # program uses, and the ULP project imports them with those of the ULP
    # coprocessor. A component that both projects discover declares them.
    _add_with_ulp_subproject_add(test_app_copy)
    settings = test_app_copy / 'components/ulp_settings'
    settings.mkdir(parents=True)
    (settings / 'CMakeLists.txt').write_text('idf_component_register()\n')
    (settings / 'Kconfig').write_text(
        'menu "ULP settings"\n'
        '    config APP_ULP_THRESHOLD\n'
        '        int "Threshold"\n'
        '        default 7\n'
        '    config APP_ULP_LABEL\n'
        '        string "Label"\n'
        '        default "front door"\n'
        'endmenu\n'
    )
    replace_in_file(
        test_app_copy / 'main/ulp/CMakeLists.txt',
        'include(',
        'set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components/ulp_settings")\ninclude(',
    )
    replace_in_file(
        test_app_copy / 'main/CMakeLists.txt',
        '"${CMAKE_CURRENT_LIST_DIR}/ulp/")',
        '"${CMAKE_CURRENT_LIST_DIR}/ulp/"\n    CONFIG_OPTIONS CONFIG_APP_ULP_THRESHOLD CONFIG_APP_ULP_LABEL)',
    )
    append_to_file(test_app_copy / 'sdkconfig.defaults', '\nCONFIG_APP_ULP_THRESHOLD=9\n')
    configured = idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')
    _assert_import_is_clean(configured.stdout + configured.stderr)

    ulp_sdkconfig_h = (ULP_CONFIG_DIR / 'sdkconfig.h').read_text()
    assert '#define CONFIG_APP_ULP_THRESHOLD 9' in ulp_sdkconfig_h, ulp_sdkconfig_h
    assert '#define CONFIG_APP_ULP_LABEL "front door"' in ulp_sdkconfig_h, ulp_sdkconfig_h
    description = json.loads(Path('build/project_description.json').read_text())
    imported = description['subprojects'][0]['imported_config']
    assert imported[-2:] == ['CONFIG_APP_ULP_THRESHOLD', 'CONFIG_APP_ULP_LABEL'], imported


@pytest.mark.parametrize(
    'target,subproject_dir,linked_artifact,custom_section,mapped_entry,symbol',
    (
        pytest.param(
            'esp32',
            'ulp_main',
            'ulp_main.sym',
            '.ulp_fsm_extra_data',
            '*libmain.a:counter.*(.ulp_fsm_extra_data .ulp_fsm_extra_data.*)',
            'ldgen_section_marker',
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/fsm')],
            id='fsm',
        ),
        pytest.param(
            'esp32s2',
            'ulp_main',
            'ulp_main.map',
            '.ulp_riscv_extra_data',
            '*libmain.a:main.*(.ulp_riscv_extra_data .ulp_riscv_extra_data.*)',
            'ldgen_section_marker',
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/riscv')],
            id='riscv',
        ),
        pytest.param(
            'esp32c6',
            'ulp_build_system_example',
            'ulp_build_system_example.map',
            '.ulp_math_fast',
            '*libulp_math.a:ulp_math.*(.ulp_math_fast .ulp_math_fast.*)',
            'ulp_math_multiply',
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')],
            id='lp_core',
        ),
    ),
)
def test_ulp_full_project_applies_component_ldgen_mapping(
    idf_py: IdfPyFunc,
    test_app_copy: Path,
    target: str,
    subproject_dir: str,
    linked_artifact: str,
    custom_section: str,
    mapped_entry: str,
    symbol: str,
) -> None:
    # These examples declare component LDFRAGMENTS and target_linker_script()
    # templates. Build the ULP child project, then check that ldgen expanded the
    # template mapping and the custom section/symbol survived the ULP link.
    idf_py(f'-DIDF_TARGET={target}', '-DSDKCONFIG=build/sdkconfig', 'build')

    ulp_project_dir = Path('build/subprojects') / subproject_dir
    processed_scripts = sorted(ulp_project_dir.glob('**/ulp_sections.ld_library_*'))
    assert processed_scripts
    assert any(mapped_entry in script.read_text(encoding='utf-8') for script in processed_scripts)

    linked_output = (ulp_project_dir / linked_artifact).read_text(encoding='utf-8')
    assert custom_section in linked_output
    assert symbol in linked_output


@pytest.mark.parametrize(
    'target,ulp_project_cmake,subproject_dir,project_replacement,enabled_languages,disabled_languages',
    (
        pytest.param(
            'esp32',
            'main/ulp/CMakeLists.txt',
            'ulp_main',
            None,
            ('ASM',),
            ('C', 'CXX'),
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/fsm')],
            id='fsm_asm_only',
        ),
        pytest.param(
            'esp32s2',
            'main/ulp/CMakeLists.txt',
            'ulp_main',
            ('project(${IDF_DEFAULT_PROJECT_NAME} C CXX ASM)', 'project(${IDF_DEFAULT_PROJECT_NAME} C ASM)'),
            ('C', 'ASM'),
            ('CXX',),
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/riscv')],
            id='riscv_c_asm',
        ),
        pytest.param(
            'esp32c6',
            'main/ulp/CMakeLists.txt',
            'ulp_build_system_example',
            ('project(${IDF_DEFAULT_PROJECT_NAME} C CXX ASM)', 'project(${IDF_DEFAULT_PROJECT_NAME} C ASM)'),
            ('C', 'ASM'),
            ('CXX',),
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')],
            id='lp_core_c_asm',
        ),
    ),
)
def test_ulp_full_project_respects_child_project_enabled_languages(
    idf_py: IdfPyFunc,
    test_app_copy: Path,
    target: str,
    ulp_project_cmake: str,
    subproject_dir: str,
    project_replacement: tuple[str, str] | None,
    enabled_languages: tuple[str, ...],
    disabled_languages: tuple[str, ...],
) -> None:
    # The ULP child project should use the languages declared by its own
    # project() call. FSM can build as an ASM-only project, while RISC-V and
    # LP-core ULP projects do not need CXX when their child project only enables
    # C and ASM.
    if project_replacement is not None:
        replace_in_file(test_app_copy / ulp_project_cmake, project_replacement[0], project_replacement[1])
    ulp_project_cmake_path = test_app_copy / ulp_project_cmake
    ulp_project_cmake_path.write_text(
        ulp_project_cmake_path.read_text(encoding='utf-8')
        + '\nget_property(ulp_enabled_languages GLOBAL PROPERTY ENABLED_LANGUAGES)\n'
        + 'file(WRITE "${CMAKE_BINARY_DIR}/enabled_languages.txt" "${ulp_enabled_languages}\\n")\n',
        encoding='utf-8',
    )

    idf_py(f'-DIDF_TARGET={target}', '-DSDKCONFIG=build/sdkconfig', 'build')

    child_languages = (
        (Path('build/subprojects') / subproject_dir / 'enabled_languages.txt').read_text(encoding='utf-8').strip()
    )
    for language in enabled_languages:
        assert language in child_languages.split(';')
    for language in disabled_languages:
        assert language not in child_languages.split(';')


@pytest.mark.test_app_copy('examples/system/ulp/lp_core/build_system')
def test_ulp_project_entry_point_without_build_system_v2_is_refused(
    default_idf_env: EnvDict, test_app_copy: Path
) -> None:
    # A ULP project that includes ulp_project stops with the steps to fix it if
    # the application is built without build system v2. IDF_BUILD_V2 is
    # removed from the environment to build the application without build
    # system v2.
    (test_app_copy / 'main' / 'ulp' / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.22)\n'
        'include(ulp_project)\n'
        'project(${IDF_DEFAULT_PROJECT_NAME} C CXX ASM)\n'
        'ulp_project_default()\n',
        encoding='utf-8',
    )

    env_without_buildv2 = dict(default_idf_env)
    env_without_buildv2.pop('IDF_BUILD_V2', None)

    # Build the ULP program only. ulp_project stops with the error when the ULP
    # project is configured.
    with pytest.raises(subprocess.CalledProcessError) as failure:
        run_idf_py(
            '-DIDF_TARGET=esp32c6', 'ulp_build_system_example', env=env_without_buildv2, workdir=str(test_app_copy)
        )

    output = normalize_output((failure.value.stdout or '') + (failure.value.stderr or ''))
    assert 'This ULP project includes ulp_project, the build system v2 entry point' in output, output
    for step in (
        'Build the application with build system v2',
        'include(IDFULPProject)',
        'Using a Custom CMake Project',
    ):
        assert step in output, output


@pytest.mark.test_app_copy('examples/system/ulp/lp_core/build_system')
def test_ulp_subproject_add_without_build_system_v2_is_refused(default_idf_env: EnvDict, test_app_copy: Path) -> None:
    # ulp_subproject_add() stops with the steps to fix the application if the
    # application is built without build system v2.
    _add_with_ulp_subproject_add(test_app_copy)
    env_without_buildv2 = dict(default_idf_env)
    env_without_buildv2.pop('IDF_BUILD_V2', None)

    with pytest.raises(subprocess.CalledProcessError) as failure:
        run_idf_py('-DIDF_TARGET=esp32c6', 'reconfigure', env=env_without_buildv2, workdir=str(test_app_copy))

    output = normalize_output((failure.value.stdout or '') + (failure.value.stderr or ''))
    for step in ('requires build system v2', 'add the ULP project with ulp_add_project()'):
        assert step in output, output


SHARED_CONFIG_CALLS = (
    pytest.param('ulp_add_project(', id='add_project'),
    pytest.param('ulp_subproject_add(', id='shared_config'),
)


def _add_ulp_project_with(app_dir: Path, call: str) -> None:
    cmakelists = app_dir / 'main/CMakeLists.txt'
    replace_in_file(cmakelists, 'ulp_add_project(', call)
    if call == 'ulp_subproject_add(':
        replace_in_file(cmakelists, '/ulp/")', '/ulp/" SHARED_CONFIG)')


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
@pytest.mark.parametrize('call', SHARED_CONFIG_CALLS)
def test_ulp_full_project_uses_the_application_config(idf_py: IdfPyFunc, test_app_copy: Path, call: str) -> None:
    # A ULP project that includes ulp_project and has components builds with
    # the application's configuration. A config option that only a component
    # of the ULP project declares gets its default value.
    _add_ulp_project_with(test_app_copy, call)
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'build')

    assert Path('build/subprojects/ulp_build_system_example/ulp_build_system_example.bin').exists()
    assert not (test_app_copy / 'main/ulp/sdkconfig').exists()
    description = json.loads(Path('build/project_description.json').read_text())
    assert description['subprojects'] == [], description['subprojects']

    ulp_sdkconfig_h = (ULP_CONFIG_DIR / 'sdkconfig.h').read_text()
    assert '#define CONFIG_ULP_COPROC_RESERVE_MEM 4096' in ulp_sdkconfig_h, ulp_sdkconfig_h
    assert '#define CONFIG_ULP_CLAMP_MAX_VALUE 255' in ulp_sdkconfig_h, ulp_sdkconfig_h
    assert 'CONFIG_ULP_CLAMP_MAX_VALUE' not in Path('build/sdkconfig').read_text()


@pytest.mark.test_app_copy('examples/system/ulp/lp_core/build_system')
@pytest.mark.parametrize('call', SHARED_CONFIG_CALLS)
def test_idfulpproject_uses_the_application_config(idf_py: IdfPyFunc, test_app_copy: Path, call: str) -> None:
    # A ULP project that includes IDFULPProject builds unchanged with the
    # application's configuration.
    _add_ulp_project_with(test_app_copy, call)
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'build')

    assert Path('build/subprojects/ulp_build_system_example/ulp_build_system_example.bin').exists()
    assert not (test_app_copy / 'main/ulp/sdkconfig').exists()
    description = json.loads(Path('build/project_description.json').read_text())
    assert description['subprojects'] == [], description['subprojects']


@pytest.mark.test_app_copy('examples/system/ulp/lp_core/build_system')
def test_idfulpproject_with_its_own_config_is_refused(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # IDFULPProject stops with the steps to fix the ULP project if
    # ulp_subproject_add() gives the ULP project a configuration of its own.
    _add_with_ulp_subproject_add(test_app_copy)

    with pytest.raises(subprocess.CalledProcessError) as failure:
        idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example')

    output = normalize_output((failure.value.stdout or '') + (failure.value.stderr or ''))
    for step in (
        'This ULP project includes IDFULPProject',
        'add SHARED_CONFIG to the ulp_subproject_add() call',
        'include(ulp_project)',
        'ulp_project_default()',
    ):
        assert step in output, output


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_reports_an_option_it_cannot_import(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # An option listed in CONFIG_OPTIONS that no component of the ULP project
    # declares cannot be imported. The error gives both values.
    _add_with_ulp_subproject_add(test_app_copy)
    settings = test_app_copy / 'components/ulp_settings'
    settings.mkdir(parents=True)
    (settings / 'CMakeLists.txt').write_text('idf_component_register()\n')
    (settings / 'Kconfig').write_text('config APP_ULP_ENABLED\n    bool "Enabled"\n    default y\n')
    replace_in_file(
        test_app_copy / 'main/CMakeLists.txt',
        '"${CMAKE_CURRENT_LIST_DIR}/ulp/")',
        '"${CMAKE_CURRENT_LIST_DIR}/ulp/"\n    CONFIG_OPTIONS CONFIG_APP_ULP_ENABLED)',
    )
    with pytest.raises(subprocess.CalledProcessError) as failure:
        idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')

    output = normalize_output((failure.value.stdout or '') + (failure.value.stderr or ''))
    assert (
        'CONFIG_APP_ULP_ENABLED: CONFIG_APP_ULP_ENABLED=y in the main project, no value in the subproject' in output
    ), output
    assert 'resolves them to other values' in output, output


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_full_project_keeps_its_configuration_where_sdkconfig_says(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # SDKCONFIG of ulp_subproject_add() is the path of the ULP project's sdkconfig,
    # relative to the ULP project's directory.
    _add_with_ulp_subproject_add(test_app_copy)
    replace_in_file(
        test_app_copy / 'main/CMakeLists.txt',
        '"${CMAKE_CURRENT_LIST_DIR}/ulp/")',
        '"${CMAKE_CURRENT_LIST_DIR}/ulp/" SDKCONFIG sdkconfig.ulp)',
    )
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'ulp_build_system_example-configure')

    ulp_sdkconfig = test_app_copy / 'main/ulp/sdkconfig.ulp'
    assert 'CONFIG_ULP_CLAMP_MAX_VALUE=255' in ulp_sdkconfig.read_text()
    assert not (test_app_copy / 'main/ulp/sdkconfig').exists()
    description = json.loads(Path('build/project_description.json').read_text())
    assert Path(description['subprojects'][0]['config_file']) == ulp_sdkconfig.resolve(), description['subprojects']


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_two_ulp_programs_from_one_directory_share_one_sdkconfig(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # Two ULP programs built from one directory use the sdkconfig in it, as the
    # executables of one application do, and are configured one at a time.
    _add_with_ulp_subproject_add(test_app_copy)
    append_to_file(
        test_app_copy / 'main/CMakeLists.txt',
        '\nulp_subproject_add("ulp_second" "${CMAKE_CURRENT_LIST_DIR}/ulp/" PREFIX "ulp_second_")\n',
    )
    idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'build')

    description = json.loads(Path('build/project_description.json').read_text())
    subprojects = {s['name']: s for s in description['subprojects']}
    assert sorted(subprojects) == ['ulp_build_system_example', 'ulp_second'], subprojects
    ulp_sdkconfig = (test_app_copy / 'main/ulp/sdkconfig').resolve()
    assert {Path(s['config_file']) for s in subprojects.values()} == {ulp_sdkconfig}, subprojects
    for name in subprojects:
        assert Path(f'build/subprojects/{name}/{name}.bin').exists(), name


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_subproject_add_refuses_sdkconfig_with_shared_config(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    _add_with_ulp_subproject_add(test_app_copy)
    replace_in_file(test_app_copy / 'main/CMakeLists.txt', '/ulp/")', '/ulp/" SHARED_CONFIG SDKCONFIG sdkconfig.ulp)')

    with pytest.raises(subprocess.CalledProcessError) as failure:
        idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'reconfigure')

    output = normalize_output((failure.value.stdout or '') + (failure.value.stderr or ''))
    assert 'ulp_subproject_add() is given CONFIG_OPTIONS or SDKCONFIG with SHARED_CONFIG' in output, output


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_subproject_add_refuses_unknown_arguments(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # ulp_subproject_add() stops at a misspelled keyword, which would select
    # another configuration.
    _add_with_ulp_subproject_add(test_app_copy)
    replace_in_file(test_app_copy / 'main/CMakeLists.txt', '/ulp/")', '/ulp/" SHARED_CONFIGS)')

    with pytest.raises(subprocess.CalledProcessError) as failure:
        idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'reconfigure')

    output = normalize_output((failure.value.stdout or '') + (failure.value.stderr or ''))
    assert "ulp_subproject_add() is given the unknown arguments 'SHARED_CONFIGS'" in output, output


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/lp_core')
def test_ulp_subproject_add_refuses_sdkconfig_without_a_path(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # SDKCONFIG given an unset variable would select the sdkconfig in the ULP
    # project's directory.
    _add_with_ulp_subproject_add(test_app_copy)
    replace_in_file(test_app_copy / 'main/CMakeLists.txt', '/ulp/")', '/ulp/" SDKCONFIG ${UNSET_ULP_SDKCONFIG})')

    with pytest.raises(subprocess.CalledProcessError) as failure:
        idf_py('-DIDF_TARGET=esp32c6', '-DSDKCONFIG=build/sdkconfig', 'reconfigure')

    output = normalize_output((failure.value.stdout or '') + (failure.value.stderr or ''))
    assert 'ulp_subproject_add() is given SDKCONFIG without a path' in output, output


@pytest.mark.test_app_copy('examples/system/ulp/lp_core/lp_core_own_config')
def test_ulp_example_program_keeps_its_own_configuration(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # The lp_core_own_config example adds its ULP program with
    # ulp_subproject_add(), so the ULP program keeps a configuration of its own
    # in its project directory. Its option is set from its sdkconfig.defaults
    # and is not in the application's.
    idf_py('-DIDF_TARGET=esp32c6', 'build')

    sensor_sdkconfig = test_app_copy / 'main/sensor/sdkconfig'
    assert 'CONFIG_SENSOR_SAMPLE_RATE_HZ=100' in sensor_sdkconfig.read_text().splitlines()
    sdkconfig_h = Path('build/subprojects/sensor/config/sdkconfig.h').read_text().splitlines()
    assert '#define CONFIG_SENSOR_SAMPLE_RATE_HZ 100' in sdkconfig_h
    assert 'CONFIG_SENSOR_SAMPLE_RATE_HZ' not in (test_app_copy / 'sdkconfig').read_text()
    assert Path('build/subprojects/sensor/sensor.bin').exists()

    description = json.loads(Path('build/project_description.json').read_text())
    assert [s['name'] for s in description['subprojects']] == ['sensor'], description['subprojects']
    assert Path(description['subprojects'][0]['config_file']) == sensor_sdkconfig.resolve()
    idf_py('sensor-config-report')
    assert Path('build/subprojects/sensor/config/kconfig_parse_report.json').exists()


# Stands in for the menuconfig UI, which kconfgen imports from esp_menuconfig.
# It sets the config option of the ULP project and saves, as a user would.
MENUCONFIG_SETS_SCALE = """
import os


def menuconfig(kconf):
    kconf.syms['ULP_TEST_SCALE'].set_value('3')
    kconf.write_config(os.environ['KCONFIG_CONFIG'])
    return True
"""

# Stands in for the menuconfig UI. It prints the configuration file it was
# opened on and saves nothing.
MENUCONFIG_OPENS = """
import os


def menuconfig(kconf):
    print('menuconfig opened ' + os.environ['KCONFIG_CONFIG'])
    return True
"""

ULP_SCALE_KCONFIG = """
menu "ULP test"
    config ULP_TEST_SCALE
        int "Scale"
        default 1
endmenu
"""


def _use_stand_in(project: Path, env: EnvDict, source: str) -> None:
    stand_in = project / 'stand_in' / 'esp_menuconfig'
    stand_in.mkdir(parents=True)
    (stand_in / '__init__.py').write_text(source)
    env['PYTHONPATH'] = os.pathsep.join(filter(None, [str(stand_in.parent), env.get('PYTHONPATH')]))


def _ulp_config_file(name: str) -> Path:
    # The test apps keep the ULP project's configuration in the build
    # directory, given with SDKCONFIG to ulp_subproject_add().
    description = json.loads(Path('build/project_description.json').read_text())
    subprojects = description['subprojects']
    assert [s['name'] for s in subprojects] == [name], subprojects
    return Path(subprojects[0]['config_file']).resolve()


def _select_own_config(app_dir: Path) -> None:
    # The test app adds its ULP program with ulp_subproject_add() when this
    # option is set.
    append_to_file(app_dir / 'sdkconfig.defaults', '\nCONFIG_TEST_ULP_OWN_CONFIG=y\n')


@pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/multi_binary')
def test_ulp_multi_binary_project_has_one_configuration(
    idf_py: IdfPyFunc, default_idf_env: EnvDict, test_app_copy: Path
) -> None:
    # The ULP project builds two executables with its one configuration.
    # ulp_multi_binary-menuconfig and ulp_multi_binary-save-defconfig work on
    # that configuration.
    (test_app_copy / 'main/ulp/components/ulp_shared/Kconfig').write_text(ULP_SCALE_KCONFIG)
    _select_own_config(test_app_copy)
    _use_stand_in(test_app_copy, default_idf_env, MENUCONFIG_SETS_SCALE)
    idf_py('-DIDF_TARGET=esp32c6', 'reconfigure')
    ulp_sdkconfig = _ulp_config_file('ulp_multi_binary')
    assert ulp_sdkconfig == Path('build/sdkconfig.ulp').resolve()

    idf_py('ulp_multi_binary-menuconfig')
    assert 'CONFIG_ULP_TEST_SCALE=3' in ulp_sdkconfig.read_text().splitlines()
    assert 'ULP_TEST_SCALE' not in (test_app_copy / 'sdkconfig').read_text()

    idf_py('build')
    subproject = Path('build/subprojects/ulp_multi_binary')
    assert list(subproject.rglob('sdkconfig.h')) == [subproject / 'config/sdkconfig.h']
    assert '#define CONFIG_ULP_TEST_SCALE 3' in (subproject / 'config/sdkconfig.h').read_text().splitlines()
    for executable in ('add', 'multiply'):
        assert (subproject / f'{executable}.bin').exists(), f'{executable}.bin was not built'

    idf_py('ulp_multi_binary-save-defconfig')
    defaults = (test_app_copy / 'main/ulp/sdkconfig.defaults').read_text()
    assert 'CONFIG_ULP_TEST_SCALE=3' in defaults.splitlines(), defaults


@pytest.mark.parametrize(
    'target',
    [
        pytest.param(
            'esp32',
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/fsm')],
            id='fsm',
        ),
        pytest.param(
            'esp32s3',
            marks=[pytest.mark.test_app_copy('tools/test_apps/system/ulp/full_subproject/riscv')],
            id='riscv',
        ),
    ],
)
def test_ulp_fsm_and_riscv_projects_keep_their_own_configuration(
    idf_py: IdfPyFunc, default_idf_env: EnvDict, test_app_copy: Path, target: str
) -> None:
    # An FSM or RISC-V ULP project added with ulp_subproject_add() keeps a
    # configuration of its own for the application's target, and
    # ulp_main-menuconfig opens it.
    _select_own_config(test_app_copy)
    _use_stand_in(test_app_copy, default_idf_env, MENUCONFIG_OPENS)
    idf_py(f'-DIDF_TARGET={target}', 'build')

    ulp_sdkconfig = _ulp_config_file('ulp_main')
    assert ulp_sdkconfig == Path('build/sdkconfig.ulp').resolve()
    assert f'CONFIG_IDF_TARGET="{target}"' in ulp_sdkconfig.read_text().splitlines()
    assert Path('build/subprojects/ulp_main/ulp_main.bin').exists()

    opened = idf_py('ulp_main-menuconfig')
    match = re.search(r'menuconfig opened (.+)', opened.stdout)
    assert match, opened.stdout
    assert Path(match.group(1).strip()).resolve() == ulp_sdkconfig
