# SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0

import json
import locale
import math
import os
import re
import subprocess
import sys
import tempfile
import time
from enum import Enum
from enum import auto
from pathlib import Path
from typing import Annotated
from typing import Any

from esp_idf_monitor.base.constants import EXIT_EXPECT_TIMEOUT
from esp_idf_monitor.base.constants import EXIT_SCRIPT_ERROR
from rich_click import Context

from idf_py_actions.errors import FatalError
from idf_py_actions.tools import PropertyDict
from idf_py_actions.tools import get_sdkconfig_value
from idf_py_actions.tools import get_target
from idf_py_actions.tools import idf_version

try:
    from idf_component_tools.build_system_tools import CMAKE_PROJECT_LINE
except ImportError:
    CMAKE_PROJECT_LINE = [
        r'include($ENV{IDF_PATH}/tools/cmake/project.cmake)',
        r'include($ENV{IDF_PATH}/tools/cmakev2/idf.cmake)',
    ]


try:
    # mcp >= 2.0: FastMCP was renamed to MCPServer
    from mcp.server import MCPServer as _MCPServer

    MCP_AVAILABLE = True
except ImportError:
    try:
        # mcp 1.x fallback
        from mcp.server.fastmcp import FastMCP as _MCPServer

        MCP_AVAILABLE = True
    except ImportError:
        MCP_AVAILABLE = False


try:
    # Field() feeds per-argument descriptions into a tool's inputSchema (see the
    # Annotated[...] argument hints on monitor_device below).
    # Annotated evaluates Field(...) at import time, and this whole module is imported
    # unconditionally by idf.py on every run, regardless of the command invoked - so without
    # this fallback, idf.py would break entirely on installs that lack the optional
    # "mcp" feature. pydantic ships as a dependency of mcp, so this import only
    # fails when mcp itself is not installed either (see MCP_AVAILABLE above).
    from pydantic import Field
except ImportError:

    def Field(**kwargs: Any) -> Any:  # type: ignore[misc] # noqa: N802
        return None


# Root folder (inside the OS temp directory) that ESP-IDF MCP tool logs are
# written under, one subfolder per tool.
MCP_LOG_ROOT_DIR_NAME = 'esp_idf_mcp_log'

# Bounded wait injected into 'expect' lines that arrive without --timeout.
DEFAULT_MONITOR_TIMEOUT_SEC = 20.0
# Whole-script cap: sum of expect and sleep durations.
MONITOR_MAX_SCRIPT_SEC = 600.0
# Commands the MCP monitor script may contain. Everything else (flash, log, ...)
# is rejected so this tool cannot trigger a rebuild or toggle monitor UI state.
MONITOR_SCRIPT_COMMANDS = frozenset({'expect', 'send', 'sleep', 'reset', 'bootloader', 'exit'})
# Size limit for text embedded directly in a tool result, in characters. Serial
# output belongs in the log file, not in the agent's context.
MONITOR_TAIL_CHARS = 1500
# Size limit for each line of idf.py output in a failure result, in characters. Lines that run
# to kilobytes have their message at the start: a C++ error followed by template types, the
# FAILED line of a CMake re-run followed by paths, cmakev2's list of available components.
IDF_PY_LINE_CHARS = 500
# Protocol version spoken in requests to kconfserver. Startup snapshots may use a newer version.
KCONFSERVER_PROTOCOL_VERSION = 3

# With FORCE_COLOR or TTY_COMPATIBLE in the environment, idf.py and kconfserver colour
# their lines even when captured.
_ANSI_ESCAPE_RE = re.compile(r'\x1B(?:[@-Z\\-_]|\[[0-?]*[ -/]*[@-~])')
# Anchored kconfiglib stderr diagnostics for ignored symbol assignments.
# esp-idf-kconfig < 3.13 prefixes these with "warning: ", while >= 3.13 uses "NOTE: ".
_KCONFIG_INVALID_VALUE_RE = re.compile(
    r'^(?:(?:NOTE|warning):\s+)?the value .+ is invalid for (?P<name>[A-Za-z0-9_]+)'
    r'(?: \(defined at .+\))?, which has type \w+ -- assignment ignored$'
)
_KCONFIG_OUT_OF_RANGE_RE = re.compile(
    r'^(?:(?:NOTE|warning):\s+)?user value \S+ on the \w+ symbol (?P<name>[A-Za-z0-9_]+)'
    r'(?: \(defined at .+\))? ignored due to being outside the active range\b'
)

KconfigValue = bool | int | float | str


class _KconfigMatchStatus(Enum):
    MATCHED = auto()
    NOT_APPLIED = auto()
    UNCONFIRMED = auto()


def _is_valid_project_dir(directory: str) -> bool:
    """
    Determine if the given directory is a valid ESP-IDF project directory.
    - Must be a directory.
    - Must contain a CMakeLists.txt.
    - CMakeLists.txt must include CMAKE_PROJECT_LINE.
    """
    root = Path(directory)

    if not root.is_dir():
        return False
    cmakelists_path = root / 'CMakeLists.txt'
    if not cmakelists_path.is_file():
        return False

    # Normalised patterns (whitespace removed) for whitespace-insensitive matching.
    # CMake treats whitespace inside include(...) as insignificant, so
    # `include( $ENV{...} )` must be accepted alongside `include($ENV{...})`.
    normalised_patterns = [''.join(p.split()) for p in CMAKE_PROJECT_LINE]

    try:
        with open(str(cmakelists_path), encoding='utf-8') as f:
            for line in f:
                line_normalised = ''.join(line.split())
                if any(line_normalised.startswith(pattern) for pattern in normalised_patterns):
                    return True
    except Exception:
        return False

    return False


def _derive_build_dir(effective_dir: str, launch_dir: str, args: PropertyDict) -> str:
    """Use idf.py's build_dir when it belongs to this project; otherwise ``<project>/build``."""
    if launch_dir == effective_dir:
        build_dir = args.get('build_dir', '')
        if build_dir:
            return str(build_dir)
    return os.path.join(effective_dir, 'build')


def _load_project_description(
    launch_dir: str, args: PropertyDict
) -> tuple[str | None, str | None, dict[str, Any] | None]:
    """Resolve project dir, build dir, and ``project_description.json`` without failing.

    Returns ``(project_dir, build_dir, description)``. Any piece that cannot be
    resolved is ``None``. Missing project, build directory, or description is not
    an error.
    """
    project_dir = resolve_default_project_dir(launch_dir)
    if project_dir is None:
        return None, None, None
    build_dir = _derive_build_dir(project_dir, launch_dir, args)
    if not os.path.exists(build_dir):
        return project_dir, None, None
    desc_path = os.path.join(build_dir, 'project_description.json')
    try:
        with open(desc_path, encoding='utf-8') as f:
            description = json.load(f)
    except (OSError, ValueError):
        return project_dir, build_dir, None
    if not isinstance(description, dict):
        return project_dir, build_dir, None
    return project_dir, build_dir, description


def _monitor_normalize_expect_line(line: str, default_expect_duration: float) -> tuple[str, float | None]:
    """Inject '--timeout default_expect_duration' into a bare 'expect' line.

    Returns (line, expect_duration): expect_duration is the bound this line
    ends up with, or None if the line already carries a --timeout the monitor
    will reject - left untouched so the monitor reports the script error
    itself. Timeout syntax is parsed the same way CommandReader parses it.
    """
    command, _, argument = line.partition(' ')
    argument = argument.strip()
    if argument.startswith('--timeout'):
        parts = argument.split(None, 2)
        try:
            expect_duration = float(parts[1])
        except (IndexError, ValueError):
            return line, None
        if not math.isfinite(expect_duration) or expect_duration <= 0:
            return line, None
        return line, expect_duration
    return (
        ' '.join(filter(None, [command, '--timeout', f'{default_expect_duration:g}', argument])),
        default_expect_duration,
    )


