# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Render a probe-boards report as text for people or as JSON for tools."""

import json
from collections import Counter
from dataclasses import asdict

from rich.text import Text

from idf_py_actions.constants import PREVIEW_TARGETS
from idf_py_actions.probe_boards.scan import NOT_PROBED
from idf_py_actions.probe_boards.scan import Connection
from idf_py_actions.probe_boards.scan import Report
from idf_py_actions.probe_boards.scan import location_base

# Bump only when an existing field changes its meaning or disappears
SCHEMA_VERSION = 1


def render_json(report: Report) -> str:
    return json.dumps(
        {
            'schema_version': SCHEMA_VERSION,
            'targets': [
                {
                    'target': board.target,
                    'preview': board.target in PREVIEW_TARGETS,
                    'mac': board.mac,
                    'connections': [_json_entry(c) for c in board.connections],
                }
                for board in report.boards
            ],
            'unidentified_ports': [_json_entry(c) for c in report.unidentified_ports],
            'metadata': report.metadata,
        },
        indent=2,
    )


def _json_entry(c: Connection) -> dict:
    return {k: v for k, v in asdict(c).items() if v is not None and k not in ('target', 'mac')}


def render_text(report: Report, show_all: bool) -> Text:
    """Styles carry no meaning of their own: the plain text says everything."""
    if report.metadata['ports_scanned'] == 0:
        return Text('No serial ports found.')
    shown = [c for c in report.unidentified_ports if show_all or (c.type, c.probe_status) != ('unknown', NOT_PROBED)]
    hidden = len(report.unidentified_ports) - len(shown)
    listed = [c for board in report.boards for c in board.connections] + shown
    # A location shown on two lines pairs the channels of one FT2232, which can sit on two boards
    locations = Counter(location_base(c.usb_location) for c in listed if c.usb_location)

    blocks = [Text(f'{len(report.boards)} board(s) identified.', 'bold')]
    for board in report.boards:
        heading = Text(board.target, 'bold green')
        if board.target in PREVIEW_TARGETS:
            heading.append(' (preview)', 'yellow')
        if board.mac:
            heading.append(' ' * max(1, 10 - len(heading)))
            heading.append(f'MAC {board.mac}', 'dim')
        blocks.append(Text('\n').join([heading, *(_line(c, locations) for c in board.connections)]))
    if shown:
        blocks.append(Text('\n').join([Text('Unidentified:', 'yellow'), *(_line(c, locations) for c in shown)]))
    if hidden == 1:
        blocks.append(
            Text('1 other serial port was not probed (unknown vendor): --all lists it, --probe-all probes it.', 'dim')
        )
    elif hidden:
        blocks.append(
            Text(
                f'{hidden} other serial ports were not probed (unknown vendor): '
                '--all lists them, --probe-all probes them.',
                'dim',
            )
        )
    return Text('\n\n').join(blocks)


def _line(c: Connection, locations: Counter) -> Text:
    line = Text('  ')
    line.append(f'{c.type.upper():<7}', 'cyan')
    line.append(f' {c.port or "":<26} ')
    tail = []
    location = location_base(c.usb_location)
    if location and (c.type == 'jtag' or locations[location] > 1):
        tail.append(Text(f'USB {location}', 'dim'))
    if c.error:
        tail.append(Text(c.error, 'red'))
    elif c.probe_status == NOT_PROBED:
        tail.append(Text('not probed', 'dim'))
    line.append(Text(' — ').join(tail))
    line.rstrip()
    return line
