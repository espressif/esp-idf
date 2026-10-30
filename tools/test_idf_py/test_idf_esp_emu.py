#!/usr/bin/env python
#
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import logging
import os
import shutil
import subprocess
import sys
import tempfile
from typing import Any

import pytest

if sys.platform == 'win32':
    pytest.skip('pexpect.spawn is not available on Windows', allow_module_level=True)
else:
    import pexpect


@pytest.fixture(scope='module')
def hello_world_c3() -> Any:
    """Copy of hello_world built once for esp32c3 and shared by the tests in this module."""
    idf_path = os.environ['IDF_PATH']
    tmpdir = tempfile.mkdtemp()
    project_dir = os.path.join(tmpdir, 'hello_world')
    # Copy the example so building for esp32c3 does not modify the shared example tree
    # (the qemu test in the same job builds the original hello_world for esp32)
    shutil.copytree(os.path.join(idf_path, 'examples', 'get-started', 'hello_world'), project_dir)
    # Drop any sdkconfig copied from the source tree so IDF_TARGET selects the chip without a mismatch
    for name in ('sdkconfig', 'sdkconfig.old'):
        try:
            os.remove(os.path.join(project_dir, name))
        except FileNotFoundError:
            pass
    build_dir = os.path.join(tmpdir, 'build')
    idf_py = os.path.join(idf_path, 'tools', 'idf.py')
    # The emulator does not support esp32 (the example default), so build for esp32c3
    env = os.environ.copy()
    env['IDF_TARGET'] = 'esp32c3'

    logging.info('Building hello_world for esp32c3...')
    subprocess.run([sys.executable, idf_py, '-C', project_dir, '-B', build_dir, 'build'], env=env, check=True)

    yield {'idf_py': idf_py, 'project_dir': project_dir, 'build_dir': build_dir, 'env': env, 'tmpdir': tmpdir}
    shutil.rmtree(tmpdir, ignore_errors=True)


def test_idf_esp_emu(hello_world_c3: dict) -> None:
    idf_path = os.environ['IDF_PATH']
    p = hello_world_c3
    args = [
        p['idf_py'],
        '-C',
        p['project_dir'],
        '-B',
        p['build_dir'],
        'esp-emu',
        '--timeout',
        '60s',
        '--exit-on',
        'Hello world!',
    ]
    logfile_name = os.path.join(idf_path, 'esp_emu_log.out')
    with (
        open(logfile_name, 'w+b') as logfile,
        pexpect.spawn(sys.executable, args=args, env=p['env'], logfile=logfile) as child,
    ):
        child.expect_exact('Executing action: all')
        child.expect_exact('Executing action: esp-emu', timeout=180)
        child.expect_exact('Generating flash image:')
        child.expect_exact('Running esp-emu:')
        child.expect_exact('Hello world!', timeout=60)
        child.expect(pexpect.EOF, timeout=60)
        child.wait()
        # --exit-on makes the emulator exit with code 0, which idf.py propagates
        assert child.exitstatus == 0
