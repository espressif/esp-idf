# SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import json
import logging
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
from test_build_system_helpers import EnvDict
from test_build_system_helpers import IdfPyFunc
from test_build_system_helpers import append_to_file
from test_build_system_helpers import file_contains
from test_build_system_helpers import replace_in_file
from test_build_system_helpers import run_cmake
from test_build_system_helpers import run_cmake_and_build
from test_build_system_helpers import run_idf_py


# This test verifies ESP-IDF can be used as a library in custom CMake projects.
# We use cmake configure only (not full build) and test representative targets from each arch.
@pytest.mark.usefixtures('idf_copy')
def test_build_custom_cmake_project(test_app_copy: Path, request: pytest.FixtureRequest) -> None:
    idf_path = Path(os.environ['IDF_PATH'])
    is_buildv2 = request.config.getoption('buildv2', False)
    if is_buildv2:
        idf_as_lib_path = idf_path / 'examples' / 'build_system' / 'cmakev2' / 'features' / 'idf_as_lib'
        base_cmake_args = ['-G', 'Ninja', '-DESP_PLATFORM=1']
        target_var = 'IDF_TARGET'
    else:
        idf_as_lib_path = idf_path / 'examples' / 'build_system' / 'cmake' / 'idf_as_lib'
        base_cmake_args = ['-G', 'Ninja']
        target_var = 'TARGET'

    # Test representative targets: Xtensa (esp32), RISC-V (esp32c3), and newest (esp32p4)
    for target in ['esp32', 'esp32c3', 'esp32p4']:
        logging.info(f'Test CMake configuration of ESP-IDF as a library for {target}')
        # Use run_cmake (configure only) - compile_commands.json is generated during configure
        run_cmake(
            str(idf_as_lib_path),
            *base_cmake_args,
            '-DCMAKE_TOOLCHAIN_FILE={}'.format(idf_path / 'tools' / 'cmake' / f'toolchain-{target}.cmake'),
            f'-D{target_var}={target}',
        )
        assert file_contains((test_app_copy / 'build' / 'compile_commands.json'), '"command"')
        shutil.rmtree(test_app_copy / 'build')
        sdkconfig = idf_as_lib_path / 'sdkconfig'
        if sdkconfig.exists():
            sdkconfig.unlink()


@pytest.mark.skipif(
    sys.platform == 'win32',
    reason='On Win project is not buildable without system compiler on the host machine. (Win CI runners)',
)
@pytest.mark.usefixtures('idf_copy')
@pytest.mark.usefixtures('test_app_copy')
def test_build_custom_cmake_project_host(request: pytest.FixtureRequest) -> None:
    logging.info('Test build ESP-IDF as a library to a custom CMake projects for host')
    idf_path = Path(os.environ['IDF_PATH'])
    is_buildv2 = request.config.getoption('buildv2', False)
    if is_buildv2:
        idf_as_lib_path = idf_path / 'examples' / 'build_system' / 'cmakev2' / 'features' / 'idf_as_lib'
    else:
        idf_as_lib_path = idf_path / 'examples' / 'build_system' / 'cmake' / 'idf_as_lib'
    run_cmake_and_build(str(idf_as_lib_path), '-G', 'Ninja')


def test_build_cmake_library_with_toolchain_flags(test_app_copy: Path, request: pytest.FixtureRequest) -> None:
    logging.info('Building a project with CMake library imported with modified toolchain flags')
    idf_path = Path(os.environ['IDF_PATH'])
    is_buildv2 = request.config.getoption('buildv2', False)
    if is_buildv2:
        import_lib_path = idf_path / 'examples' / 'build_system' / 'cmakev2' / 'features' / 'import_lib'
    else:
        import_lib_path = idf_path / 'examples' / 'build_system' / 'cmake' / 'import_lib'
    # Enable Picolibc to verify that all flags are passed correctly to the external project.
    # In case something is missing, the build will fail on linking stage.
    # Note: To enable Picolibc, IDF_EXPERIMENTAL_FEATURES must also be set for now.
    (test_app_copy / 'sdkconfig.defaults').write_text(
        '\n'.join(['CONFIG_IDF_EXPERIMENTAL_FEATURES=y', 'CONFIG_LIBC_PICOLIBC=y'])
    )

    run_cmake_and_build(
        str(import_lib_path),
        '-G',
        'Ninja',
        f'-DSDKCONFIG_DEFAULTS={import_lib_path / "sdkconfig.defaults"};{test_app_copy / "sdkconfig.defaults"}',
    )


