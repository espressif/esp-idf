#!/usr/bin/env python
#
# SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
#
import argparse
import errno
import json
import os
import subprocess
import sys
import tempfile
from io import StringIO

from ldgen.entity import EntityDB
from ldgen.fragments import parse_fragment_file
from ldgen.generation import Generation
from ldgen.ldgen_common import LdGenFailure
from ldgen.linker_script import LinkerScript
from ldgen.sdkconfig import SDKConfig
from pyparsing import ParseException
from pyparsing import ParseFatalException


def _update_environment(args):
    env = [(name, value) for (name, value) in (e.split('=', 1) for e in args.env)]
    for name, value in env:
        value = ' '.join(value.split())
        os.environ[name] = value

    if args.env_file is not None:
        env = json.load(args.env_file)
        os.environ.update(env)


def _run_objdump(objdump, library):
    """Run ``objdump -h`` on a library and return its output.

    On some Windows systems, antivirus, endpoint-security or DLP/encryption
    software intercepts short-lived toolchain processes and strips their output
    when the build captures it, so objdump exits successfully but returns empty
    output, while the same command works when run by hand. The output is read
    through a pipe so that this empty result is reliably detectable: it is
    rejected here with an actionable error instead of being fed to the parser
    (which would otherwise report it as a confusing pyparsing error). Capturing
    to a file is deliberately avoided: it would not be guaranteed complete
    either, and a truncated-but-non-empty result could be parsed into a wrong
    linker script instead of failing. See
    https://github.com/espressif/esp-idf/issues/18665 and
    https://github.com/espressif/esp-idf/issues/18727.
    """
    new_env = os.environ.copy()
    # Force the C locale so objdump emits the English 'In archive' header that
    # the section parser expects, regardless of the host locale (see
    # https://github.com/espressif/esp-idf/issues/7903).
    new_env['LC_ALL'] = 'C'

    output = subprocess.check_output([objdump, '-h', library], env=new_env).decode()
    if not output.strip():
        raise LdGenFailure(
            f"'{objdump} -h {library}' ran successfully but returned no output. The toolchain ran "
            'but its output was empty when captured by the build system. This is usually caused by '
            'antivirus, endpoint-security or DLP/encryption software stripping the output of '
            'toolchain processes; the same command often works when run directly in a terminal. '
            'Add an exclusion for the ESP-IDF tools directory in that software, then build again.'
        )
    return output


def _file_type(mode: str):  # type: ignore
    """Open files for argparse arguments (argparse's own file factory is deprecated in Python 3.15)."""

    def _open(path: str):  # type: ignore
        if path == '-':
            stream = sys.stdin if 'r' in mode else sys.stdout
            return stream.buffer if 'b' in mode else stream
        try:
            return open(path, mode, encoding=None if 'b' in mode else 'utf-8')
        except OSError as e:
            raise argparse.ArgumentTypeError(f"can't open '{path}': {e}")

    return _open


