# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import logging
import re
import shutil
import subprocess
import time
from pathlib import Path

import pytest
from test_build_system_helpers import append_to_file
from test_build_system_helpers import replace_in_file
from test_build_system_helpers import run_cmake

# The example exports idf_lib in place to build/export/idf_lib and as a
# standalone directory to build/export/idf_lib_standalone.
EXAMPLE = 'examples/build_system/cmakev2/features/idf_export'
TARGET = 'esp32c3'


def add_component(app_dir: Path) -> None:
    # A component in the library with a normal and a SYSTEM include directory,
    # and an application that includes a header from each.
    comp = app_dir / 'components' / 'mycomp'
    (comp / 'include').mkdir(parents=True)
    (comp / 'vendor').mkdir()
    (comp / 'CMakeLists.txt').write_text(
        'idf_component_register(INCLUDE_DIRS include)\n'
        'target_include_directories(${COMPONENT_LIB} SYSTEM INTERFACE vendor)\n'
    )
    (comp / 'include' / 'mycomp.h').write_text('#define MYCOMP 1\n')
    (comp / 'include' / 'old_api.h').write_text('#define OLD_API 1\n')
    (comp / 'vendor' / 'vendor.h').write_text('#define VENDOR 1\n')
    replace_in_file(
        app_dir / 'CMakeLists.txt', 'COMPONENTS esp_system freertos log', 'COMPONENTS esp_system freertos log mycomp'
    )
    (app_dir / 'app' / 'main.c').write_text(
        '#include <stdio.h>\n#include "mycomp.h"\n#include "vendor.h"\n\n'
        'void app_main(void)\n{\n    printf("%d %d\\n", MYCOMP, VENDOR);\n}\n'
    )


def compiler(export: Path, name: str) -> str:
    # The C or C++ compiler from the pkg-config file.
    match = re.search(rf'^{name}=(.*)$', (export / 'idf_lib.pc').read_text(), re.MULTILINE)
    assert match, f'no {name} in {export}/idf_lib.pc'
    return match.group(1)


def build_with_rsp(export: Path, standalone: bool, build_dir: Path) -> Path:
    # Build app/main.c as app/Makefile does, without make and pkg-config.
    build_dir.mkdir(parents=True)
    iprefix = [f'-iprefix{export}/'] if standalone else []
    lib_dir = [f'-L{export}'] if standalone else []
    obj = build_dir / 'main.o'
    elf = build_dir / 'app.elf'
    subprocess.run(
        [compiler(export, 'cc'), *iprefix, f'@{export / "c.rsp"}', '-c', 'app/main.c', '-o', str(obj)], check=True
    )
    subprocess.run([compiler(export, 'cxx'), str(obj), '-o', str(elf), *lib_dir, f'@{export / "link.rsp"}'], check=True)
    return elf


def build_with_cmake(export: Path, build_dir: Path) -> None:
    # Build app/ with app/CMakeLists.txt and the CMake package of the export.
    app_dir = Path('app').resolve()
    toolchain = export / 'toolchain.cmake'
    run_cmake(
        '-G',
        'Ninja',
        '-S',
        str(app_dir),
        '-B',
        str(build_dir),
        f'-DCMAKE_TOOLCHAIN_FILE={toolchain}',
        f'-Didf_lib_DIR={export}',
    )
    run_cmake('--build', str(build_dir))


def symbols(export: Path, elf: Path) -> str:
    nm = re.sub(r'g\+\+(\.exe)?$', r'nm\1', compiler(export, 'cxx'))
    return subprocess.run([nm, '-n', str(elf)], check=True, capture_output=True, text=True).stdout