def _monitor_parse_sleep_duration(line: str) -> float | None:
    """Return the duration of a 'sleep' line, or None if the monitor would
    reject it (such a line is skipped, so it costs no time)."""
    argument = line.partition(' ')[2].strip()
    try:
        sleep_duration = float(argument)
    except ValueError:
        return None
    if not math.isfinite(sleep_duration) or sleep_duration <= 0:
        return None
    return sleep_duration


def _save_monitor_output(output: str) -> str:
    """Save the monitor's output to a log file and describe where it went, or
    inline a tail on failure - keeps the full serial dump out of the agent's context.

    *output* is the monitor's merged stdout and stderr: the chip prints serial
    data on stdout while the monitor's own '--- ' lines (decoded panic
    backtraces among them) go to stderr, so both streams are captured through
    one pipe to keep a decoded backtrace next to the raw one that triggered it.
    """
    log_dir = Path(tempfile.gettempdir()) / MCP_LOG_ROOT_DIR_NAME / 'action_monitor'
    log_path = log_dir / f'monitor_{time.strftime("%Y%m%d_%H%M%S")}.log'
    try:
        log_dir.mkdir(parents=True, exist_ok=True)
        log_path.write_text(output, encoding='utf-8', errors='replace')
        # Path on its own line so an agent cannot paraphrase the character
        # count and drop the location.
        return f'Log file: {log_path}\nMonitor output: {len(output)} characters. Read or grep that file.'
    except OSError as e:
        return f'Log file could not be written ({e}), so here is its tail instead:\n{tail(output, MONITOR_TAIL_CHARS)}'


def _monitor_status(returncode: int) -> str:
    """Explain a monitor exit code, so the agent does not have to scrape stderr."""
    if returncode == 0:
        return 'Monitor script completed successfully (exit code 0).'
    if returncode == EXIT_EXPECT_TIMEOUT:
        return (
            f'An expect pattern was not seen before its --timeout elapsed (exit code {returncode}). '
            'The monitor aborted the rest of the script.'
        )
    if returncode == EXIT_SCRIPT_ERROR:
        return (
            f'The monitor rejected the script (exit code {returncode}): invalid expect syntax, '
            'timeout value or regular expression.'
        )
    return f'The monitor exited with code {returncode}.'


def _monitor_project_args(baud: str | int | None, launch_dir: str, args: PropertyDict) -> list[str]:
    """Baud, optional decode metadata, and ELF files derived from the project build."""
    extra: list[str] = []
    _, build_dir, description = _load_project_description(launch_dir, args)

    # baud: explicit argument, else monitor_baud from the description
    if baud is not None:
        extra += ['-b', str(baud)]
    elif description is not None and description.get('monitor_baud') is not None:
        extra += ['-b', str(description['monitor_baud'])]

    if description is None or not build_dir:
        return extra

    # ELF files (app ELF first, same order as idf.py monitor)
    elf_file = os.path.join(build_dir, description.get('app_elf', '') or '')
    elf_list = [str(elf) for elf in Path(build_dir).rglob('*.elf')]
    if elf_file and elf_file in elf_list:
        elf_list.insert(0, elf_list.pop(elf_list.index(elf_file)))
    # without ELF files, metadata has no additional value to monitor
    if not elf_list:
        return extra

    # toolchain / target / decode flags (only useful with ELFs)
    toolchain_prefix = description.get('monitor_toolprefix')
    if toolchain_prefix:
        extra += ['--toolchain-prefix', str(toolchain_prefix)]
    config_file = str(description.get('config_file') or '')
    coredump_decode = get_sdkconfig_value(config_file, 'CONFIG_ESP_COREDUMP_DECODE')
    if coredump_decode is not None:
        extra += ['--decode-coredumps', coredump_decode]
    target = description.get('target')
    if target:
        extra += ['--target', str(target)]
    revision = description.get('min_rev')
    if revision:
        extra += ['--revision', str(revision)]
    if get_sdkconfig_value(config_file, 'CONFIG_IDF_TARGET_ARCH_RISCV'):
        extra += ['--decode-panic', 'backtrace']
    extra += elf_list
    return extra


def _trim_note_chains(lines: list[str]) -> list[str]:
    """Keep only the last note of each chain of GCC notes, the one pointing at the user's code.

    For an error inside a macro such as ESP_LOGI() or a template such as std::set, GCC
    adds a note for every level the error passed through: first inside the header, last
    at the line in the user's file. Each note comes with its source and caret lines.
    """
    CHAIN_NOTE_RE = re.compile(r'.*(: note: in (definition|expansion) of macro |:\d+:\d+:   required from )')
    SOURCE_LINE_RE = re.compile(r' *\d* \|')
    kept: list[str] = []
    # Index of the previous note in kept. Any line other than its source lines resets it.
    previous_note_index = None
    for line in lines:
        if CHAIN_NOTE_RE.match(line):
            if previous_note_index is not None:
                # Another note follows, so the previous one was not the last of its chain.
                del kept[previous_note_index:]
            previous_note_index = len(kept)
        elif not SOURCE_LINE_RE.match(line):
            previous_note_index = None
        kept.append(line)
    return kept


def _cut_long_lines(lines: list[str]) -> str:
    """Join the lines, cutting each one longer than IDF_PY_LINE_CHARS and marking the cut with ' ...'."""
    return '\n'.join(f'{line[:IDF_PY_LINE_CHARS]} ...' if len(line) > IDF_PY_LINE_CHARS else line for line in lines)


def _ninja_failures(lines: list[str]) -> str:
    """Return ninja's FAILED blocks from idf.py stdout, shortened for the agent.

    Returns up to BLOCKS_SHOWN blocks of at most BLOCK_CHARS characters each, then a count
    of the blocks left out. A block is the FAILED line and the output of the failed command,
    with GCC's macro and template notes trimmed and every line cut to IDF_PY_LINE_CHARS. The
    command line is dropped: it is the full compiler or linker call, several KB of flags and
    include paths that do not help to fix the error.
    """
    # One C++ template error can exceed 100 KB, and a broken header fails every file including it.
    BLOCK_CHARS = 3000
    BLOCKS_SHOWN = 3
    # A failed step is printed as 'FAILED: <outputs>', the command line and the command's
    # output, which ends at ninja's next line.
    NINJA_BLOCK_END_RE = re.compile(r'\[\d+/\d+\] |FAILED: |ninja: ')
    failed_at = [i for i, line in enumerate(lines) if line.startswith('FAILED: ')]
    blocks = []
    for i in failed_at[:BLOCKS_SHOWN]:
        end = next((j for j in range(i + 2, len(lines)) if NINJA_BLOCK_END_RE.match(lines[j])), len(lines))
        # Keep the FAILED line and the command's output, without the command line.
        block = _cut_long_lines([lines[i], *_trim_note_chains(lines[i + 2 : end])])
        if len(block) > BLOCK_CHARS:
            # The first error is usually the root cause; later ones follow from it.
            cut = block.rfind('\n', 0, BLOCK_CHARS)
            block = f'{block[:cut]}\n[...truncated...]'
        blocks.append(block)
    if len(failed_at) > BLOCKS_SHOWN:
        blocks.append(f'[...{len(failed_at) - BLOCKS_SHOWN} more failed steps...]')
    return '\n'.join(blocks)