def _run_cmake_from_dir(cmd: list[str], cwd: Path) -> None:
    logging.debug('running {} in {}'.format(' '.join(cmd), cwd))
    try:
        subprocess.run(
            cmd,
            cwd=cwd,
            check=True,
            capture_output=True,
            text=True,
            encoding='utf-8',
            errors='backslashreplace',
        )
    except subprocess.CalledProcessError as e:
        logging.error('The following cmake command has failed: {}'.format(' '.join(cmd)))
        logging.error(f'Working directory: {cwd}')
        logging.error(f'Stdout: {e.stdout}')
        logging.error(f'Stderr: {e.stderr}')
        raise


def test_toolchain_flags_utf8_build_dir(tmp_path: Path) -> None:
    """Re-reading a response file must not split a UTF-8 path or duplicate a flag."""
    build_dir = tmp_path / 'ČVUT'
    (tmp_path / 'CMakeLists.txt').write_text(
        r"""
cmake_minimum_required(VERSION 3.22)
project(utf8_flags NONE)
include("$ENV{IDF_PATH}/tools/cmake/toolchain_flags.cmake")
set(IDF_TOOLCHAIN_BUILD_DIR "${CMAKE_BINARY_DIR}/toolchain")
file(MAKE_DIRECTORY "${IDF_TOOLCHAIN_BUILD_DIR}")
set(specs "\"-specs=${CMAKE_BINARY_DIR}/specs/picolibc.specs\"")
idf_toolchain_add_flags(C_COMPILE_OPTIONS "${specs}" -DREMOVE_ME LINK_OPTIONS "${specs}")
idf_toolchain_remove_flags(C_COMPILE_OPTIONS "^-DREMOVE_ME$")
""",
        encoding='utf-8',
    )

    for _ in range(2):
        _run_cmake_from_dir(['cmake', '-G', 'Ninja', '-S', '.', '-B', str(build_dir)], tmp_path)
        for name in ('cflags', 'ldflags'):
            flags = (build_dir / 'toolchain' / name).read_text(encoding='utf-8').splitlines()
            assert flags == [f'"-specs={build_dir.as_posix()}/specs/picolibc.specs"']


@pytest.mark.skipif(
    sys.platform == 'win32',
    reason='Symlink build directories are not exercised on Windows CI runners',
)
def test_build_cmake_library_symlink_build_dir(test_app_copy: Path, request: pytest.FixtureRequest) -> None:
    """Reconfigure import_lib with CMAKE_BINARY_DIR as realpath then as a symlink.

    First configure uses -B <physical dir> so CMAKE_C_FLAGS records
    @<realpath>/toolchain/cflags. Second uses -B <symlink> so
    IDF_TOOLCHAIN_BUILD_DIR keeps the symlink spelling. Without REALPATH
    normalization, add_flags does not recognize the cached @ref and writes it
    into the response file (gcc then recurses).

    import_lib's ExternalProject also passes -DCMAKE_TOOLCHAIN_FILE, which is
    the same path-mismatch surface as a nested IDF/external cmake.
    """
    logging.info('Configuring import_lib with realpath then symlink build dir')
    idf_path = Path(os.environ['IDF_PATH'])
    is_buildv2 = request.config.getoption('buildv2', False)
    if is_buildv2:
        import_lib_path = idf_path / 'examples' / 'build_system' / 'cmakev2' / 'features' / 'import_lib'
    else:
        import_lib_path = idf_path / 'examples' / 'build_system' / 'cmake' / 'import_lib'

    real_build = test_app_copy / 'build_real'
    real_build.mkdir()
    link_build = test_app_copy / 'build'
    link_build.symlink_to(real_build.resolve(), target_is_directory=True)

    # Do not use run_cmake() as cwd: chdir into a symlink makes Linux getcwd()
    # return the physical path, which hides the second-configure spelling.
    cmake_base = ['cmake', '-G', 'Ninja', '-S', str(import_lib_path)]
    _run_cmake_from_dir(cmake_base + ['-B', str(real_build)], test_app_copy)
    _run_cmake_from_dir(cmake_base + ['-B', str(link_build)], test_app_copy)

    # Response files must not contain @refs (recursion into toolchain response files).
    toolchain_dir = link_build / 'toolchain'
    for resp_name in ('cflags', 'cxxflags', 'asmflags', 'ldflags'):
        resp_file = toolchain_dir / resp_name
        assert resp_file.is_file(), f'missing response file {resp_file}'
        for line in resp_file.read_text(encoding='utf-8').splitlines():
            assert not line.startswith('@'), f'recursive @response-file ref in {resp_name}: {line}'