def main():
    argparser = argparse.ArgumentParser(description='ESP-IDF linker script generator')

    argparser.add_argument('--input', '-i', help='Linker template file', type=_file_type('r'))

    fragments_group = argparser.add_mutually_exclusive_group()

    fragments_group.add_argument('--fragments', '-f', type=_file_type('r'), help='Input fragment files', nargs='+')

    fragments_group.add_argument(
        '--fragments-list', help='Input fragment files as a semicolon-separated list', type=str
    )

    fragments_group.add_argument(
        '--fragments-list-file',
        type=_file_type('r'),
        help='File containing fragment file paths, one per line',
    )

    argparser.add_argument(
        '--libraries-file', type=_file_type('r'), help='File that contains the list of libraries in the build'
    )

    argparser.add_argument('--output', '-o', help='Output linker script', type=str)

    argparser.add_argument('--config', '-c', help='Project configuration')

    argparser.add_argument('--kconfig', '-k', help='IDF Kconfig file')

    argparser.add_argument(
        '--check-mapping', help='Perform a check if a mapping (archive, obj, symbol) exists', action='store_true'
    )

    argparser.add_argument('--check-mapping-exceptions', help='Mappings exempted from check', type=_file_type('r'))

    argparser.add_argument(
        '--env',
        '-e',
        action='append',
        default=[],
        help='Environment to set when evaluating the config file',
        metavar='NAME=VAL',
    )

    argparser.add_argument(
        '--env-file',
        type=_file_type('r'),
        help='Optional file to load environment variables from. Contents '
        'should be a JSON object where each key/value pair is a variable.',
    )

    argparser.add_argument('--objdump', help='Path to toolchain objdump')

    args = argparser.parse_args()

    input_file = args.input
    libraries_file = args.libraries_file
    config_file = args.config
    output_path = args.output
    kconfig_file = args.kconfig
    objdump = args.objdump

    fragment_files = []
    if args.fragments_list:
        fragment_files = args.fragments_list.split(';')
    elif args.fragments_list_file:
        fragment_files = [line.strip() for line in args.fragments_list_file if line.strip()]
    elif args.fragments:
        fragment_files = args.fragments

    check_mapping = args.check_mapping
    if args.check_mapping_exceptions:
        check_mapping_exceptions = [line.strip() for line in args.check_mapping_exceptions]
    else:
        check_mapping_exceptions = None

    try:
        sections_infos = EntityDB()
        for library in libraries_file:
            library = library.strip()
            if library:
                dump = StringIO(_run_objdump(objdump, library))
                dump.name = library
                try:
                    sections_infos.add_sections_info(dump)
                except ParseException as e:
                    # Non-empty but unparsable section info (for example truncated or
                    # corrupted toolchain output) is reported here rather than allowed to
                    # propagate as a raw pyparsing traceback. The same root cause as the
                    # empty case in _run_objdump applies.
                    raise LdGenFailure(
                        f'failed to parse section information from {library}. The toolchain output '
                        'is incomplete or corrupted. This can be caused by antivirus, '
                        'endpoint-security or DLP/encryption software tampering with the output of '
                        'toolchain processes; the same command often works when run directly in a '
                        f'terminal. Add an exclusion for the ESP-IDF tools directory, then build again.\n{e}'
                    )

        generation_model = Generation(check_mapping, check_mapping_exceptions)

        _update_environment(args)  # assign args.env and args.env_file to os.environ

        sdkconfig = SDKConfig(kconfig_file, config_file)

        for fragment_file in fragment_files:
            try:
                fragment_file = parse_fragment_file(fragment_file, sdkconfig)
            except (ParseException, ParseFatalException) as e:
                # ParseException is raised on incorrect grammar
                # ParseFatalException is raised on correct grammar, but inconsistent contents (ex. duplicate
                # keys, key unsupported by fragment, unexpected number of values, etc.)
                raise LdGenFailure('failed to parse %s\n%s' % (fragment_file, str(e)))
            generation_model.add_fragments_from_file(fragment_file)

        non_contiguous_sram = sdkconfig.evaluate_expression('SOC_MEM_NON_CONTIGUOUS_SRAM')
        mapping_rules = generation_model.generate(sections_infos, non_contiguous_sram)

        script_model = LinkerScript(input_file)
        script_model.fill(mapping_rules)

        with tempfile.TemporaryFile('w+') as output:
            script_model.write(output)
            output.seek(0)

            if not os.path.exists(os.path.dirname(output_path)):
                try:
                    os.makedirs(os.path.dirname(output_path))
                except OSError as exc:
                    if exc.errno != errno.EEXIST:
                        raise

            with open(
                output_path, 'w', encoding='utf-8'
            ) as f:  # only create output file after generation has succeeded
                f.write(output.read())
    except LdGenFailure as e:
        print('linker script generation failed for %s\nERROR: %s' % (input_file.name, e))
        sys.exit(1)


if __name__ == '__main__':
    main()
