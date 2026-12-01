# SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import json
import logging
import os
import re
import shutil
import subprocess
from pathlib import Path
from typing import Tuple

import pytest
from test_build_system_helpers import EnvDict
from test_build_system_helpers import IdfPyFunc
from test_build_system_helpers import append_to_file
from test_build_system_helpers import file_contains
from test_build_system_helpers import replace_in_file
from test_build_system_helpers import run_cmake
from test_build_system_helpers import run_cmake_and_build


def test_build_custom_cmake_project(test_app_copy: Path) -> None:
    # Test is compatible with any target. Random targets in the list are selected for performance reasons
    for target in ['esp32', 'esp32s3', 'esp32c6', 'esp32h2']:
        logging.info(f'Test build ESP-IDF as a library to a custom CMake projects for {target}')
        idf_path = Path(os.environ['IDF_PATH'])
        run_cmake_and_build(
            str(idf_path / 'examples' / 'build_system' / 'cmake' / 'idf_as_lib'),
            '-G',
            'Ninja',
            '-DCMAKE_TOOLCHAIN_FILE={}'.format(idf_path / 'tools' / 'cmake' / f'toolchain-{target}.cmake'),
            f'-DTARGET={target}',
        )
        assert file_contains((test_app_copy / 'build' / 'compile_commands.json'), '"command"')
        shutil.rmtree(test_app_copy / 'build')


def test_build_cmake_library_psram_workaround(test_app_copy: Path) -> None:
    logging.info(
        'Building a project with CMake library imported and PSRAM workaround, all files compile with workaround'
    )
    idf_path = Path(os.environ['IDF_PATH'])
    (test_app_copy / 'sdkconfig.defaults').write_text(
        '\n'.join(['CONFIG_SPIRAM=y', 'CONFIG_SPIRAM_CACHE_WORKAROUND=y'])
    )
    run_cmake(
        '-G',
        'Ninja',
        '-DSDKCONFIG_DEFAULTS={}'.format(test_app_copy / 'sdkconfig.defaults'),
        str(idf_path / 'examples' / 'build_system' / 'cmake' / 'import_lib'),
    )
    with open((test_app_copy / 'build' / 'compile_commands.json'), encoding='utf-8') as f:
        data = f.read()
        res = re.findall(r'.*\"command\".*', data)
        for r in res:
            assert 'mfix-esp32-psram-cache-issue' in r, (
                'All commands in compile_commands.json should use PSRAM cache workaround'
            )