def _stdout_hints(lines: list[str]) -> list[str]:
    """Return the hints from idf.py stdout outside failed steps, each with its continuation lines.

    In interactive mode, as in the flash step of idf.py flash, idf.py prints a hint right after
    the line it matched, so the hint can be inside a failed step. Such a hint is returned with
    the step by _ninja_failures().
    """
    # Most hints come at the end, but the component manager prints one amid CMake's output,
    # on the line of the dots it prints for the components it solved.
    HINT_START_RE = re.compile(r'\.*HINT: ')
    HINT_END_RE = re.compile(r'\[\d+/\d+\] |FAILED: |ninja: |-- ')
    # A failed step runs from its FAILED line to ninja's next line.
    STEP_END_RE = re.compile(r'\[\d+/\d+\] |ninja: ')
    hints: list[str] = []
    in_hint = False
    in_step = False
    for line in lines:
        if line.startswith('FAILED: '):
            in_step = True
        elif STEP_END_RE.match(line):
            in_step = False
        if HINT_START_RE.match(line) and not in_step:
            in_hint = True
            line = line.lstrip('.')
        elif HINT_END_RE.match(line):
            in_hint = False
        if in_hint:
            hints.append(line)
    return hints


def _split_stderr_hints(lines: list[str]) -> tuple[list[str], list[str]]:
    """Separate idf.py HINT: blocks from the rest of stderr so tail() does not drop errors for hints.

    RunTool writes idf.py hints to stderr with yellow_print() after the tool's own stderr and
    right before FatalError. Leaving a multi-line hint at the end of stderr lets it eat into
    STDERR_CHARS and push out the start of the error.
    """
    # A hint runs until idf.py's trailing '<tool> failed with exit code N' line (with or without
    # 'ERROR: ') or the start of another stderr diagnostic (as in interactive mode).
    HINT_END_RE = re.compile(
        r'ERROR: |WARNING: |CMake (?:Error|Warning)|Traceback |A fatal error occurred:'
        r'|ninja: |FAILED: |.+ failed with exit code -?\d+$'
    )
    stderr_lines: list[str] = []
    hint_lines: list[str] = []
    in_hint = False
    for line in lines:
        if line.startswith('HINT: '):
            in_hint = True
        elif in_hint and HINT_END_RE.match(line):
            in_hint = False
        if in_hint:
            hint_lines.append(line)
        else:
            stderr_lines.append(line)
    return stderr_lines, hint_lines


def _format_hints(hints: list[str]) -> str:
    """Shorten collected hint lines to IDF_PY_LINE_CHARS per line and HINTS_CHARS total."""
    # A hint takes the lines after it up to the next end marker, and those can be any output.
    HINTS_CHARS = 3000
    text = _cut_long_lines(hints).rstrip('\n')
    if len(text) > HINTS_CHARS:
        cut = text.rfind('\n', 0, HINTS_CHARS)
        text = f'{text[:cut]}\n[...truncated...]'
    return text


def resolve_default_project_dir(launch_dir: str) -> str | None:
    """
    Returns the first valid ESP-IDF project directory from the server's launch
    context, or None if none is found.

    Priority: IDF_MCP_WORKSPACE_FOLDER env var > launch_dir

    Use this from contexts without an explicit ``project_dir`` argument
    """
    for candidate in [os.environ.get('IDF_MCP_WORKSPACE_FOLDER', ''), launch_dir]:
        if candidate and _is_valid_project_dir(candidate):
            return candidate
    return None


def resolve_tool_project_dir(explicit_dir: str | None, launch_dir: str) -> tuple[str | None, str | None]:
    """
    Resolves the effective project directory for an MCP tool call.

    Returns ``(effective_dir, None)`` on success, or ``(None, error_message)``
    on failure. When ``explicit_dir`` is provided it is validated immediately —
    the fallback chain is never tried for an explicit but invalid path.

    Use this from MCP tools that accept a ``project_dir`` argument
    """
    if explicit_dir is not None:
        if not _is_valid_project_dir(explicit_dir):
            return None, f'"{explicit_dir}" is not a valid ESP-IDF project directory.'
        return explicit_dir, None
    effective = resolve_default_project_dir(launch_dir)
    if effective is not None:
        return effective, None
    return None, (
        'No valid ESP-IDF project directory found. '
        'Pass project_dir explicitly, set IDF_MCP_WORKSPACE_FOLDER, '
        'or restart with: idf.py -C <project_dir> mcp-server'
    )


def assemble_monitor_script_from_agent_commands(
    commands: str,
    timeout_sec: float = DEFAULT_MONITOR_TIMEOUT_SEC,
) -> tuple[str, float]:
    """Frame the agent's command body into a runnable monitor script.

    Bounds every 'expect' with --timeout (default *timeout_sec*) and appends
    'exit' if missing, so the monitor always terminates on its own. A leading
    'reset' is not added: the monitor already resets the chip when it opens the
    port. Agent-supplied 'reset' lines are left in place.

    Returns (script, effective_timeout). Raises ValueError if *commands* has no
    command at all, if a line is not one of MONITOR_SCRIPT_COMMANDS, or if the
    script would run longer than MONITOR_MAX_SCRIPT_SEC.

    effective_timeout is the sum of every bounded expect duration plus every
    sleep duration. If the script has neither (for example only 'send'),
    *timeout_sec* is used instead so the monitor process still has a kill bound.
    """
    lines: list[str] = []
    effective_timeout = 0.0
    has_command = False
    allowed = ', '.join(sorted(MONITOR_SCRIPT_COMMANDS))

    for raw_line in commands.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if line.startswith('#'):
            lines.append(line)
            continue
        command = line.partition(' ')[0].lower()
        if command not in MONITOR_SCRIPT_COMMANDS:
            raise ValueError(f'Unsupported monitor command {command!r}. Allowed commands: {allowed}.')
        has_command = True
        if command == 'expect':
            line, expect_duration = _monitor_normalize_expect_line(line, timeout_sec)
            if expect_duration is not None:
                effective_timeout += expect_duration
        elif command == 'sleep':
            sleep_duration = _monitor_parse_sleep_duration(line)
            if sleep_duration is not None:
                effective_timeout += sleep_duration
        lines.append(line)

    if not has_command:
        raise ValueError(
            'No monitor commands given. Pass a commands body with at least one command, '
            'for example: expect --timeout 20 Hello world!'
        )

    if not lines or lines[-1].lower() != 'exit':
        lines.append('exit')

    if effective_timeout <= 0:
        effective_timeout = timeout_sec
    if effective_timeout > MONITOR_MAX_SCRIPT_SEC:
        raise ValueError(f'This script would run for {effective_timeout:g}s. The limit is {MONITOR_MAX_SCRIPT_SEC:g}s.')
    return '\n'.join(lines) + '\n', effective_timeout