def check_flag_in_compile_commands(build_dir: Path, flag_to_find: str) -> None:
    with open(build_dir / 'build' / 'compile_commands.json', encoding='utf-8') as f:
        compile_commands = json.load(f)
        # check if compile_commands is an array
        if not isinstance(compile_commands, list):
            assert False, f'compile_commands is not a list: {compile_commands}'
        assert len(compile_commands) != 0, 'compile_commands is empty'
        for entry in compile_commands:
            command = entry['command']
            assert isinstance(command, str), f'command is not a string: {command}'
            flag_is_found = flag_to_find in command
            if flag_is_found:
                continue  # Flag found in command, no need to check response files
            # check if command contains response file paths starts with @
            response_file_paths = re.findall(r'@([^\s]+)', command)
            for response_file_path in response_file_paths:
                # check if the flag file contains flag_to_find
                try:
                    # Strip surrounding quotes and normalize the path
                    response_file_path = response_file_path.strip('"\'\\')
                    response_file_path = Path(response_file_path).resolve()
                    with open(response_file_path, encoding='utf-8') as f:
                        flags = f.read()
                        if flag_to_find in flags:
                            flag_is_found = True
                            break
                except FileNotFoundError:
                    assert False, f'{response_file_path} does not exist'
            if not flag_is_found:
                assert False, f'{flag_to_find} not found in {command}'


def test_build_cmake_library_psram_workaround(test_app_copy: Path, request: pytest.FixtureRequest) -> None:
    logging.info(
        'Building a project with CMake library imported and PSRAM workaround, all files compile with workaround'
    )
    idf_path = Path(os.environ['IDF_PATH'])
    is_buildv2 = request.config.getoption('buildv2', False)
    (test_app_copy / 'sdkconfig.defaults').write_text(
        '\n'.join(['CONFIG_SPIRAM=y', 'CONFIG_SPIRAM_CACHE_WORKAROUND=y'])
    )
    if is_buildv2:
        # Use buildv2_test_app and add esp_psram via CMakeLists placeholder
        replace_in_file(
            test_app_copy / 'main' / 'CMakeLists.txt',
            '# placeholder_inside_idf_component_register',
            'REQUIRES esp_psram',
        )
        run_cmake(
            '..',
            '-G',
            'Ninja',
            '-DSDKCONFIG_DEFAULTS={}'.format(test_app_copy / 'sdkconfig.defaults'),
        )
    else:
        import_lib_path = idf_path / 'examples' / 'build_system' / 'cmake' / 'import_lib'
        run_cmake(
            '-G',
            'Ninja',
            '-DCOMPONENTS=main;esp_psram',
            '-DSDKCONFIG_DEFAULTS={}'.format(test_app_copy / 'sdkconfig.defaults'),
            str(import_lib_path),
        )
    check_flag_in_compile_commands(test_app_copy, '-mfix-esp32-psram-cache-issue')


def test_build_cmake_library_psram_strategies(idf_py: IdfPyFunc, test_app_copy: Path) -> None:
    # Add explicit REQUIRES for cmakev2 compatibility
    # Adding a public dependency on esp_psram should propagate the compile options publicly.
    replace_in_file(
        test_app_copy / 'main' / 'CMakeLists.txt',
        '# placeholder_inside_idf_component_register',
        'REQUIRES esp_psram',
    )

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
        check_flag_in_compile_commands(test_app_copy, f'-mfix-esp32-psram-cache-strategy={strategy.lower()}')
        (test_app_copy / 'sdkconfig').unlink()