def test_build_cmake_library_psram_strategies(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    for strategy in ['DUPLDST', 'NOPS', 'MEMW']:
        logging.info(f'Test for external libraries in custom CMake projects with PSRAM strategy {strategy}')
        (test_app_copy / 'sdkconfig.defaults').write_text(
            '\n'.join(
                [
                    'CONFIG_SPIRAM=y',
                    f'CONFIG_SPIRAM_CACHE_WORKAROUND_STRATEGY_{strategy}=y',
                    'CONFIG_SPIRAM_CACHE_WORKAROUND=y',
                ]
            )
        )
        idf_py('reconfigure')
        with open((test_app_copy / 'build' / 'compile_commands.json'), encoding='utf-8') as f:
            data = f.read()
            res = re.findall(r'.*\"command\".*', data)
            for r in res:
                assert f'mfix-esp32-psram-cache-strategy={strategy.lower()}' in r, (
                    'All commands in compile_commands.json should use PSRAM cache workaround strategy'
                )
        (test_app_copy / 'sdkconfig').unlink()


def test_defaults_unspecified_build_args(idf_copy: Path) -> None:
    logging.info('Defaults set properly for unspecified idf_build_process args')
    idf_as_lib_path = idf_copy / 'examples' / 'build_system' / 'cmake' / 'idf_as_lib'
    append_to_file(
        idf_as_lib_path / 'CMakeLists.txt',
        '\n'.join(['idf_build_get_property(project_dir PROJECT_DIR)', 'message("Project directory: ${project_dir}")']),
    )
    ret = run_cmake(
        '..',
        '-G',
        'Ninja',
        '-DCMAKE_TOOLCHAIN_FILE={}'.format(str(idf_copy / 'tools' / 'cmake' / 'toolchain-esp32.cmake')),
        '-DTARGET=esp32',
        workdir=idf_as_lib_path,
    )
    assert f'Project directory: {str(idf_as_lib_path.as_posix())}' in ret.stderr


def test_build_example_on_host(default_idf_env: EnvDict) -> None:
    logging.info('Test if it can build the example to run on host')
    idf_path = Path(default_idf_env.get('IDF_PATH'))
    idf_as_lib_path = Path(idf_path, 'examples', 'build_system', 'cmake', 'idf_as_lib')
    try:
        target = 'esp32'
        run_cmake(
            '..',
            f'-DCMAKE_TOOLCHAIN_FILE={idf_path}/tools/cmake/toolchain-{target}.cmake',
            f'-DTARGET={target}',
            '-GNinja',
            workdir=idf_as_lib_path,
        )

        run_cmake('--build', '.', workdir=idf_as_lib_path)
    finally:
        shutil.rmtree(idf_as_lib_path / 'build', ignore_errors=True)


@pytest.mark.skipif(shutil.which('cmake') is None, reason='CMake is not in PATH')
def test_cmake_version_of_default_idf_env_matches_caller(default_idf_env: EnvDict) -> None:
    logging.info('The environment for the tests keeps the CMake first in the PATH of pytest')
    caller_cmake = shutil.which('cmake')
    assert caller_cmake is not None
    # Resolve the executable explicitly: on Windows, subprocess searches the PATH of
    # the parent process, not the one in env.
    env_cmake = shutil.which('cmake', path=default_idf_env['PATH'])
    assert env_cmake is not None, 'CMake is not in the PATH of default_idf_env'
    caller_version = subprocess.check_output([caller_cmake, '--version'], text=True).splitlines()[0]
    env_version = subprocess.check_output([env_cmake, '--version'], env=default_idf_env, text=True).splitlines()[0]
    assert env_version == caller_version, f'{env_cmake} is used instead of {caller_cmake}'


def _cmake_version(env: EnvDict) -> Tuple[int, ...]:
    cmake = shutil.which('cmake', path=env['PATH'])
    assert cmake is not None, 'CMake is not in the PATH of the test environment'
    output = subprocess.check_output([cmake, '--version'], env=env, text=True)
    match = re.search(r'cmake version (\d+)\.(\d+)', output)
    assert match, f'Cannot parse the output of "cmake --version": {output}'
    return tuple(int(part) for part in match.groups())


def test_build_with_cmake_intermediate_dir_strategy_short(
    idf_py: IdfPyFunc, test_app_copy: Path, default_idf_env: EnvDict
) -> None:
    if _cmake_version(default_idf_env) < (4, 2):
        pytest.skip('CMAKE_INTERMEDIATE_DIR_STRATEGY requires CMake 4.2 or newer')
    logging.info('The build ignores CMAKE_INTERMEDIATE_DIR_STRATEGY=SHORT from the environment and the command line')
    # The SHORT strategy hashes object file names, which breaks ldgen and the
    # linker fragments, so the build system pins the strategy to FULL.
    default_idf_env['CMAKE_INTERMEDIATE_DIR_STRATEGY'] = 'SHORT'
    idf_py('-DCMAKE_INTERMEDIATE_DIR_STRATEGY=SHORT', 'build')
    build_dir = test_app_copy / 'build'
    for project_build_dir in (build_dir, build_dir / 'bootloader'):
        assert not (project_build_dir / '.o').exists(), f'SHORT object directory found in {project_build_dir}'
    assert list(build_dir.rglob('build_test_app.c.obj')), 'Object file of the main component has no FULL name'


def test_warn_uninitialized_passed_to_bootloader(
    idf_py: IdfPyFunc, test_app_copy: Path, default_idf_env: EnvDict
) -> None:
    logging.info('WARN_UNINITIALIZED turns the uninitialized-variable warnings of the bootloader on and off')
    # CMake 4.4 keeps -Wuninitialized in the subproject's cache, so the warnings
    # are only turned off by passing -Wno-uninitialized.
    if _cmake_version(default_idf_env) >= (4, 4):
        enabled, disabled = ['-Wuninitialized'], ['-Wno-uninitialized']
    else:
        enabled, disabled = ['--warn-uninitialized'], []
    options = {'-Wuninitialized', '-Wno-uninitialized', '--warn-uninitialized'}
    cfgcmd = test_app_copy / 'build' / 'bootloader-prefix' / 'tmp' / 'bootloader-cfgcmd.txt'
    for value, expected in (('1', enabled), ('0', disabled)):
        idf_py(f'-DWARN_UNINITIALIZED={value}', 'reconfigure')
        content = cfgcmd.read_text().strip()
        # Slicing instead of str.removeprefix() and str.removesuffix(), which need Python 3.9.
        assert content.startswith("cmd='") and content.endswith("'"), content
        args = content[len("cmd='") : -1].split(';')
        assert [arg for arg in args if arg in options] == expected, args


def test_backslash_in_component_register_arguments(
    idf_py: IdfPyFunc, test_app_copy: Path, default_idf_env: EnvDict
) -> None:
    if (4, 0) <= _cmake_version(default_idf_env) < (4, 4):
        pytest.skip('CMake 4.0 to 4.3 cannot expand requirements of components with backslashes in their arguments')
    logging.info('Backslashes in idf_component_register() arguments do not break the expansion of requirements')
    replace_in_file(
        test_app_copy / 'main' / 'CMakeLists.txt',
        '# placeholder_inside_idf_component_register',
        'EXCLUDE_SRCS "a\\\\b.c"',
    )
    # cmake_minimum_required() in the component resets the policies of the
    # requirement-expansion script.
    idf_py('create-component', '-C', 'components', 'foo')
    (test_app_copy / 'components' / 'foo' / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.16)\n'
        'idf_component_register(SRCS "foo.c" EXCLUDE_SRCS "a\\\\b.c" INCLUDE_DIRS "include" REQUIRES esp_timer)\n'
    )
    idf_py('reconfigure')
    data = json.loads((test_app_copy / 'build' / 'project_description.json').read_text())
    assert 'esp_timer' in data['build_component_info']['foo']['reqs']
