# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import json
import os
import shlex
import shutil
import subprocess
import sys
from typing import Any

from esp_pylib.logger import log
from rich.markup import escape
from rich_click import Context

try:
    from idf_py_actions.tools import PropertyDict
    from idf_py_actions.tools import ensure_build_directory
except ImportError:
    PropertyDict = Any

from idf_py_actions.tools import get_sdkconfig_value

# Name of the esp-emu binary and the environment variable that can override its location.
ESP_EMU_PROG = 'esp-emu'
ESP_EMU_ENV = 'ESP_EMU_PATH'

# Command used in the "not installed" hint. The ESP-IDF Installation Manager (EIM) is the installer.
ESP_EMU_EIM_INSTALL_HINT = 'eim fix -p <path-to-esp-idf-installation> --idf-tools esp-emu'

# GDB port used when launching the emulator with a GDB stub. Matches the port assumed by the gdb
# extension, so "idf.py gdb" can connect.
ESP_EMU_GDB_PORT = 3333


def action_extensions(base_actions: dict, project_path: str) -> dict:
    def _get_project_desc(args: PropertyDict, ctx: Context) -> Any:
        """
        Read and return the build metadata from project_description.json. The build
        directory is configured first if the file does not exist yet.
        """
        desc_path = os.path.join(args.build_dir, 'project_description.json')
        if not os.path.exists(desc_path):
            ensure_build_directory(args, ctx.info_name)
        with open(desc_path, encoding='utf-8') as f:
            project_desc = json.load(f)
        return project_desc

    def _resolve_esp_emu() -> str:
        """
        Return the path to the emulator binary. An explicit override via the $ESP_EMU_PATH
        environment variable wins, then PATH is searched. If neither is found, exit with
        an installation hint.
        """
        env_bin = os.environ.get(ESP_EMU_ENV)
        if env_bin:
            if os.path.isfile(env_bin) and os.access(env_bin, os.X_OK):
                return env_bin
            log.die(f'${ESP_EMU_ENV} is set to "{env_bin}", but it is not an executable file.')
        path_bin = shutil.which(ESP_EMU_PROG)
        if path_bin:
            return path_bin
        log.die(
            f'The "{ESP_EMU_PROG}" binary was not found. The recommended installer is the '
            f'ESP-IDF Installation Manager (EIM): select "esp-emu" when installing ESP-IDF, '
            f'or add it to an existing installation with:\n'
            f'  {ESP_EMU_EIM_INSTALL_HINT}\n'
            f'For more information, refer to the EIM documentation or run "idf.py docs" and search '
            f'for EIM. Then run the export script, or point ${ESP_EMU_ENV} at an existing '
            f'"{ESP_EMU_PROG}" binary.'
        )

    def esp_emu(
        action: str,
        ctx: Context,
        args: PropertyDict,
        esp_emu_extra_args: str,
        gdb: bool,
        timeout: str,
        exit_on: str,
        flash_file: str,
        efuse_file: str,
    ) -> None:
        """
        Build the project, produce a merged flash image, and run it in the emulator. The target
        chip comes from the build metadata. The emulator validates the chip itself and reports
        an error if it is not supported.
        """
        project_desc = _get_project_desc(args, ctx)

        target = project_desc['target']
        esp_emu_bin = _resolve_esp_emu()

        # Generate (or locate) the merged flash image.
        if flash_file:
            bin_path = flash_file
            try:
                open(bin_path, 'rb').close()
                log.note(escape(f'Using provided flash image: {bin_path}'))
            except FileNotFoundError:
                log.die(escape(f'The provided flash image file "{bin_path}" could not be found'))
        else:
            bin_path = os.path.join(args.build_dir, 'esp_emu_flash.bin')
            flash_size = get_sdkconfig_value(project_desc['config_file'], 'CONFIG_ESPTOOLPY_FLASHSIZE')
            log.note(escape(f'Generating flash image: {bin_path}'))
            subprocess.check_call(
                [
                    sys.executable,
                    '-m',
                    'esptool',
                    f'--chip={target}',
                    'merge-bin',
                    f'--output={bin_path}',
                    f'--pad-to-size={flash_size}',
                    '@flash_args',
                ],
                cwd=args.build_dir,
            )

        # Assemble the emulator command line.
        cmd = [esp_emu_bin, '--chip', target, '--firmware', bin_path]

        # Pass the application ELF so the emulator can symbolize backtraces and intercept panics.
        app_elf = project_desc.get('app_elf')
        if app_elf:
            elf_path = app_elf if os.path.isabs(app_elf) else os.path.join(args.build_dir, app_elf)
            if os.path.exists(elf_path):
                cmd += ['--elf', elf_path]

        if efuse_file:
            cmd += ['--efuse', efuse_file]

        if gdb:
            cmd += ['--gdb', str(ESP_EMU_GDB_PORT), '--gdb-halt']

        if timeout:
            cmd += ['--timeout', timeout]

        if exit_on:
            cmd += ['--exit-on', exit_on]

        # Append user-provided extra arguments last so they can override the defaults above.
        if esp_emu_extra_args:
            cmd += shlex.split(esp_emu_extra_args)

        log.note('Running esp-emu: ' + escape(' '.join(cmd)))
        if gdb:
            log.note('The emulator is halted. Connect with "idf.py gdb" in another terminal window.')
        proc = subprocess.Popen(cmd)
        try:
            proc.wait()
        except KeyboardInterrupt:
            # Ctrl-C is the documented way to stop the emulator. The emulator handles the signal
            # itself, so wait for it to exit and suppress the traceback that idf.py would print.
            proc.wait()
            return
        if proc.returncode:
            log.die(f'The emulator exited with code {proc.returncode}.', exit_code=proc.returncode)

    esp_emu_actions = {
        'actions': {
            'esp-emu': {
                'callback': esp_emu,
                'help': 'Run the project in esp-emu.',
                'dependencies': ['all'],
                'options': [
                    {
                        'names': ['--esp-emu-extra-args'],
                        'help': 'Extra arguments to pass to the emulator.',
                        'hidden': False,
                        'is_flag': False,
                        'default': '',
                    },
                    {
                        'names': ['-d', '--gdb'],
                        'help': (
                            'Start the emulator halted with a GDB stub. Use this option to run '
                            '"idf.py esp-emu --gdb" in one terminal window and "idf.py gdb" in another. '
                            'The program starts running when gdb connects.'
                        ),
                        'is_flag': True,
                        'default': False,
                    },
                    {
                        'names': ['--timeout'],
                        'help': 'Stop the emulator after this duration (e.g. 5s, 500ms).',
                        'is_flag': False,
                        'default': '',
                    },
                    {
                        'names': ['--exit-on'],
                        'help': 'Exit with code 0 when this string appears in the UART output.',
                        'is_flag': False,
                        'default': '',
                    },
                    {
                        'names': ['--flash-file'],
                        'help': (
                            'File used as the emulator flash image. If not specified, esp_emu_flash.bin '
                            'file in the build directory is used.'
                        ),
                        'is_flag': False,
                        'default': '',
                    },
                    {
                        'names': ['--efuse-file'],
                        'help': (
                            'eFuse binary to pass to the emulator. If not specified, the emulator uses its '
                            'built-in default eFuse values.'
                        ),
                        'is_flag': False,
                        'default': '',
                    },
                ],
            }
        },
    }
    return esp_emu_actions