def test_defaults_unspecified_build_args(idf_copy: Path, request: pytest.FixtureRequest) -> None:
    is_buildv2 = request.config.getoption('buildv2', False)
    if is_buildv2:
        logging.info('PROJECT_DIR set correctly by build system v2')
        idf_as_lib_path = idf_copy / 'examples' / 'build_system' / 'cmakev2' / 'features' / 'idf_as_lib'
        cmake_args = [
            '..',
            '-G',
            'Ninja',
            '-DCMAKE_TOOLCHAIN_FILE={}'.format(str(idf_copy / 'tools' / 'cmake' / 'toolchain-esp32.cmake')),
            '-DESP_PLATFORM=1',
            '-DIDF_TARGET=esp32',
        ]
    else:
        logging.info('Defaults set properly for unspecified idf_build_process args')
        idf_as_lib_path = idf_copy / 'examples' / 'build_system' / 'cmake' / 'idf_as_lib'
        cmake_args = [
            '..',
            '-G',
            'Ninja',
            '-DCMAKE_TOOLCHAIN_FILE={}'.format(str(idf_copy / 'tools' / 'cmake' / 'toolchain-esp32.cmake')),
            '-DTARGET=esp32',
        ]
    append_to_file(
        idf_as_lib_path / 'CMakeLists.txt',
        '\n'.join(['idf_build_get_property(project_dir PROJECT_DIR)', 'message("Project directory: ${project_dir}")']),
    )
    ret = run_cmake(*cmake_args, workdir=idf_as_lib_path)
    assert f'Project directory: {str(idf_as_lib_path.as_posix())}' in ret.stderr


def test_build_example_on_host(default_idf_env: EnvDict, request: pytest.FixtureRequest) -> None:
    logging.info('Test if it can build the example to run on host')
    idf_path = Path(default_idf_env.get('IDF_PATH'))
    is_buildv2 = request.config.getoption('buildv2', False)
    if is_buildv2:
        idf_as_lib_path = Path(idf_path, 'examples', 'build_system', 'cmakev2', 'features', 'idf_as_lib')
        cmake_configure_args = [
            '..',
            f'-DCMAKE_TOOLCHAIN_FILE={idf_path}/tools/cmake/toolchain-esp32.cmake',
            '-DESP_PLATFORM=1',
            '-DIDF_TARGET=esp32',
            '-GNinja',
        ]
    else:
        idf_as_lib_path = Path(idf_path, 'examples', 'build_system', 'cmake', 'idf_as_lib')
        cmake_configure_args = [
            '..',
            f'-DCMAKE_TOOLCHAIN_FILE={idf_path}/tools/cmake/toolchain-esp32.cmake',
            '-DTARGET=esp32',
            '-GNinja',
        ]
    try:
        run_cmake(*cmake_configure_args, workdir=idf_as_lib_path)
        run_cmake('--build', '.', workdir=idf_as_lib_path)
    finally:
        shutil.rmtree(idf_as_lib_path / 'build', ignore_errors=True)