def _kconfserver_messages(stdout: str) -> list[dict[str, Any]]:
    """Filter kconfserver JSON objects out of mixed idf.py / CMake / ninja stdout.

    confserver prints build noise and one JSON object per protocol message on the
    same stream. Keep messages regardless of protocol version: kconfserver emits
    its startup snapshot in its newest version, but replies to our request in the
    version we asked for (``KCONFSERVER_PROTOCOL_VERSION``). The caller validates
    only the reply's version.
    """
    messages = []
    for line in stdout.splitlines():
        if not line.startswith('{'):
            continue
        try:
            message = json.loads(line)
        except json.JSONDecodeError:
            continue
        if not isinstance(message, dict):
            continue
        version = message.get('version')
        if not isinstance(version, int) or isinstance(version, bool):
            continue
        if not any(key in message for key in ('values', 'ranges', 'error')):
            continue
        messages.append(message)
    return messages


def _kconfserver_stderr_diagnostics(stderr: str, response_errors: list[str]) -> list[str]:
    """Return non-routine diagnostic lines printed by kconfserver while handling a request."""
    clean = _ANSI_ESCAPE_RE.sub('', stderr)
    lines = [line.strip() for line in clean.splitlines() if line.strip()]
    # Ignore CMake / startup output printed before kconfserver begins reading requests.
    ready_marker = 'Server running, waiting for requests on stdin...'
    if ready_marker in lines:
        lines = lines[lines.index(ready_marker) + 1 :]
    # esp-idf-kconfig < 3.13 logs errors as "Error: ...", while >= 3.13 uses "ERROR: ...".
    reported = {f'{prefix}: {err}' for err in response_errors for prefix in ('ERROR', 'Error')}
    diagnostics: list[str] = []
    for line in lines:
        if line in reported:
            continue
        if line.startswith(('Set ', 'Loading config from ', 'Saving config to ')) or (
            line.startswith('Reset ') and line.endswith(('to default value', 'to default values'))
        ):
            continue
        diagnostics.append(line)
    return list(dict.fromkeys(diagnostics))


def _kconfig_stderr_rejected_symbol(diagnostics: list[str], name: str) -> bool:
    """Return True if kconfiglib reported *name* as ignored on stderr."""
    return any(
        match.group('name') == name
        for line in diagnostics
        if (match := _KCONFIG_INVALID_VALUE_RE.match(line) or _KCONFIG_OUT_OF_RANGE_RE.match(line))
    )


def _parse_int(text: str, base: int) -> int | None:
    try:
        return int(text, base)
    except ValueError:
        return None


def _kconfig_value_match(requested: KconfigValue, value: KconfigValue | None) -> _KconfigMatchStatus:
    """Compare the requested and resulting Kconfig values.

    Returns ``UNCONFIRMED`` only when an unprefixed numeric string could be parsed
    as either decimal or hexadecimal with different values and matches one of them.
    """
    if isinstance(value, bool) or isinstance(requested, bool):
        # True and False must not match 1 and 0.
        return _KconfigMatchStatus.MATCHED if value is requested else _KconfigMatchStatus.NOT_APPLIED
    if isinstance(value, int):
        # An INT and a HEX both come back as integers, but accept different string forms.
        if isinstance(requested, int):
            return _KconfigMatchStatus.MATCHED if requested == value else _KconfigMatchStatus.NOT_APPLIED
        if not isinstance(requested, str):
            return _KconfigMatchStatus.NOT_APPLIED
        dec_val = _parse_int(requested, 10)
        raw_hex = _parse_int(requested, 16)
        hex_val = raw_hex if raw_hex is not None and raw_hex >= 0 else None
        if value not in (dec_val, hex_val):
            return _KconfigMatchStatus.NOT_APPLIED
        if dec_val is not None and hex_val is not None and dec_val != hex_val:
            return _KconfigMatchStatus.UNCONFIRMED
        return _KconfigMatchStatus.MATCHED
    if isinstance(value, float):
        try:
            parsed_float = float(requested)
        except (OverflowError, TypeError, ValueError):
            return _KconfigMatchStatus.NOT_APPLIED
        return (
            _KconfigMatchStatus.MATCHED
            if math.isfinite(parsed_float) and parsed_float == value
            else _KconfigMatchStatus.NOT_APPLIED
        )
    return _KconfigMatchStatus.MATCHED if value is not None and value == requested else _KconfigMatchStatus.NOT_APPLIED


def assemble_kconfserver_request_from_agent_options(
    options: dict[str, KconfigValue] | None, reset: list[str] | None
) -> str:
    """Turn the agent's options/reset into one kconfserver protocol request line.

    Strips a mistaken ``CONFIG_`` prefix if present, rejects empty input, and ends
    with ``save: null`` so kconfserver writes the sdkconfig it already loaded.
    """
    if not options and not reset:
        raise ValueError('Pass at least one Kconfig symbol in options or reset.')

    request: dict[str, Any] = {'version': KCONFSERVER_PROTOCOL_VERSION}
    if options:
        request['set'] = {name.removeprefix('CONFIG_'): value for name, value in options.items()}
    if reset:
        names = [name.removeprefix('CONFIG_') for name in reset]
        # kconfserver also accepts 'all' and menu IDs, which would reset whole groups of options.
        if any(name == 'all' or '-' in name for name in names):
            raise ValueError('Pass only individual Kconfig symbol names in reset, not "all" or menu IDs.')
        request['reset'] = names
    request['save'] = None  # Reuse the path kconfserver loaded, including any SDKCONFIG override.
    return json.dumps(request) + '\n'


