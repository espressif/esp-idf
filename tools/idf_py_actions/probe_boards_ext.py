# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import sys
from typing import Any

import rich_click as click
from click.core import ParameterSource
from esp_pylib.logger import log
from rich.markup import escape
from rich_click import Context

from idf_py_actions.constants import PREVIEW_TARGETS
from idf_py_actions.constants import SUPPORTED_TARGETS
from idf_py_actions.serial_ext import PORT
from idf_py_actions.tools import PropertyDict
from idf_py_actions.tools import TargetChoice

TARGETS = [t for t in SUPPORTED_TARGETS + PREVIEW_TARGETS if t != 'linux']


def action_extensions(base_actions: dict, project_path: str) -> Any:
    def probe_boards(
        action: str,
        ctx: Context,
        args: PropertyDict,
        json_option: bool,
        target_filter: str | None,
        connect_attempts: int,
        probe_all: bool,
        show_all: bool,
        no_jtag: bool,
    ) -> None:
        # Imported on use: esptool would slow down every idf.py command
        from idf_py_actions.probe_boards.report import render_json
        from idf_py_actions.probe_boards.report import render_text
        from idf_py_actions.probe_boards.scan import scan

        if json_option:
            # Stdout carries only the report
            log.set_info_stream(sys.stderr)
        if args.port and ctx.get_parameter_source('port') == ParameterSource.ENVIRONMENT:
            log.note(escape(f'ESPPORT is set, so only {args.port} is probed. Unset ESPPORT to probe all ports.'))
        report = scan(args.port, target_filter, connect_attempts, probe_all, no_jtag)
        if 'pad_jtag_skipped' in report.metadata:
            log.warn(
                'Another OpenOCD instance is running: PAD JTAG adapters and their UART channels were not scanned. '
                'Stop it for a complete scan.'
            )
        if 'pad_jtag_error' in report.metadata:
            log.warn(escape(f'PAD JTAG adapters were not identified: {report.metadata["pad_jtag_error"]}'))
        if json_option:
            print(render_json(report))
        else:
            log.print(render_text(report, show_all))

    return {
        'actions': {
            'probe-boards': {
                'callback': probe_boards,
                'help': (
                    'List the connected ESP boards with the serial ports and PAD JTAG adapters that reach each '
                    'of them. Probing resets the chips, except a chip on USB-OTG that is already in download mode. '
                    'Only Espressif devices and known USB-to-UART bridges are opened by default. PAD JTAG adapters '
                    'are identified with openocd-esp32.'
                ),
                'options': [
                    PORT,
                    {
                        'names': ['--json', 'json_option'],
                        'is_flag': True,
                        'help': 'Print the report as JSON.',
                    },
                    {
                        'names': ['--target-filter'],
                        'metavar': 'TARGET',
                        'type': TargetChoice(TARGETS),
                        'help': 'Report only the boards of this target, e.g. esp32c6.',
                    },
                    {
                        'names': ['--connect-attempts'],
                        'type': click.IntRange(min=1),
                        'default': 2,
                        'help': 'Connection attempts per serial port.',
                    },
                    {
                        'names': ['--probe-all'],
                        'is_flag': True,
                        'help': 'Also open the ports of unknown vendors.',
                    },
                    {
                        'names': ['--all', 'show_all'],
                        'is_flag': True,
                        'help': 'List the ports of unknown vendors in the text output instead of counting them.',
                    },
                    {
                        'names': ['--no-jtag'],
                        'is_flag': True,
                        'help': 'Skip the PAD JTAG scan.',
                    },
                ],
            },
        },
    }