def test_cmake_preset_basic_functionality(test_app_copy: Path, default_idf_env: EnvDict) -> None:
    logging.info('Test basic CMake preset functionality with multiple presets')

    # Create a CMakePresets.json file with multiple configurations
    presets_content = {
        'version': 3,
        'configurePresets': [
            {
                'name': 'default',
                'binaryDir': 'build/default',
                'displayName': 'Default Configuration',
                'cacheVariables': {'SDKCONFIG': './build/default/sdkconfig'},
            },
            {
                'name': 'prod1',
                'binaryDir': 'build/prod1',
                'displayName': 'Production 1',
                'cacheVariables': {
                    'SDKCONFIG_DEFAULTS': 'sdkconfig.prod_common;sdkconfig.prod1',
                    'SDKCONFIG': './build/prod1/sdkconfig',
                },
            },
            {
                'name': 'prod2',
                'binaryDir': 'build/prod2',
                'displayName': 'Production 2',
                'cacheVariables': {
                    'SDKCONFIG_DEFAULTS': 'sdkconfig.prod_common;sdkconfig.prod2',
                    'SDKCONFIG': './build/prod2/sdkconfig',
                },
            },
        ],
    }

    # Write the presets file
    presets_file = test_app_copy / 'CMakePresets.json'
    with open(presets_file, 'w') as f:
        json.dump(presets_content, f, indent=4)

    (test_app_copy / 'sdkconfig.prod_common').write_text('CONFIG_LWIP_IPV6=y\n')
    (test_app_copy / 'sdkconfig.prod1').write_text('CONFIG_ESP_TASK_WDT_TIMEOUT_S=10\n')
    (test_app_copy / 'sdkconfig.prod2').write_text('CONFIG_ESP_TASK_WDT_TIMEOUT_S=20\n')

    # Test default preset auto-selection
    ret = run_idf_py('reconfigure')
    # This informational note is emitted via the shared esp_pylib logger's note(), which writes
    # to stdout (warnings/errors go to stderr).
    assert "CMake presets file found but no preset name given; using 'default' preset" in ret.stdout
    assert (test_app_copy / 'build' / 'default').is_dir()
    assert (test_app_copy / 'build' / 'default' / 'sdkconfig').is_file()
    # Verify that sdkconfig is NOT in the project root, even when no preset is specified but auto-selected
    assert not (test_app_copy / 'sdkconfig').is_file(), (
        'sdkconfig should not be in project root when preset specifies custom location'
    )

    # Test explicit preset selection
    ret = run_idf_py('--preset', 'prod1', 'reconfigure')
    assert (test_app_copy / 'build' / 'prod1').is_dir()
    assert (test_app_copy / 'build' / 'prod1' / 'sdkconfig').is_file()

    # Test env variable preset selection
    env_with_preset = default_idf_env.copy()
    env_with_preset['IDF_PRESET'] = 'prod2'
    ret = run_idf_py('reconfigure', env=env_with_preset)
    assert (test_app_copy / 'build' / 'prod2').is_dir()
    assert (test_app_copy / 'build' / 'prod2' / 'sdkconfig').is_file()


def test_cmake_preset_build_directory_precedence(test_app_copy: Path) -> None:
    logging.info('Test CMake preset build directory precedence - command line overrides preset')

    presets_content = {
        'version': 3,
        'configurePresets': [{'name': 'test_preset', 'binaryDir': 'build/preset_dir', 'displayName': 'Test Preset'}],
    }

    presets_file = test_app_copy / 'CMakePresets.json'
    with open(presets_file, 'w') as f:
        json.dump(presets_content, f, indent=4)

    ret = run_idf_py('--preset', 'test_preset', '-B', 'custom_build', 'reconfigure')

    assert 'custom_build' in ret.stdout
    assert 'build/preset_dir' not in ret.stdout


def test_cmake_preset_without_binary_dir(test_app_copy: Path) -> None:
    logging.info('Test CMake preset without binaryDir specification')

    presets_content = {
        'version': 3,
        'configurePresets': [{'name': 'no_binary_dir', 'displayName': 'Preset without binaryDir'}],
    }

    presets_file = test_app_copy / 'CMakePresets.json'
    with open(presets_file, 'w') as f:
        json.dump(presets_content, f, indent=4)

    ret = run_idf_py('--preset', 'no_binary_dir', 'reconfigure', check=False)
    assert 'does not specify the build directory ("binaryDir")' in ret.stderr


def test_cmake_preset_error_cases(test_app_copy: Path) -> None:
    logging.info('Test CMake preset error cases and invalid inputs')

    # Test with invalid JSON
    presets_file = test_app_copy / 'CMakePresets.json'
    presets_file.write_text('{ invalid json content')

    ret = run_idf_py('--preset', 'nonexistent', 'reconfigure', check=False)
    assert ret.returncode != 0

    # Clean up and test with valid JSON but nonexistent preset
    presets_content = {
        'version': 3,
        'configurePresets': [
            {'name': 'existing_preset', 'binaryDir': 'build/existing', 'displayName': 'Existing Preset'}
        ],
    }

    with open(presets_file, 'w') as f:
        json.dump(presets_content, f, indent=4)

    ret = run_idf_py('--preset', 'nonexistent_preset', 'reconfigure', check=False)
    assert ret.returncode != 0
    assert "No preset 'nonexistent_preset' found" in ret.stderr

    presets_content_no_name = {
        'version': 3,
        'configurePresets': [
            {'binaryDir': 'build/no_name', 'displayName': 'Preset without name'},
            {'name': 'valid_preset', 'binaryDir': 'build/valid', 'displayName': 'Valid Preset'},
        ],
    }

    with open(presets_file, 'w') as f:
        json.dump(presets_content_no_name, f, indent=4)

    ret = run_idf_py('reconfigure', check=False)
    assert 'Found CMake preset without a name' in ret.stderr
    assert ret.returncode != 0

    presets_content_no_version = {
        'configurePresets': [
            {'name': 'no_version', 'binaryDir': 'build/no_version', 'displayName': 'Preset without version'},
        ],
    }

    with open(presets_file, 'w') as f:
        json.dump(presets_content_no_version, f, indent=4)

    ret = run_idf_py('reconfigure', check=False)
    assert 'Found CMake preset file without a version' in ret.stderr
    assert ret.returncode != 0