def describe_kconfserver_result(
    initial: dict[str, Any],
    response: dict[str, Any],
    options: dict[str, KconfigValue] | None,
    reset: list[str] | None,
    stderr: str = '',
) -> str:
    """Report Kconfig changes using the startup snapshot and the reply to the request.

    At startup, kconfserver loads the project's sdkconfig and reports the
    symbol values, ranges, visibility, and default status before any edits.
    The reply lists changes from that snapshot but omits removed entries.
    Use visibility to avoid reporting a hidden symbol's old value as saved.
    """
    # Cap how many dependency/choice side effects appear in the tool result.
    # Setting one option can change dozens of related symbols. List only the
    # first N side effects and summarize the rest with a count.
    SIDE_EFFECTS_SHOWN = 30

    initial_values = initial.get('values', {})
    changes = response.get('values', {})
    values = {**initial_values, **changes}
    prior_ranges = initial.get('ranges', {})
    ranges = response.get('ranges', {})
    visibility = response.get('visible', {})
    hidden = {
        name: 'no longer visible' if name in visibility else 'not visible'
        for name, visible in {**initial.get('visible', {}), **visibility}.items()
        if not visible
    }
    defaults = {**initial.get('defaults', {}), **response.get('defaults', {})}
    errors = response.get('error', [])
    diagnostics = _kconfserver_stderr_diagnostics(stderr, errors)
    not_applied = bool(errors)
    requested_names = set()
    reset_names = dict.fromkeys(key.removeprefix('CONFIG_') for key in reset or [])
    lines = []
    for key, requested in (options or {}).items():
        name = key.removeprefix('CONFIG_')
        requested_names.add(name)
        if name in reset_names:
            continue  # The reply only shows the final state after the reset.
        if name in hidden:
            not_applied = True
            lines.append(f'{name}: {hidden[name]}, cannot confirm saved value for request {json.dumps(requested)}')
            continue
        value = values.get(name)
        line = f'{name}: {json.dumps(value)}'
        match_status = (
            _KconfigMatchStatus.NOT_APPLIED
            if _kconfig_stderr_rejected_symbol(diagnostics, name)
            else _kconfig_value_match(requested, value)
        )
        if match_status is not _KconfigMatchStatus.MATCHED:
            not_applied = True
            if match_status is _KconfigMatchStatus.UNCONFIRMED:
                line += f', requested {json.dumps(requested)}, acceptance not confirmed'
            else:
                line += f', not applied, requested {json.dumps(requested)}'
            if name in changes and name in initial_values:
                line += f', previous value was {json.dumps(initial_values[name])}'
            if name in ranges:
                low, high = ranges[name]
                line += f', allowed range {low}..{high}'
            elif name in prior_ranges:
                # Protocol v3 does not say when a conditional range disappears.
                low, high = prior_ranges[name]
                line += f', prior range {low}..{high}'
        lines.append(line)

    for name in reset_names:
        if defaults.get(name):
            value_desc = hidden.get(name) or (json.dumps(values[name]) if name in values else 'value not reported')
            detail = f'{value_desc} (using default)'
        elif name in hidden:
            not_applied = True
            detail = f'{hidden[name]}, cannot confirm reset'
        else:
            not_applied = True
            detail = f'{json.dumps(values.get(name))}, reset not applied'
        if name in requested_names:
            detail += ', reset requested after set'
        lines.append(f'{name}: {detail}')
        requested_names.add(name)
    if reset:
        lines.append('Project defaults in sdkconfig.defaults can change these values on the next build.')

    newly_hidden = [name for name in visibility if name in hidden and name in initial_values]
    others = [name for name in dict.fromkeys([*changes, *newly_hidden]) if name not in requested_names]
    if others:
        lines.append('Other options changed:')
        for name in others[:SIDE_EFFECTS_SHOWN]:
            value_desc = 'no longer visible' if name in hidden and name in visibility else json.dumps(changes[name])
            lines.append(f'{name}: {value_desc}')
        if len(others) > SIDE_EFFECTS_SHOWN:
            lines.append(f'[...{len(others) - SIDE_EFFECTS_SHOWN} more]')

    # A failed save is a protocol error, not a non-zero process exit.
    if any(error.startswith('Failed to save to ') for error in errors):
        status = 'Failed to save sdkconfig. The values below are from the unsaved configuration.'
    elif not_applied:
        status = 'Some requested changes were not applied or could not be confirmed. Confserver saved sdkconfig.'
    else:
        status = 'Changes saved to sdkconfig.'
    output_lines = [status, *lines, *errors]
    if not_applied and diagnostics:
        output_lines.extend(diagnostics)
    return '\n'.join(output_lines)


def decode_stream(stream: Any) -> str:
    """Decode a subprocess stream that may be bytes even in text mode.

    TimeoutExpired carries the output collected so far as bytes on POSIX, while
    a completed run in text mode yields str.
    """
    if stream is None:
        return ''
    if isinstance(stream, bytes):
        return stream.decode('utf-8', errors='replace')
    return str(stream)


def tail(text: str, limit: int) -> str:
    """Return at most the last *limit* characters of *text*, marking a cut."""
    text = text.strip()
    if len(text) <= limit:
        return text
    return f'[...truncated...]\n{text[-limit:]}'


def idf_py_failure_output(result: subprocess.CompletedProcess[str]) -> str:
    """Describe a failed idf.py run for the agent, without the bulk of the build output.

    Returns, each part only if present:
    - shortened failed ninja steps from stdout,
    - hints idf.py printed on stdout or stderr outside the failed steps,
    - the rest of stderr, where CMake, esptool and Make report errors, with every line cut to
      IDF_PY_LINE_CHARS and then cut to its last STDERR_CHARS characters,
    - a closing note naming the idf.py log files that hold the full output.
    If none is present, returns a line with idf.py's exit code.
    """
    # A Python tool run several times can print the same traceback each time.
    STDERR_CHARS = 3000
    # idf.py's last stderr line is '<tool> failed with exit code 1, output of the
    # command is in the <stderr log> and <stdout log>' (with or without 'ERROR: ').
    # The paths move to the closing note.
    LOG_FILES_RE = re.compile(
        r', output of the command is in the (?P<stderr>.+idf_py_stderr_output_\d+)'
        r' and (?P<stdout>.+idf_py_stdout_output_\d+)$'
    )
    # yellow_print() writes '\x1b[0;33mHINT: ...' without a leading newline; if the tool's
    # stderr lacked a final newline, preserve that boundary before stripping ANSI codes.
    STDERR_HINT_JOIN_RE = re.compile(r'([^\n])\x1B\[[0-9;]*m(?=HINT:)')
    lines = _ANSI_ESCAPE_RE.sub('', decode_stream(result.stdout)).splitlines()
    raw_stderr = STDERR_HINT_JOIN_RE.sub(r'\1\n', decode_stream(result.stderr))
    stderr = _ANSI_ESCAPE_RE.sub('', raw_stderr).strip()
    if log_files := LOG_FILES_RE.search(stderr):
        # Leaves '<tool> failed with exit code 1' (or 'ERROR: <tool> failed with exit code 1').
        stderr = stderr[: log_files.start()]
    stderr_lines, stderr_hints = _split_stderr_hints(stderr.splitlines())
    parts = []
    if failures := _ninja_failures(lines):
        parts.append(f'Failed build steps:\n{failures}')
    if hints := _format_hints(_stdout_hints(lines) + stderr_hints):
        parts.append(hints)
    if stderr_text := tail(_cut_long_lines(stderr_lines), STDERR_CHARS):
        # Lines are cut first, so that one long line cannot push out the error printed before it.
        parts.append(f'idf.py stderr:\n{stderr_text}')
    if log_files:
        parts.append(
            'If the output above does not explain the failure, the full idf.py output is in '
            f'{log_files["stdout"]} and {log_files["stderr"]}.'
        )
    if not parts:
        return f'idf.py failed with exit code {result.returncode}, without a failed step, hint or stderr in its output.'
    return '\n'.join(parts)


def _tool_subprocess_env() -> dict[str, str]:
    """Environment for MCP tool child processes that run idf.py (or confserver).

    Forces ninja's default status format (``_ninja_failures`` depends on it) and
    unbuffered Python output so idf.py lines stay in order with ninja's.
    """
    return {**os.environ, 'NINJA_STATUS': '[%f/%t] ', 'PYTHONUNBUFFERED': '1'}


def _run_cmd(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    """Run a tool handler's command and capture its output as text.

    stdin is DEVNULL because the MCP server's stdin is the long-lived JSON-RPC
    transport pipe. A child that inherits it can hang instead of exiting.
    Tool output is not guaranteed to be UTF-8, and a strict decode would lose
    the exit code, so undecodable bytes are replaced.
    """
    return subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        errors='replace',
        stdin=subprocess.DEVNULL,
        env=_tool_subprocess_env(),
    )


