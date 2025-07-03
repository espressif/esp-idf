# SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Unlicense OR CC0-1.0
import logging
import os
import subprocess
import sys
import time

import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@idf_parametrize('target', ['esp32'], indirect=['target'])
def test_examples_parttool(dut: Dut) -> None:
    # Verify factory firmware
    dut.expect('Partitions Tool Example')
    dut.expect('Example end')

    # Close connection to DUT
    dut.serial.close()

    # Allow the OS to fully release the serial port. pytest-embedded's
    # QueueFeederThread may still hold the port FD when close() returns.
    time.sleep(2)

    # Run the example python script
    idf_path = os.getenv('IDF_PATH')
    assert idf_path is not None
    script_path = os.path.join(idf_path, 'examples', 'storage', 'parttool', 'parttool_example.py')
    binary_path = os.path.join(dut.app.binary_path, 'parttool.bin')

    # Retry the subprocess to handle transient serial port contention.
    # parttool_example.py opens the serial port independently via esptool,
    # and may fail if pytest-embedded's QueueFeederThread has not fully
    # released the port file descriptor yet.
    last_err = None
    for attempt in range(3):
        try:
            subprocess.check_call([sys.executable, script_path, '--binary', binary_path, '--port', dut.serial.port])
            break
        except subprocess.CalledProcessError as e:
            last_err = e
            logging.warning('parttool subprocess attempt %d/3 failed: %s', attempt + 1, e)
            time.sleep(3)
    else:
        assert last_err is not None
        raise last_err

    # following tests check the external interface (parsing) of the parttool commands
    with open('custom.bin', 'wb') as f:
        f.write(b'0' * 1024 * 4)

    PARTTOOL = os.path.join(idf_path, 'components', 'partition_table', 'parttool.py')
    BASE_CMD = [sys.executable, PARTTOOL, '--port', dut.serial.port]

    cmds = [
        'read_partition --partition-type=data --partition-subtype=nvs --output custom1.bin',
        'erase_partition --partition-name=custom',
        'write_partition --partition-name=custom --input custom.bin --ignore-readonly',
        'get_partition_info --partition-boot-default --info size',
    ]

    for cmd in cmds:
        subprocess.check_call(BASE_CMD + cmd.split())

    # write_partition must validate the input before erasing anything
    storage_size = 0x10000
    pattern = os.urandom(storage_size)
    short = os.urandom(100)
    for name, data in (
        ('pattern.bin', pattern),
        ('too_big.bin', os.urandom(storage_size + 0x1000)),
        ('short.bin', short),
        ('empty.bin', b''),
    ):
        with open(name, 'wb') as f:
            f.write(data)

    def write_storage(input_file: str) -> int:
        return subprocess.call(BASE_CMD + ['write_partition', '--partition-name=storage', '--input', input_file])

    def read_storage() -> bytes:
        subprocess.check_call(BASE_CMD + ['read_partition', '--partition-name=storage', '--output', 'readback.bin'])
        with open('readback.bin', 'rb') as f:
            return f.read()

    assert write_storage('pattern.bin') == 0
    assert read_storage() == pattern

    # oversized, missing and empty inputs fail and leave the partition untouched
    assert write_storage('too_big.bin') != 0
    assert write_storage('does_not_exist.bin') != 0
    assert write_storage('empty.bin') != 0
    assert read_storage() == pattern

    # a short input is written at the start and the rest of the partition is erased
    assert write_storage('short.bin') == 0
    readback = read_storage()
    assert readback[: len(short)] == short
    assert readback[len(short) :] == b'\xff' * (storage_size - len(short))

    clean_files = ['custom.bin', 'custom1.bin', 'pattern.bin', 'too_big.bin', 'short.bin', 'empty.bin', 'readback.bin']
    for clean_file in clean_files:
        os.unlink(clean_file)