@pytest.mark.test_app_copy(EXAMPLE)
def test_export_library(test_app_copy: Path) -> None:
    logging.info('Export a library in place and as a standalone directory')
    add_component(test_app_copy)
    run_cmake('..', '-G', 'Ninja', f'-DIDF_TARGET={TARGET}')
    run_cmake('--build', '.')
    in_place = test_app_copy / 'build' / 'export' / 'idf_lib'
    standalone = test_app_copy / 'build' / 'export' / 'idf_lib_standalone'
    for export in (in_place, standalone):
        for name in (
            'c.rsp',
            'cxx.rsp',
            'asm.rsp',
            'link.rsp',
            'idf_lib.pc',
            'idf_libConfig.cmake',
            'toolchain.cmake',
            'meson.ini',
        ):
            assert (export / name).is_file(), f'{export / name} is missing'

    logging.info('Build the application with the response files and with the CMake package')
    moved = test_app_copy / 'moved dir' / 'sdk'
    shutil.copytree(standalone, moved)
    elfs = [
        build_with_rsp(in_place, False, test_app_copy / 'rsp_in_place'),
        build_with_rsp(moved, True, test_app_copy / 'rsp_moved'),
    ]
    for export, build_dir in ((in_place, 'cmake_in_place'), (moved, 'cmake_moved')):
        build_with_cmake(export, test_app_copy / build_dir)
        elfs.append(test_app_copy / build_dir / 'app.elf')
    expected = symbols(in_place, elfs[0])
    for elf in elfs[1:]:
        assert symbols(in_place, elf) == expected, f'{elf} differs from {elfs[0]}'

    logging.info('Delete the copy of a deleted header, and keep unchanged copies')
    copy = standalone / 'mycomp' / 'include' / 'mycomp.h'
    mtime = copy.stat().st_mtime_ns
    (test_app_copy / 'components' / 'mycomp' / 'include' / 'old_api.h').unlink()
    run_cmake('--build', '.')
    assert not (standalone / 'mycomp' / 'include' / 'old_api.h').exists()
    assert copy.stat().st_mtime_ns == mtime

    logging.info('Rebuild the application when a copied header changes')
    # The application is built after the change of the source and before the
    # export copies it. The copy must still be newer than the object file.
    replace_in_file(test_app_copy / 'components' / 'mycomp' / 'include' / 'mycomp.h', 'MYCOMP 1', 'MYCOMP 2')
    time.sleep(1)
    build_with_cmake(standalone, test_app_copy / 'cmake_standalone')
    time.sleep(1)
    run_cmake('--build', '.')
    assert 'MYCOMP 2' in copy.read_text()
    result = run_cmake('--build', str(test_app_copy / 'cmake_standalone'))
    assert 'main.c' in result.stdout, 'main.c was not compiled again'

    logging.info('Copy a new header')
    (test_app_copy / 'components' / 'mycomp' / 'include' / 'new_api.h').write_text('#define NEW_API 1\n')
    run_cmake('--build', '.')
    assert (standalone / 'mycomp' / 'include' / 'new_api.h').is_file()

    logging.info('Write a deleted exported file again')
    (in_place / 'c.rsp').unlink()
    run_cmake('--build', '.')
    assert (in_place / 'c.rsp').is_file()

    logging.info('Export again when CMake runs again')
    append_to_file(
        test_app_copy / 'components' / 'mycomp' / 'CMakeLists.txt',
        'target_compile_definitions(${COMPONENT_LIB} INTERFACE MYCOMP_DEF)\n',
    )
    run_cmake('--build', '.')
    assert '-DMYCOMP_DEF' in (in_place / 'c.rsp').read_text()


@pytest.mark.test_app_copy(EXAMPLE)
def test_export_library_build_type(test_app_copy: Path) -> None:
    logging.info('With CMAKE_BUILD_TYPE, the toolchain flags still go to the toolchain file')
    run_cmake('..', '-G', 'Ninja', f'-DIDF_TARGET={TARGET}', '-DCMAKE_BUILD_TYPE=Debug')
    run_cmake('--build', '.')
    in_place = test_app_copy / 'build' / 'export' / 'idf_lib'
    assert 'CMAKE_C_FLAGS_INIT' in (in_place / 'toolchain.cmake').read_text()
    assert 'toolchain/cflags' not in (in_place / 'idf_libConfig.cmake').read_text()
    build_with_cmake(in_place, test_app_copy / 'cmake_in_place')
    elf = build_with_rsp(in_place, False, test_app_copy / 'rsp_in_place')
    assert symbols(in_place, test_app_copy / 'cmake_in_place' / 'app.elf') == symbols(in_place, elf)


@pytest.mark.test_app_copy(EXAMPLE)
def test_export_library_same_destination(test_app_copy: Path) -> None:
    logging.info('Two exports to the same directory stop the configuration')
    # A relative DESTINATION is relative to the build directory, so this is
    # the default DESTINATION of the first export.
    append_to_file(test_app_copy / 'CMakeLists.txt', 'idf_export_library(idf_lib DESTINATION export/idf_lib)\n')
    result = run_cmake('..', '-G', 'Ninja', f'-DIDF_TARGET={TARGET}', check=False)
    assert result.returncode != 0
    assert 'another export already writes to' in result.stderr
