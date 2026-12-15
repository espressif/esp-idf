# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import copy
import os
import sys
import tempfile
import unittest
from typing import Any
from unittest import mock

from click.testing import CliRunner
from click.testing import Result

COMPONENTS_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(COMPONENTS_DIR, 'app_update'))
sys.path.insert(1, os.path.join(COMPONENTS_DIR, 'partition_table'))

import gen_esp32part as gen  # noqa: E402
import otatool  # noqa: E402

PORT = '/dev/fake'

# Partition table stored on the device; otadata is at 0xd000
FLASH_CSV = """
nvs,      data, nvs,   0x9000,   0x4000,
otadata,  data, ota,   0xd000,   0x2000,
ota_0,    app,  ota_0, 0x10000,  1M,
ota_1,    app,  ota_1, 0x110000, 1M,
"""

# Partition table files below place otadata at 0xf000 to tell them apart from the device table
FILE_CSV = """
nvs,      data, nvs,   0x9000,   0x6000,
otadata,  data, ota,   0xf000,   0x2000,
ota_0,    app,  ota_0, 0x20000,  1M,
ota_1,    app,  ota_1, 0x120000, 1M,
"""

BOOTLOADER_CSV = """
PrimaryBTLDR,    bootloader,      primary,  N/A,      N/A,
PrimaryPrtTable, partition_table, primary,  N/A,      N/A,
otadata,         data,            ota,      0xf000,   0x2000,
ota_0,           app,             ota_0,    0x20000,  1M,
ota_1,           app,             ota_1,    0x120000, 1M,
RecoveryBTLDR,   bootloader,      recovery, N/A,      N/A,
"""

EXTRA_SUBTYPES_CSV = """
otadata, data, ota,    0xf000,   0x2000,
ota_0,   app,  ota_0,  0x20000,  1M,
my_app,  app,  my_app, 0x120000, 256K,
"""


class OtatoolArgsTests(unittest.TestCase):
    def setUp(self) -> None:
        self.saved_subtypes = copy.deepcopy(gen.SUBTYPES)
        self.tmp_dir = tempfile.TemporaryDirectory()
        self.flash_table = gen.PartitionTable.from_csv(FLASH_CSV).to_binary()
        self.esptool_calls: list[list[str]] = []
        patcher = mock.patch('subprocess.check_call', side_effect=self._fake_esptool)
        patcher.start()
        self.addCleanup(patcher.stop)

    def tearDown(self) -> None:
        gen.SUBTYPES.clear()
        gen.SUBTYPES.update(self.saved_subtypes)
        self.tmp_dir.cleanup()

    def _fake_esptool(self, cmd: list[str], **kwargs: Any) -> int:
        args = cmd[cmd.index('esptool') + 1 :]
        self.esptool_calls.append(args)
        if 'read-flash' in args:
            i = args.index('read-flash')
            size, output = int(args[i + 2]), args[i + 3]
            with open(output, 'wb') as f:
                f.write(self.flash_table if size == gen.MAX_PARTITION_LENGTH else b'\xff' * size)
        return 0

    def _write_csv(self, content: str) -> str:
        path = os.path.join(self.tmp_dir.name, 'partitions.csv')
        with open(path, 'w') as f:
            f.write(content)
        return path

    def _run(self, args: list[str]) -> Result:
        result = CliRunner().invoke(otatool.cli, args)
        self.assertEqual(result.exit_code, 0, msg=f'{result.output}\n{result.exception!r}')
        return result

    def _calls(self, subcommand: str) -> list[list[str]]:
        return [c for c in self.esptool_calls if subcommand in c]

    def test_esptool_main_and_read_args(self) -> None:
        self._run(
            [
                '--esptool-args',
                'before=no-reset',
                'after=no-reset',
                'chip=esp32c5',
                '--esptool-read-args',
                'no-progress',
                '--port',
                PORT,
                'read_otadata',
            ]
        )
        main_args = ['--before', 'no-reset', '--after', 'no-reset', '--chip', 'esp32c5', '--port', PORT]
        table_read, otadata_read = self.esptool_calls
        for call in (table_read, otadata_read):
            self.assertEqual(call[: len(main_args) + 1], main_args + ['read-flash'])
        self.assertEqual(otadata_read[-1], '--no-progress')

    def test_esptool_write_args(self) -> None:
        self._run(['--esptool-write-args', 'no-compress', '--port', PORT, 'switch_ota_partition', '--slot', '1'])
        (write,) = self._calls('write-flash')
        self.assertEqual(write[:4], ['--port', PORT, 'write-flash', str(0xD000)])
        self.assertEqual(write[-1], '--no-compress')

    def test_esptool_erase_args(self) -> None:
        self._run(['--esptool-erase-args', 'force', '--port', PORT, 'erase_otadata'])
        (erase,) = self._calls('erase-region')
        self.assertEqual(erase, ['--port', PORT, 'erase-region', str(0xD000), str(0x2000), '--force'])

    def test_partition_table_file(self) -> None:
        self._run(['--port', PORT, '--partition-table-file', self._write_csv(FILE_CSV), 'read_otadata'])
        (read,) = self._calls('read-flash')  # the partition table is not read from the device
        self.assertEqual(read[3:5], [str(0xF000), str(0x2000)])

    def test_partition_table_file_with_bootloader_partitions(self) -> None:
        self._run(
            [
                '--port',
                PORT,
                '--partition-table-file',
                self._write_csv(BOOTLOADER_CSV),
                '--primary-bootloader-offset',
                '0x1000',
                '--recovery-bootloader-offset',
                '0x300000',
                'read_otadata',
            ]
        )
        (read,) = self._calls('read-flash')
        self.assertEqual(read[3:5], [str(0xF000), str(0x2000)])

    def test_partition_table_file_with_extra_subtypes(self) -> None:
        self._run(
            [
                '--port',
                PORT,
                '--partition-table-file',
                self._write_csv(EXTRA_SUBTYPES_CSV),
                '--extra-partition-subtypes',
                'app,my_app,0x40',
                'read_otadata',
            ]
        )
        (read,) = self._calls('read-flash')
        self.assertEqual(read[3:5], [str(0xF000), str(0x2000)])


if __name__ == '__main__':
    unittest.main()