def action_extensions(base_actions: dict, project_path: str) -> dict:
    """ESP-IDF MCP Server Extension"""

    def start_mcp_server(action_name: str, ctx: Context, args: PropertyDict, **kwargs: Any) -> None:
        """Start MCP server for ESP-IDF project integration"""

        if not MCP_AVAILABLE:
            raise FatalError(
                'MCP dependencies not available. '
                'Install ESP-IDF using the EIM installer and select the "mcp" feature to be included. '
                'For more information, refer to the official Espressif EIM Installer documentation '
                'or use "idf.py docs" and search for EIM configuration instructions.'
            )

        # Resolve the default project directory. Then derive the startup log line, and the
        # bound_hint that is appended to every tool's description so the LLM driving
        # the MCP client knows when (not) to pass project_dir.
        startup_default_dir = resolve_default_project_dir(project_path)
        if startup_default_dir is not None:
            print(f'INFO: Starting ESP-IDF MCP Server. Default project: {startup_default_dir}', file=sys.stderr)
            bound_hint = (
                f"This MCP server was launched with '{startup_default_dir}' as the default ESP-IDF "
                'project. Leave project_dir as None to operate on this project. Only set project_dir '
                '(absolute path to a directory containing a CMakeLists.txt with project()) when the '
                'user explicitly asks to operate on a different ESP-IDF project.'
            )
        else:
            print(
                'INFO: Starting ESP-IDF MCP Server. No project directory configured at startup. '
                'Pass project_dir in each tool call, or set IDF_MCP_WORKSPACE_FOLDER, '
                'or restart with: idf.py -C <project_dir> mcp-server',
                file=sys.stderr,
            )
            bound_hint = (
                'This MCP server was launched without a project context. You MUST pass project_dir '
                '(absolute path to a directory containing a CMakeLists.txt with project()) on every '
                'call, otherwise the call will fail.'
            )

        # Initialize MCP server — project validity is checked per-tool call
        mcp = _MCPServer('ESP-IDF')

        # === TOOLS (Actions) ===
        @mcp.tool(description=f'Build the ESP-IDF project (runs `idf.py build`). {bound_hint}')
        def build_project(project_dir: str | None = None) -> str:
            """Build the ESP-IDF project.

            Args:
                project_dir: Optional absolute path to a valid ESP-IDF project directory.
                    Leave as None to use the project this MCP server was launched with
                    (or the IDF_MCP_WORKSPACE_FOLDER environment variable). Set this
                    only to override that default with another project.
            """
            effective_dir, error = resolve_tool_project_dir(project_dir, project_path)
            if error:
                return error
            assert effective_dir is not None  # mypy narrowing
            try:
                cmd = [
                    sys.executable,
                    os.path.join(os.environ['IDF_PATH'], 'tools', 'idf.py'),
                    '-C',
                    effective_dir,
                    'build',
                ]
                print(f'INFO: Building project with command: {" ".join(cmd)} in path: {effective_dir}', file=sys.stderr)
                result = _run_cmd(cmd)
                if result.returncode == 0:
                    print('INFO: Build successful', file=sys.stderr)
                    return 'Successfully built project'
                else:
                    output = idf_py_failure_output(result)
                    print(f'ERROR: Build failed:\n{output}', file=sys.stderr)
                    return f'Build failed:\n{output}'
            except Exception as e:
                print(f'ERROR: Build failed: {str(e)}', file=sys.stderr)
                return f'Build failed: {str(e)}'

        @mcp.tool(
            description=(
                'Set the ESP-IDF target chip (esp32, esp32s3, esp32c6, etc.) for the project '
                f'(runs `idf.py set-target`). {bound_hint}'
            )
        )
        def set_target(target: str, project_dir: str | None = None) -> str:
            """Set the ESP-IDF target for the project.

            Args:
                target: Target chip identifier (e.g. esp32, esp32s3, esp32c6).
                project_dir: Optional absolute path to a valid ESP-IDF project directory.
                    Leave as None to use the project this MCP server was launched with
                    (or the IDF_MCP_WORKSPACE_FOLDER environment variable). Set this
                    only to override that default with another project.
            """
            effective_dir, error = resolve_tool_project_dir(project_dir, project_path)
            if error:
                return error
            assert effective_dir is not None  # mypy narrowing
            try:
                cmd = [
                    sys.executable,
                    os.path.join(os.environ['IDF_PATH'], 'tools', 'idf.py'),
                    '-C',
                    effective_dir,
                    'set-target',
                    target,
                ]
                print(f'INFO: Setting target with command: {" ".join(cmd)} in path: {effective_dir}', file=sys.stderr)
                result = _run_cmd(cmd)
                if result.returncode == 0:
                    print(f'INFO: Target set to: {target}', file=sys.stderr)
                    return f'Target set to: {target}'
                else:
                    output = idf_py_failure_output(result)
                    print(f'ERROR: Failed to set target:\n{output}', file=sys.stderr)
                    return f'Failed to set target:\n{output}'
            except Exception as e:
                print(f'ERROR: Failed to set target: {str(e)}', file=sys.stderr)
                return f'Error setting target: {str(e)}'

        @mcp.tool(
            description=(
                'Set ESP-IDF Kconfig options or reset them to their defaults (runs `idf.py confserver`). '
                'Saves applied changes to sdkconfig and reports the resulting values and any changes it '
                f'could not apply or confirm. {bound_hint}'
            )
        )
        def set_config_options(
            options: Annotated[
                dict[str, KconfigValue] | None,
                Field(
                    description=(
                        'Kconfig symbol names without the CONFIG_ prefix, mapped to new values. '
                        'Use true/false for booleans, numbers for integers and floats, a number or hex string '
                        '("0x8000") for hex, and single-line strings for text. Select a choice by setting the desired '
                        'option to true. You can enable a dependency and set its dependent options together.'
                    )
                ),
            ] = None,
            reset: Annotated[
                list[str] | None,
                Field(
                    description=(
                        'Kconfig symbol names without the CONFIG_ prefix, to restore to defaults after options.'
                    )
                ),
            ] = None,
            project_dir: str | None = None,
        ) -> str:
            """Apply Kconfig changes to the selected project and report the resulting values."""
            effective_dir, error = resolve_tool_project_dir(project_dir, project_path)
            if error:
                return error
            assert effective_dir is not None  # mypy narrowing

            supplied_options = {}
            rejected = []
            for name, value in (options or {}).items():
                if isinstance(value, str) and ('\n' in value or '\r' in value):
                    rejected.append(f'{name.removeprefix("CONFIG_")}: not sent. Kconfig strings must be single-line.')
                else:
                    supplied_options[name] = value
            if rejected and not supplied_options and not reset:
                return '\n'.join(['No Kconfig changes made.', *rejected])
            try:
                request = assemble_kconfserver_request_from_agent_options(supplied_options, reset)
            except ValueError as e:
                return '\n'.join([str(e), *rejected])

            try:
                cmd = [
                    sys.executable,
                    os.path.join(os.environ['IDF_PATH'], 'tools', 'idf.py'),
                    '-C',
                    effective_dir,
                    'confserver',
                ]
                print(
                    f'INFO: Running kconfserver: {" ".join(cmd)}\nRequest: {request.strip()}',
                    file=sys.stderr,
                )
                # With input set, run() opens stdin as a pipe. Do not pass DEVNULL here.
                result = subprocess.run(
                    cmd,
                    input=request,
                    capture_output=True,
                    text=True,
                    errors='replace',
                    env=_tool_subprocess_env(),
                )
            except Exception as e:
                print(f'ERROR: Failed to set config options: {e}', file=sys.stderr)
                return '\n'.join([f'Failed to set config options: {e}', *rejected])

            if result.returncode != 0:
                output = idf_py_failure_output(result)
                print(f'ERROR: Failed to set config options:\n{output}', file=sys.stderr)
                return '\n'.join([f'Failed to set config options:\n{output}', *rejected])

            stderr = decode_stream(result.stderr).strip()
            messages = _kconfserver_messages(decode_stream(result.stdout))
            if len(messages) < 2:
                # confserver stderr is short status / errors, not a long serial dump.
                message = 'Failed to set config options: kconfserver did not answer.'
                if stderr:
                    message += f'\n{stderr}'
                print(f'ERROR: {message}', file=sys.stderr)
                return '\n'.join([message, *rejected])

            # Startup snapshot (any version) followed by the reply (must be KCONFSERVER_PROTOCOL_VERSION).
            initial, response = messages[-2:]
            response_errors = response.get('error', [])
            for message in response_errors:
                print(f'ERROR: {message}', file=sys.stderr)
            if any(err.startswith('Unsupported request version') for err in response_errors):
                return '\n'.join(
                    ['Failed to set config options. Nothing was saved to sdkconfig.', *response_errors, *rejected]
                )
            if response.get('version') != KCONFSERVER_PROTOCOL_VERSION:
                message = (
                    f'Failed to set config options: kconfserver replied with protocol version '
                    f'{response.get("version")}, expected {KCONFSERVER_PROTOCOL_VERSION}.'
                )
                print(f'ERROR: {message}', file=sys.stderr)
                return '\n'.join([message, *([stderr] if stderr else []), *response_errors, *rejected])
            if rejected:
                response['error'] = [*response_errors, *rejected]
            return describe_kconfserver_result(initial, response, supplied_options, reset, stderr=stderr)

        @mcp.tool(
            description=(f'Flash the built ESP-IDF project to a connected device (runs `idf.py flash`). {bound_hint}')
        )
        def flash_project(port: str | None = None, project_dir: str | None = None) -> str:
            """Flash the built ESP-IDF project to a connected device.

            Args:
                port: Optional serial port to flash through (e.g. /dev/ttyUSB0, COM3).
                    Leave as None to let idf.py auto-detect.
                project_dir: Optional absolute path to a valid ESP-IDF project directory.
                    Leave as None to use the project this MCP server was launched with
                    (or the IDF_MCP_WORKSPACE_FOLDER environment variable). Set this
                    only to override that default with another project.
            """
            effective_dir, error = resolve_tool_project_dir(project_dir, project_path)
            if error:
                return error
            assert effective_dir is not None  # mypy narrowing
            try:
                flash_args = []
                if port:
                    flash_args.extend(['-p', port])
                flash_args.append('flash')

                cmd = [
                    sys.executable,
                    os.path.join(os.environ['IDF_PATH'], 'tools', 'idf.py'),
                    '-C',
                    effective_dir,
                ] + flash_args
                print(f'INFO: Flashing project with command: {" ".join(cmd)} in path: {effective_dir}', file=sys.stderr)
                result = _run_cmd(cmd)

                if result.returncode == 0:
                    print('INFO: Flash successful', file=sys.stderr)
                    return f'Successfully flashed project{" to port " + port if port else ""}'
                else:
                    output = idf_py_failure_output(result)
                    print(f'ERROR: Flash failed:\n{output}', file=sys.stderr)
                    return f'Flash failed:\n{output}'
            except Exception as e:
                print(f'ERROR: Flash failed: {str(e)}', file=sys.stderr)
                return f'Error flashing: {str(e)}'

        @mcp.tool(
            description=(
                'Run a serial monitor session against a flashed device, driven by a script '
                '(runs `python -m esp_idf_monitor` in non-interactive command mode). '
                'Use this to observe what a device prints and to wait for specific output. '
                'Write the commands body from the project context or from the exact instructions '
                'of the user; allowed commands are expect, send, sleep, reset, bootloader and exit. '
                'The monitor already resets the chip when it opens the port, so do not start the '
                'script with reset unless you need an extra reset later. Set no_reset to skip that '
                'connection reset. ALWAYS end the script with an explicit exit as its last line. '
                'Every expect should be bounded: "expect --timeout <seconds> <regex>". '
                f'The whole script may take at most {MONITOR_MAX_SCRIPT_SEC:g} seconds. '
                'Exit code 0 means the script finished, 110 means an expect pattern never appeared, '
                '2 means the script itself was invalid. '
                'Returns a short status plus a Log file: line with the absolute path of the monitor '
                'log, which holds the serial output together with the monitor messages. '
                'Always quote that path when answering the user; read or '
                'grep the file instead of expecting the whole log inline. '
                'The port is optional and is autodetected when omitted; see project://devices '
                'when several devices are connected.'
            )
        )
        def monitor_device(
            commands: Annotated[
                str,
                Field(
                    description=(
                        'Monitor script body, one command per line (expect, send, sleep, reset, bootloader, exit). '
                        'Bound every wait as "expect --timeout <seconds> <regex>" (default 20 seconds). '
                        f'The whole script may take at most {MONITOR_MAX_SCRIPT_SEC:g} seconds. '
                        'A reset at the start is unnecessary: the monitor resets on connect unless no_reset. '
                        'Leave any later reset in the script. End with exit; the server appends one if missing. '
                        'Lines starting with # are comments.'
                    )
                ),
            ],
            timeout_sec: Annotated[
                float,
                Field(
                    description=(
                        'Wait, in seconds, injected into expect lines that omit --timeout. '
                        f'The whole script may take at most {MONITOR_MAX_SCRIPT_SEC:g} seconds, '
                        'the sum of expect and sleep durations. The monitor process is killed after '
                        'twice that time. If the script has no expect or sleep, twice timeout_sec is used.'
                    )
                ),
            ] = DEFAULT_MONITOR_TIMEOUT_SEC,
            port: str | None = None,
            baud: str | int | None = None,
            no_reset: bool = False,
        ) -> str:
            """Run a scripted esp-idf-monitor session and return a status plus a log path.

            Args:
                port: Optional serial port such as /dev/ttyUSB0 or COM3. Leave as
                    None to let the monitor autodetect it.
                baud: Optional monitor baud rate. When omitted, ``monitor_baud``
                    from ``project_description.json`` is used if that file exists.
                no_reset: Pass --no-reset so the monitor does not reset the chip
                    when it opens the port. Agent-supplied reset commands in the
                    script are left unchanged.
            """
            if not math.isfinite(timeout_sec) or timeout_sec <= 0:
                return f'timeout_sec must be a finite number greater than 0, got {timeout_sec}.'

            try:
                script, effective_timeout = assemble_monitor_script_from_agent_commands(
                    commands, timeout_sec=timeout_sec
                )
                # subprocess.run encodes input with the same errors= used to decode output
                script.encode(locale.getpreferredencoding(False))
            except UnicodeEncodeError as e:
                return f'The monitor script contains a character that cannot be sent to the monitor: {e}'
            except ValueError as e:
                return str(e)
            hard_timeout = 2 * effective_timeout

            cmd = [sys.executable, '-m', 'esp_idf_monitor']
            if port:
                cmd.extend(['-p', port])
            cmd.extend(_monitor_project_args(baud, project_path, args))
            if no_reset:
                cmd.append('--no-reset')

            print(f'INFO: Running monitor: {" ".join(cmd)} (hard timeout {hard_timeout:g}s)', file=sys.stderr)
            print(f'INFO: Monitor script:\n{script}', file=sys.stderr)

            try:
                result = subprocess.run(
                    cmd,
                    input=script,
                    stdout=subprocess.PIPE,
                    # One pipe for both streams keeps the monitor's decoded backtraces
                    # in order with the serial lines they belong to.
                    stderr=subprocess.STDOUT,
                    text=True,
                    errors='replace',
                    timeout=hard_timeout,
                )
            except subprocess.TimeoutExpired as e:
                print(f'ERROR: Monitor killed after {hard_timeout:g}s', file=sys.stderr)
                output = decode_stream(e.output)
                parts = [
                    f'The monitor did not exit on its own and was killed after {hard_timeout:g} seconds '
                    '(twice the time the script should have taken). '
                    'The serial output captured until then was kept.',
                    _save_monitor_output(output),
                ]
                output_tail = tail(output, MONITOR_TAIL_CHARS)
                if output_tail:
                    parts.append(f'Last output before the kill:\n{output_tail}')
                return '\n'.join(parts)
            except Exception as e:
                print(f'ERROR: Monitor failed to run: {e}', file=sys.stderr)
                return f'Failed to run the monitor: {e}'

            print(f'INFO: Monitor exited with code {result.returncode}', file=sys.stderr)
            output = result.stdout or ''
            parts = [_monitor_status(result.returncode), _save_monitor_output(output)]
            if result.returncode != 0:
                output_tail = tail(output, MONITOR_TAIL_CHARS)
                if output_tail:
                    parts.append(f'Last output before the exit:\n{output_tail}')
            return '\n'.join(parts)

        @mcp.tool(
            description=(
                'Create a new ESP-IDF project from the sample template (runs `idf.py create-project`). '
                'A directory named <name> is created inside <path>. Use this only when the user asks '
                'to bootstrap a new project; do not use it on an existing project.'
            )
        )
        def create_project(name: str, path: str | None = None) -> str:
            """Create a new ESP-IDF project from the sample template.

            Args:
                name: Name of the new project; also becomes the subdirectory name.
                path: Optional absolute path to the parent directory in which the
                    <name>/ subdirectory will be created. Leave as None to create
                    it in the directory the MCP server was launched from.
            """
            parent_dir = path or project_path or os.getcwd()
            if not os.path.isdir(parent_dir):
                return f'Parent directory does not exist: {parent_dir}'
            try:
                cmd = [
                    sys.executable,
                    os.path.join(os.environ['IDF_PATH'], 'tools', 'idf.py'),
                    '-C',
                    parent_dir,
                    'create-project',
                    name,
                ]
                print(f'INFO: Creating project "{name}" in {parent_dir}', file=sys.stderr)
                result = _run_cmd(cmd)
                if result.returncode == 0:
                    project_path_new = os.path.join(parent_dir, name)
                    print(f'INFO: Project "{name}" created at {project_path_new}', file=sys.stderr)
                    return f'Project "{name}" created at {project_path_new}'
                else:
                    output = idf_py_failure_output(result)
                    print(f'ERROR: Failed to create project:\n{output}', file=sys.stderr)
                    return f'Failed to create project "{name}":\n{output}'
            except Exception as e:
                print(f'ERROR: Failed to create project: {str(e)}', file=sys.stderr)
                return f'Failed to create project "{name}": {str(e)}'

        @mcp.tool(description=f'Remove build artifacts from the ESP-IDF project (runs `idf.py clean`). {bound_hint}')
        def clean_project(project_dir: str | None = None) -> str:
            """Remove build artifacts from the ESP-IDF project.

            Args:
                project_dir: Optional absolute path to a valid ESP-IDF project directory.
                    Leave as None to use the project this MCP server was launched with
                    (or the IDF_MCP_WORKSPACE_FOLDER environment variable). Set this
                    only to override that default with another project.
            """
            effective_dir, error = resolve_tool_project_dir(project_dir, project_path)
            if error:
                return error
            assert effective_dir is not None  # mypy narrowing
            try:
                cmd = [
                    sys.executable,
                    os.path.join(os.environ['IDF_PATH'], 'tools', 'idf.py'),
                    '-C',
                    effective_dir,
                    'clean',
                ]
                print(f'INFO: Cleaning project with command: {" ".join(cmd)} in path: {effective_dir}', file=sys.stderr)
                result = _run_cmd(cmd)
                if result.returncode == 0:
                    print('INFO: Project cleaned successfully', file=sys.stderr)
                    return 'Project cleaned successfully'
                else:
                    output = idf_py_failure_output(result)
                    print(f'ERROR: Clean failed:\n{output}', file=sys.stderr)
                    return f'Clean failed:\n{output}'
            except Exception as e:
                print(f'ERROR: Error cleaning: {str(e)}', file=sys.stderr)
                return f'Error cleaning: {str(e)}'

        # === RESOURCES (Data Access) ===
        @mcp.resource('project://config')
        def get_project_config() -> str:
            """Get current project configuration"""
            effective_dir, build_dir, description = _load_project_description(project_path, args)
            config: dict[str, Any] = {}

            if effective_dir is None:
                config['error'] = (
                    'No valid ESP-IDF project directory found. '
                    'Set IDF_MCP_WORKSPACE_FOLDER or restart with: idf.py -C <project_dir> mcp-server'
                )
                return json.dumps(config, indent=2)
            config['project_path'] = effective_dir

            if build_dir is None:
                config['build_dir_exists'] = False
                return json.dumps(config, indent=2)

            config['build_dir'] = build_dir
            if description is not None:
                config['project_description'] = description
            else:
                config['project_description'] = 'Project description does not exist'

            return json.dumps(config, indent=2)

        @mcp.resource('project://status')
        def get_project_status() -> str:
            """Get current project build status"""
            status: dict[str, Any] = {}
            try:
                effective_dir = resolve_default_project_dir(project_path)

                if effective_dir is None:
                    status['error'] = (
                        'No valid ESP-IDF project directory found. '
                        'Set IDF_MCP_WORKSPACE_FOLDER or restart with: idf.py -C <project_dir> mcp-server'
                    )
                    status['idf_version'] = idf_version()
                    return json.dumps(status, indent=2)

                status['project_path'] = effective_dir
                status['target'] = get_target(effective_dir)
                status['idf_version'] = idf_version()

                build_dir = _derive_build_dir(effective_dir, project_path, args)
                if os.path.exists(build_dir):
                    status['build_dir'] = build_dir
                    artifacts = ['bootloader', 'partition_table', 'app-flash', 'flash_args']
                    status['artifacts'] = {}
                    for artifact in artifacts:
                        artifact_path = os.path.join(build_dir, artifact)
                        status['artifacts'][artifact] = os.path.exists(artifact_path)
                else:
                    status['build_dir_exists'] = False

                return json.dumps(status, indent=2)
            except Exception as e:
                status['error'] = f'Error getting status: {str(e)}'
                return json.dumps(status, indent=2)

        @mcp.resource('project://devices')
        def get_connected_devices() -> str:
            """Get list of connected devices"""
            try:
                import serial.tools.list_ports

                devices_on_ports = [p.device.strip() for p in serial.tools.list_ports.comports()]
                print(f'Devices: {devices_on_ports}', file=sys.stderr)
                devices = {'available_ports': devices_on_ports if devices_on_ports else []}
                return json.dumps(devices, indent=2)
            except Exception as e:
                return f'Error getting devices: {str(e)}'

        # Start the MCP server. Diagnostics should go to stderr — stdout is reserved
        # for the JSON-RPC transport and any non-JSON bytes can confuse MCP clients.
        print('MCP Server running on stdio...', file=sys.stderr)

        try:
            mcp.run()
        except KeyboardInterrupt:
            print('\nMCP Server stopped.', file=sys.stderr)
        except Exception as e:
            print(f'MCP Server error: {e}', file=sys.stderr)

    # Return the action extension
    return {
        'actions': {
            'mcp-server': {
                'callback': start_mcp_server,
                'help': 'Start MCP (Model Context Protocol) server for AI integration',
                'options': [],
                'forbid_chaining': True,
            },
        }
    }