def test_cmake_preset_sdkconfig_defaults_integration(test_app_copy: Path) -> None:
    logging.info('Test CMake preset integration with SDKCONFIG_DEFAULTS')

    presets_content = {
        'version': 3,
        'configurePresets': [
            {
                'name': 'with_defaults',
                'binaryDir': 'build/with_defaults',
                'displayName': 'Preset with SDKCONFIG_DEFAULTS',
                'cacheVariables': {
                    'SDKCONFIG_DEFAULTS': 'sdkconfig.preset1;sdkconfig.preset2',
                    'SDKCONFIG': './build/with_defaults/sdkconfig',
                },
            },
            {
                'name': 'prod1',
                'binaryDir': 'build/prod1',
                'displayName': 'Production 1',
                'cacheVariables': {
                    'SDKCONFIG_DEFAULTS': 'sdkconfig.prod_common;sdkconfig.prod1',
                    'SDKCONFIG': './build/prod1/sdkconfig',
                },
            },
        ],
    }

    presets_file = test_app_copy / 'CMakePresets.json'
    with open(presets_file, 'w') as f:
        json.dump(presets_content, f, indent=4)

    (test_app_copy / 'sdkconfig.preset1').write_text('CONFIG_LWIP_IPV6=y\n')
    (test_app_copy / 'sdkconfig.preset2').write_text('CONFIG_ESP_TASK_WDT_TIMEOUT_S=15\n')

    run_idf_py('--preset', 'with_defaults', 'reconfigure')
    assert (test_app_copy / 'build' / 'with_defaults').is_dir()

    sdkconfig_path = test_app_copy / 'build' / 'with_defaults' / 'sdkconfig'
    assert sdkconfig_path.is_file()

    sdkconfig_content = sdkconfig_path.read_text()
    assert 'CONFIG_LWIP_IPV6=y' in sdkconfig_content
    assert 'CONFIG_ESP_TASK_WDT_TIMEOUT_S=15' in sdkconfig_content


def test_cmake_llvm_optimizations_framework(idf_copy: Path) -> None:
    logging.info('Test CMake configuration of the LLVM optimization framework')
    test_project = idf_copy / 'tools' / 'cmake' / 'tests' / 'llvm_optimizations'
    # The standalone test project fakes the compiler ID and CONFIG_* variables to
    # verify component/source scope flag selection, custom options, non-leakage
    # to unselected sources, exported IDF_LLVM_OPT_* for stock CMake, and the
    # non-Clang no-op. run_cmake raises on failure.
    # Windows runners default to NMake; nmake is absent. Ninja is on PATH.
    run_cmake(str(test_project), '-G', 'Ninja')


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


def _cmake_version(env: EnvDict) -> tuple[int, ...]:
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


@pytest.mark.buildv2_skip('Build system v2 does not pass EXTRA_CMAKE_ARGS to subprojects')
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
        args = cfgcmd.read_text().strip().removeprefix("cmd='").removesuffix("'").split(';')
        assert [arg for arg in args if arg in options] == expected, args


@pytest.mark.buildv2_skip('Build system v2 does not expand requirements in script mode')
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
        'cmake_minimum_required(VERSION 3.22)\n'
        'idf_component_register(SRCS "foo.c" EXCLUDE_SRCS "a\\\\b.c" INCLUDE_DIRS "include" REQUIRES esp_timer)\n'
    )
    idf_py('reconfigure')
    data = json.loads((test_app_copy / 'build' / 'project_description.json').read_text())
    assert 'esp_timer' in data['build_component_info']['foo']['reqs']
