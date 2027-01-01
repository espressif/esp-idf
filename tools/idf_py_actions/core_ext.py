# SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import fnmatch
import glob
import json
import locale
import os
import re
import shutil
import subprocess
import sys
from typing import Any
from urllib.error import URLError
from urllib.request import Request
from urllib.request import urlopen
from webbrowser import open_new_tab

import rich_click as click
from esp_pylib.logger import log
from rich.markup import escape
from rich_click import Context

from idf_py_actions.constants import GENERATORS
from idf_py_actions.constants import PREVIEW_TARGETS
from idf_py_actions.constants import SUPPORTED_TARGETS
from idf_py_actions.constants import URL_TO_DOC
from idf_py_actions.errors import FatalError
from idf_py_actions.global_options import global_options
from idf_py_actions.tools import PropertyDict
from idf_py_actions.tools import RunTool
from idf_py_actions.tools import TargetChoice
from idf_py_actions.tools import ensure_build_directory
from idf_py_actions.tools import generate_hints
from idf_py_actions.tools import get_build_context
from idf_py_actions.tools import get_target
from idf_py_actions.tools import idf_version
from idf_py_actions.tools import merge_action_lists
from idf_py_actions.tools import run_target

# If a CMake preset with this name exists, it will be used by default when no '--preset' argument is given.
DEFAULT_CMAKE_PRESET_NAME = 'default'


def action_extensions(base_actions: dict, project_path: str) -> Any:
    def build_target(target_name: str, ctx: Context, args: PropertyDict) -> None:
        """
        Execute the target build system to build target 'target_name'

        Calls ensure_build_directory() which will run cmake to generate a build
        directory (with the specified generator) as needed.
        """
        ensure_build_directory(args, ctx.info_name)
        run_target(target_name, args, force_progression=GENERATORS[args.generator].get('force_progression', False))

    def confserver_target(target_name: str, ctx: Context, args: PropertyDict, buffer_size: int) -> None:
        """
        Execute the idf.py confserver command with the specified buffer size.
        """
        ensure_build_directory(args, ctx.info_name)
        if buffer_size < 2048:
            log.warn(
                f'The specified buffer size {buffer_size} KB is less than the '
                'recommended minimum of 2048 KB for idf.py confserver. Consider increasing it to at least 2048 KB '
                'by setting environment variable IDF_CONFSERVER_BUFFER_SIZE=<buffer size in KB> or by calling '
                'idf.py confserver --buffer-size <buffer size in KB>.'
            )
        try:
            run_target(
                target_name,
                args,
                force_progression=GENERATORS[args.generator].get('force_progression', False),
                buffer_size=buffer_size,
            )
        except ValueError as e:
            if str(e) == 'Separator is not found, and chunk exceed the limit':
                # Buffer size too small/one-line output of the command too long
                raise FatalError(
                    f'ERROR: Command failed with an error message "{e}". '
                    'Try increasing the buffer size to 2048 (or higher) by setting environment variable '
                    'IDF_CONFSERVER_BUFFER_SIZE=<buffer size in KB> or by calling '
                    'idf.py confserver --buffer-size <buffer size in KB>.'
                )
            else:
                raise

    def config_report_target(target_name: str, ctx: Context, args: PropertyDict) -> None:
        """
        Generate a JSON file with the project configuration report in the build/config directory.
        """
        ensure_build_directory(args, ctx.info_name)
        run_target(target_name, args)

    def size_target(
        target_name: str, ctx: Context, args: PropertyDict, output_format: str, output_file: str, diff_map_file: str
    ) -> None:
        """
        Builds the app and then executes a size-related target passed in 'target_name'.
        `tool_error_handler` handler is used to suppress errors during the build,
        so size action can run even in case of overflow.
        """
        build_failed = False

        def tool_error_handler(e: int, stdout: str, stderr: str) -> None:
            nonlocal build_failed
            build_failed = True
            for hint in generate_hints(stdout, stderr):
                log.hint(escape(hint))

        env: dict[str, Any] = {}

        env['ESP_IDF_SIZE_FORCE_TERMINAL'] = '1'
        env['SIZE_OUTPUT_FORMAT'] = output_format
        if output_file:
            env['SIZE_OUTPUT_FILE'] = os.path.abspath(output_file)
        if diff_map_file:
            diff_map_file = os.path.abspath(diff_map_file)
            if os.path.isdir(diff_map_file):
                # The diff_map_file argument is a directory. Try to look for the map
                # file directly in it, in case it's a build directory or in one level below
                # if it's a project directory.
                files = glob.glob(os.path.join(diff_map_file, '*.map')) or glob.glob(
                    os.path.join(diff_map_file, '*/*.map')
                )
                if not files:
                    raise FatalError(f'No diff map file found in {diff_map_file} directory')
                if len(files) > 1:
                    map_files = ', '.join(files)
                    raise FatalError(f'Two or more diff map files {map_files} found in {diff_map_file} directory')
                diff_map_file = files[0]

            env['SIZE_DIFF_FILE'] = diff_map_file

        ensure_build_directory(args, ctx.info_name)
        proj_desc = get_build_context().get('proj_desc') or {}
        map_file = os.path.join(args.build_dir, os.path.splitext(proj_desc['app_elf'])[0] + '.map')
        map_mtime = os.path.getmtime(map_file) if os.path.exists(map_file) else None
        run_target(
            'all',
            args,
            force_progression=GENERATORS[args.generator].get('force_progression', False),
            custom_error_handler=tool_error_handler,
        )

        if proj_desc.get('target') == 'linux':
            log.note("'idf.py size' is not supported for the 'linux' target; skipping size analysis.")
            return

        # The size targets depend on the link, so they fail when the link fails.
        # The linker writes the map file even when the link fails, for example on
        # a memory region overflow. If the build failed and wrote the map file,
        # run the size tool directly on it.
        if build_failed and os.path.exists(map_file) and os.path.getmtime(map_file) != map_mtime:
            size_cmd = [sys.executable, '-m', 'esp_idf_size']
            if output_format != 'default':
                size_cmd.append(f'--format={output_format}')
            if output_file:
                size_cmd.append(f'--output-file={os.path.abspath(output_file)}')
            size_mode = {'size-files': '--files', 'size-components': '--archives'}.get(target_name)
            if size_mode:
                size_cmd.append(size_mode)
            if diff_map_file:
                size_cmd.append(f'--diff={diff_map_file}')
            size_cmd.append(map_file)
            RunTool('esp_idf_size', size_cmd, args.build_dir, env, hints=not args.no_hints)()
            return

        run_target(target_name, args, env=env)

    def list_build_system_targets(target_name: str, ctx: Context, args: PropertyDict) -> None:
        """Shows list of targets known to build system (make/ninja)"""
        build_target('help', ctx, args)

    def menuconfig(target_name: str, ctx: Context, args: PropertyDict, style: str) -> None:
        """Run the menuconfig configuration tool."""
        args.no_hints = True
        if style == 'dark':
            style = 'textual-dark'
        elif style == 'light':
            style = 'textual-light'

        # Compatibility with legacy names
        if style in ['aquatic', 'monochrome', 'default']:
            log.note('Legacy menuconfig styles are deprecated. Using dark style instead.')
            style = 'textual-dark'

        if style:
            os.environ['MENUCONFIG_STYLE'] = style
        build_target(target_name, ctx, args)

    def save_defconfig(target_name: str, ctx: Context, args: PropertyDict, add_menu_labels: bool) -> None:
        if add_menu_labels:
            os.environ['ESP_IDF_KCONFIG_MIN_LABELS'] = '1'
        else:
            # unset variable
            os.environ.pop('ESP_IDF_KCONFIG_MIN_LABELS', None)
        build_target(target_name, ctx, args)

    def refresh_config(action: str, ctx: Context, args: PropertyDict, policy: str) -> None:
        ensure_build_directory(args, ctx.info_name)
        run_target('refresh-config', args=args, env={'KCONFIG_DEFAULTS_POLICY': policy}, interactive=True)

    def fallback_target(target_name: str, ctx: Context, args: PropertyDict) -> None:
        """
        Execute targets that are not explicitly known to idf.py
        """
        ensure_build_directory(args, ctx.info_name)

        try:
            subprocess.check_output(GENERATORS[args.generator]['dry_run'] + [target_name], cwd=args.build_dir)

        except Exception:
            if target_name in ['clang-check', 'clang-html-report']:
                raise FatalError(
                    f'command "{target_name}" requires an additional plugin "pyclang". '
                    'Please install it via "pip install --upgrade pyclang"'
                )

            raise FatalError(f'command "{target_name}" is not known to idf.py and is not a {args.generator} target')

        if target_name.startswith(('menuconfig', 'confserver')) or target_name.endswith(('-menuconfig', '-confserver')):
            # menuconfig needs the terminal, and confserver prints the whole
            # configuration on one line, which is longer than a line read for hints.
            args.no_hints = True
        run_target(target_name, args)

    def verbose_callback(ctx: Context, param: list, value: str) -> str | None:
        if not value or ctx.resilient_parsing:
            return None

        for line in ctx.command.verbose_output:
            print(line)

        return value

    def clean(action: str, ctx: Context, args: PropertyDict) -> None:
        if not os.path.isdir(args.build_dir):
            print(f"Build directory '{args.build_dir}' not found. Nothing to clean.")
            return
        build_target('clean', ctx, args)

    def fullclean(action: str, ctx: Context, args: PropertyDict) -> None:
        build_dir = args.build_dir
        if not os.path.isdir(build_dir):
            print(f"Build directory '{build_dir}' not found. Nothing to clean.")
            return
        if len(os.listdir(build_dir)) == 0:
            print(f"Build directory '{build_dir}' is empty. Nothing to clean.")
            return

        if not os.path.exists(os.path.join(build_dir, 'CMakeCache.txt')):
            raise FatalError(
                f"Directory '{build_dir}' doesn't seem to be a CMake build directory. Refusing to automatically "
                "delete files in this directory. Delete the directory manually to 'clean' it."
            )
        red_flags = ['CMakeLists.txt', '.git', '.svn']
        for red in red_flags:
            red = os.path.join(build_dir, red)
            if os.path.exists(red):
                raise FatalError(
                    f"Refusing to automatically delete files in directory containing '{red}'. "
                    "Delete files manually if you're sure."
                )
        if args.verbose and len(build_dir) > 1:
            symlinks_list = '\n'.join(build_dir)
            print(f'The following symlinks were identified and removed:\n{symlinks_list}')
        for f in os.listdir(build_dir):  # TODO: once we are Python 3 only, this can be os.scandir()
            f = os.path.join(build_dir, f)
            if args.verbose:
                print(f'Removing: {f}')
            if os.path.isdir(f):
                shutil.rmtree(f)
            else:
                os.remove(f)

    def python_clean(action: str, ctx: Context, args: PropertyDict) -> None:
        for root, dirnames, filenames in os.walk(os.environ['IDF_PATH']):
            for d in dirnames:
                if d == '__pycache__':
                    dir_to_delete = os.path.join(root, d)
                    if args.verbose:
                        print(f'Removing: {dir_to_delete}')
                    shutil.rmtree(dir_to_delete)
            for filename in fnmatch.filter(filenames, '*.py[co]'):
                file_to_delete = os.path.join(root, filename)
                if args.verbose:
                    print(f'Removing: {file_to_delete}')
                os.remove(file_to_delete)

    def set_target(action: str, ctx: Context, args: PropertyDict, idf_target: str) -> None:
        if not args['preview'] and idf_target in PREVIEW_TARGETS:
            raise FatalError(
                f"{idf_target} is still in preview. You have to append '--preview' option after "
                'idf.py to use any preview feature.'
            )
        args.define_cache_entry.append('IDF_TARGET=' + idf_target)
        print(f'Set Target to: {idf_target}, new sdkconfig will be created.')
        env = {'_IDF_PY_SET_TARGET_ACTION': '1'}
        ensure_build_directory(args, ctx.info_name, True, env)

    def reconfigure(action: str, ctx: Context, args: PropertyDict) -> None:
        ensure_build_directory(args, ctx.info_name, True)

    def validate_root_options(ctx: Context, args: PropertyDict, tasks: list) -> None:
        args.project_dir = os.path.realpath(args.project_dir)
        if args.build_dir is not None and args.project_dir == os.path.realpath(args.build_dir):
            raise FatalError(
                'Setting the build directory to the project directory is not supported. Suggest dropping '
                "--build-dir option, the default is a 'build' subdirectory inside the project directory."
            )

        # CMake presets have to be initialized once the project directory is known
        # but before falling back to the default build directory
        initialize_cmake_presets(args)

        if args.build_dir is None:
            args.build_dir = os.path.join(args.project_dir, 'build')
        args.build_dir = os.path.realpath(args.build_dir)

    def initialize_cmake_presets(args: PropertyDict) -> None:
        """
        Initialize and validate the use of CMake presets.
        Parse preset, extract variables (like build_dir, generator, preset), and update fields in args accordingly
        to ensure ESP-IDF actions use correct values from chosen preset.
        """
        preset_name = args.preset

        # Load CMake presets from the project directory
        cmakepresets_file_names = ['CMakePresets.json', 'CMakeUserPresets.json']
        config_presets_info = []

        for cmakepresets_file_name in cmakepresets_file_names:
            cmakepresets_file_path = os.path.join(args.project_dir, cmakepresets_file_name)
            if not os.path.exists(cmakepresets_file_path):
                continue
            try:
                with open(cmakepresets_file_path) as f_in:
                    presets_info = json.load(f_in)

                    if not presets_info.get('version'):
                        raise FatalError(
                            f'Found CMake preset file without a version in {cmakepresets_file_name}, '
                            'field "version" is required. '
                            'Current recommended version is 3, as minimal supported cmake version by ESP-IDF is 3.22.1'
                        )

                    for config_preset in presets_info['configurePresets']:
                        if not config_preset.get('name'):
                            raise FatalError(
                                f'Found CMake preset without a name in {cmakepresets_file_name}, '
                                'field "name" is required'
                            )
                        config_presets_info.append(config_preset)
            except FatalError as err:
                raise err
            except Exception as err:
                log.warn(escape(f'Failed to load CMake presets from {cmakepresets_file_name}, {str(err)}'))

        if not config_presets_info:
            if preset_name:
                raise FatalError(f"Preset '{preset_name}' specified, but no CMake presets found")
            return

        preset_names = [preset['name'] for preset in config_presets_info]

        # Determine which preset to use
        if not preset_name and DEFAULT_CMAKE_PRESET_NAME in preset_names:
            log.note(f"CMake presets file found but no preset name given; using '{DEFAULT_CMAKE_PRESET_NAME}' preset")
            preset_name = DEFAULT_CMAKE_PRESET_NAME
        elif not preset_name:
            preset_name = preset_names[0]
            log.note(escape(f"CMake presets file found but no preset name given; using first preset: '{preset_name}'"))
        elif preset_name not in preset_names:
            raise FatalError(f"No preset '{preset_name}' found in CMake presets")

        selected_preset_info = next((p_info for p_info in config_presets_info if p_info['name'] == preset_name), None)

        if selected_preset_info:
            if selected_preset_info.get('inherits'):
                log.warn(escape(f"Preset '{preset_name}' uses inheritance, which is not yet supported."))

            # Set build directory from preset
            binary_dir = selected_preset_info.get('binaryDir')
            if binary_dir and not args.build_dir:
                if not os.path.isabs(binary_dir):
                    binary_dir = os.path.join(args.project_dir, binary_dir)
                args.build_dir = binary_dir
            elif not binary_dir and not args.build_dir:
                log.warn(escape(f'preset {preset_name} does not specify the build directory ("binaryDir")'))

            # Set generator from preset if specified
            generator = selected_preset_info.get('generator', None)
            if generator and not args.generator:
                args.generator = generator

            # Without -w, idf.py passes -Wno-uninitialized to CMake 4.4 or newer, which overrides the preset.
            warnings = selected_preset_info.get('warnings')
            if isinstance(warnings, dict) and warnings.get('uninitialized') is True:
                args.cmake_warn_uninitialized = True

            # Store preset name for cmake (we still need to pass --preset to cmake)
            args.preset = preset_name

    def idf_version_callback(ctx: Context, param: str, value: str) -> None:
        if not value or ctx.resilient_parsing:
            return

        version = idf_version()

        if not version:
            raise FatalError('ESP-IDF version cannot be determined')

        print(f'ESP-IDF {version}')
        sys.exit(0)

    def list_targets_callback(ctx: Context, param: list, value: int) -> None:
        if not value or ctx.resilient_parsing:
            return

        for target in SUPPORTED_TARGETS:
            print(target)

        if ctx.params.get('preview'):
            for target in PREVIEW_TARGETS:
                print(target)

        sys.exit(0)

    def show_docs(
        action: str,
        ctx: Context,
        args: PropertyDict,
        no_browser: bool,
        language: str,
        starting_page: str,
        version: str,
        target: str,
    ) -> None:
        if language == 'cn':
            language = 'zh_CN'
        if not version:
            # '0.0-dev' here because if 'dev' in version it will transform in to 'latest'
            version_search = re.search(r'v\d+\.\d+\.?\d*(-dev|-beta\d|-rc)?', idf_version() or '0.0-dev')
            version = version_search.group() if version_search else 'latest'
            if 'dev' in version:
                version = 'latest'
        elif version[0] != 'v':
            version = 'v' + version
        target = target or get_target(args.project_dir) or 'esp32'
        link = '/'.join([URL_TO_DOC, language, version, target, starting_page or ''])
        redirect_link = False
        try:
            req = Request(link)
            webpage = urlopen(req)
            redirect_link = webpage.geturl().endswith('404.html')
        except URLError:
            print("We can't check the link's functionality because you don't have an internet connection")
        if redirect_link:
            print('Target', target, "doesn't exist for version", version)
            link = '/'.join([URL_TO_DOC, language, version, starting_page or ''])
        if not no_browser:
            print('Opening documentation in the default browser:')
            print(link)
            open_new_tab(link)
        else:
            print('Please open the documentation link in the browser:')
            print(link)
        sys.exit(0)

    def get_default_language() -> str:
        try:
            language = 'zh_CN' if locale.getdefaultlocale()[0] == 'zh_CN' else 'en'
        except ValueError:
            language = 'en'
        return language

    def help_and_exit(action: str, ctx: Context, param: list, json_option: bool, add_options: bool) -> None:
        if json_option:
            output_dict = {}
            output_dict['target'] = get_target(param.project_dir)  # type: ignore
            output_dict['actions'] = []
            actions = ctx.to_info_dict().get('command').get('commands')
            for a in actions:
                action_info = {}
                action_info['name'] = a
                action_info['description'] = actions[a].get('help')
                if add_options:
                    action_info['options'] = actions[a].get('params')
                output_dict['actions'].append(action_info)
            print(json.dumps(output_dict, sort_keys=True, indent=4))
        else:
            print(ctx.get_help())
        ctx.exit()

    root_options = {
        'global_options': [
            {
                'names': ['--version'],
                'help': 'Show IDF version and exit.',
                'is_flag': True,
                'expose_value': False,
                'callback': idf_version_callback,
            },
            {
                'names': ['--list-targets'],
                'help': 'Print list of supported targets and exit.',
                'is_flag': True,
                'expose_value': False,
                'callback': list_targets_callback,
            },
            {
                'names': ['-C', '--project-dir'],
                'scope': 'shared',
                'help': 'Project directory.',
                'type': click.Path(),
                'default': os.getcwd(),
            },
            {
                'names': ['-B', '--build-dir'],
                'help': 'Build directory.',
                'type': click.Path(),
                'default': None,
            },
            {
                'names': ['--preset'],
                'help': 'Configuration preset to use (defined in CMakePresets.json or CMakeUserPresets.json)',
                'envvar': 'IDF_PRESET',
                'default': None,
            },
            {
                'names': ['-w/-n', '--cmake-warn-uninitialized/--no-warnings'],
                'help': (
                    'Enable CMake uninitialized variable warnings for CMake files inside the project directory. '
                    "(--no-warnings is now the default, and doesn't need to be specified.)"
                ),
                'envvar': 'IDF_CMAKE_WARN_UNINITIALIZED',
                'is_flag': True,
                'default': False,
            },
            {
                'names': ['-v', '--verbose'],
                'help': 'Verbose build output.',
                'is_flag': True,
                'is_eager': True,
                'default': False,
                'callback': verbose_callback,
            },
            {
                'names': ['--preview'],
                'help': 'Enable IDF features that are still in preview.',
                'is_eager': True,
                'is_flag': True,
                'default': False,
            },
            {
                'names': ['--ccache/--no-ccache'],
                'help': 'Use ccache in build. Disabled by default.',
                'is_flag': True,
                'envvar': 'IDF_CCACHE_ENABLE',
                'default': False,
            },
            {
                'names': ['--configdep/--no-configdep'],
                'help': 'Use configdep wrapper to optimize rebuild process. Enabled by default.',
                'is_flag': True,
                'envvar': 'IDF_CONFIGDEP_ENABLE',
                'default': True,
            },
            {
                'names': ['-G', '--generator'],
                'help': 'CMake generator.',
                'type': click.Choice(GENERATORS.keys()),
            },
            {
                'names': ['-j', '--jobs'],
                'help': 'Number of parallel build jobs passed to the build tool (Ninja or Make).',
                'envvar': 'IDF_PY_BUILD_JOBS',
                'type': click.IntRange(min=1),
                'default': None,
            },
            {
                'names': ['--dry-run'],
                'help': "Only process arguments, but don't execute actions.",
                'is_flag': True,
                'hidden': True,
                'default': False,
            },
            {
                'names': ['--no-hints'],
                'help': 'Disable hints on how to resolve errors and logging.',
                'is_flag': True,
                'default': False,
            },
        ],
        'global_action_callbacks': [validate_root_options],
    }

    # 'default' is introduced instead of simply setting 'text' as the default so that we know
    # if the user explicitly specified the format or not. If the format is not specified, then
    # the legacy OUTPUT_JSON CMake variable will be taken into account.
    size_options = [
        {
            'names': ['--format', 'output_format'],
            'type': click.Choice(['default', 'text', 'csv', 'json2', 'tree', 'raw']),
            'help': 'Specify output format: text (same as "default"), csv, json2, tree or raw.',
            'default': 'default',
        },
        {
            'names': ['--diff', 'diff_map_file'],
            'help': (
                'Show the differences in comparison with another project. '
                'Argument can be map file or project directory.'
            ),
        },
        {
            'names': ['--output-file', 'output_file'],
            'help': 'Print output to the specified file instead of to the standard output',
        },
    ]

    build_actions = {
        'actions': {
            'all': {
                'aliases': ['build'],
                'callback': build_target,
                'short_help': 'Build the project.',
                'help': (
                    'Build the project. This can involve multiple steps:\n\n'
                    '1. Create the build directory if needed. '
                    "The sub-directory 'build' is used to hold build output, "
                    'although this can be changed with the -B option.\n\n'
                    '2. Run CMake as necessary to configure the project '
                    'and generate build files for the main build tool.\n\n'
                    '3. Run the main build tool (Ninja or GNU Make). '
                    'By default, the build tool is automatically detected '
                    'but it can be explicitly set by passing the -G option to idf.py.\n\n'
                ),
                'options': global_options,
                'order_dependencies': [
                    'reconfigure',
                    'menuconfig',
                    'clean',
                    'fullclean',
                ],
            },
            'menuconfig': {
                'callback': menuconfig,
                'help': 'Run "menuconfig" project configuration tool.',
                'options': global_options
                + [
                    {
                        'names': ['--style', '--color-scheme', 'style'],
                        'help': (
                            'Menuconfig color scheme.\n'
                            'The built-in styles include:\n\n'
                            '- dark (default)\n\n'
                            '- light\n\n'
                            'More styles can be found in menuconfig TUI under [p]alette - Themes.\n\n'
                            'Legacy names are still accepted, but will map to default style.'
                        ),
                        'envvar': 'MENUCONFIG_STYLE',
                        'default': '',
                    }
                ],
            },
            'confserver': {
                'callback': confserver_target,
                'help': 'Run JSON configuration server.',
                'options': global_options
                + [
                    {
                        'names': ['--buffer-size'],
                        'help': (
                            'Set the buffer size (in KB) in order to accommodate initial confserver response.'
                            'Default value and recommended minimum is 2048 (KB), but it might need to be '
                            'increased for very large projects.'
                        ),
                        'type': int,
                        'default': 2048,
                        'envvar': 'IDF_CONFSERVER_BUFFER_SIZE',
                    }
                ],
            },
            'config-report': {
                'callback': config_report_target,
                'help': 'Generate a JSON file with the project configuration report in the build directory.',
                'options': global_options,
            },
            'size': {
                'callback': size_target,
                'help': 'Print basic size information about the app.',
                'options': global_options + size_options,
            },
            'size-components': {
                'callback': size_target,
                'help': 'Print per-component size information.',
                'options': global_options + size_options,
            },
            'size-files': {
                'callback': size_target,
                'help': 'Print per-source-file size information.',
                'options': global_options + size_options,
            },
            'bootloader': {
                'callback': build_target,
                'help': 'Build only bootloader.',
                'options': global_options,
            },
            'app': {
                'callback': build_target,
                'help': 'Build only the app.',
                'order_dependencies': ['clean', 'fullclean', 'reconfigure'],
                'options': global_options,
            },
            'efuse-common-table': {
                'callback': build_target,
                'help': "Generate C-source for IDF's eFuse fields.",
                'order_dependencies': ['reconfigure'],
                'options': global_options,
            },
            'efuse-custom-table': {
                'callback': build_target,
                'help': "Generate C-source for user's eFuse fields.",
                'order_dependencies': ['reconfigure'],
                'options': global_options,
            },
            'show-efuse-table': {
                'callback': build_target,
                'help': 'Print eFuse table.',
                'order_dependencies': ['reconfigure'],
                'options': global_options,
            },
            'partition-table': {
                'callback': build_target,
                'help': 'Build only partition table.',
                'order_dependencies': ['reconfigure'],
                'options': global_options,
            },
            'build-system-targets': {
                'callback': list_build_system_targets,
                'help': 'Print list of build system targets.',
            },
            'fallback': {
                'callback': fallback_target,
                'help': 'Handle for targets not known for idf.py.',
                'hidden': True,
            },
            'docs': {
                'callback': show_docs,
                'help': 'Open web browser with documentation for ESP-IDF',
                'options': [
                    {'names': ['--no-browser', '-nb'], 'is_flag': True, 'help': "Don't open browser."},
                    {
                        'names': ['--language', '-l'],
                        'default': get_default_language(),
                        'type': click.Choice(['en', 'zh_CN', 'cn']),
                        'help': 'Documentation language. Your system language by default (en or cn)',
                    },
                    {
                        'names': ['--starting-page', '-sp'],
                        'help': 'Documentation page (get-started, api-reference etc).',
                    },
                    {'names': ['--version', '-v'], 'help': 'Version of ESP-IDF.'},
                    {
                        'names': ['--target', '-t'],
                        'type': TargetChoice(SUPPORTED_TARGETS + PREVIEW_TARGETS + ['']),
                        'help': 'Chip target.',
                    },
                ],
            },
            'save-defconfig': {
                'callback': save_defconfig,
                'help': 'Generate a sdkconfig.defaults with options different from the default ones',
                'options': global_options
                + [
                    {
                        'names': ['--add-menu-labels'],
                        'is_flag': True,
                        'help': 'Add menu labels to minimal config.',
                    }
                ],
            },
            'refresh-config': {
                'callback': refresh_config,
                'help': 'Resolve conflicts in default values of config options in the configuration',
                'options': [
                    {
                        'names': ['--policy'],
                        'help': (
                            'Policy for handling defaults in the configuration. '
                            'If no policy specified, sdkconfig default values will be used.'
                        ),
                        'type': click.Choice(['kconfig', 'interactive', 'sdkconfig']),
                        'default': 'sdkconfig',
                    },
                ],
            },
        }
    }

    clean_actions = {
        'actions': {
            'reconfigure': {
                'callback': reconfigure,
                'short_help': 'Re-run CMake.',
                'help': (
                    "Re-run CMake even if it doesn't seem to need re-running. "
                    "This isn't necessary during normal usage, "
                    'but can be useful after adding/removing files from the source tree, '
                    'or when modifying CMake cache variables. '
                    'For example, "idf.py -DNAME=\'VALUE\' reconfigure" '
                    'can be used to set variable "NAME" in CMake cache to value "VALUE".'
                ),
                'options': global_options,
                'order_dependencies': ['menuconfig', 'fullclean'],
            },
            'set-target': {
                'callback': set_target,
                'short_help': 'Set the chip target to build.',
                'help': (
                    'Set the chip target to build. This will remove the '
                    'existing sdkconfig file and corresponding CMakeCache and '
                    'create new ones according to the new target.\nFor example, '
                    '"idf.py set-target esp32" will select esp32 as the new chip '
                    'target.'
                ),
                'arguments': [
                    {
                        'names': ['idf-target'],
                        'nargs': 1,
                        'type': TargetChoice(SUPPORTED_TARGETS + PREVIEW_TARGETS),
                    },
                ],
                'dependencies': ['fullclean'],
            },
            'clean': {
                'callback': clean,
                'short_help': 'Delete build output files from the build directory.',
                'help': (
                    'Delete build output files from the build directory, '
                    "forcing a 'full rebuild' the next time "
                    "the project is built. Cleaning doesn't delete "
                    'CMake configuration output and some other files'
                ),
                'order_dependencies': ['fullclean'],
            },
            'fullclean': {
                'callback': fullclean,
                'short_help': 'Delete the entire build directory contents.',
                'help': (
                    'Delete the entire build directory contents. '
                    'This includes all CMake configuration output.'
                    'The next time the project is built, '
                    'CMake will configure it from scratch. '
                    'Note that this option recursively deletes all files '
                    'in the build directory, so use with care.'
                    'Project configuration is not deleted.'
                ),
            },
            'python-clean': {
                'callback': python_clean,
                'short_help': 'Delete generated Python byte code from the IDF directory',
                'help': (
                    'Delete generated Python byte code from the IDF directory '
                    'which may cause issues when switching between IDF and Python versions. '
                    'It is advised to run this target after switching versions.'
                ),
            },
        }
    }

    help_action = {
        'actions': {
            'help': {
                'callback': help_and_exit,
                'help': 'Show help message and exit.',
                'hidden': True,
                'options': [
                    {
                        'names': ['--json', 'json_option'],
                        'is_flag': True,
                        'help': 'Print out actions in machine-readable format for selected target.',
                    },
                    {
                        'names': ['--add-options'],
                        'is_flag': True,
                        'help': 'Add options about actions to machine-readable format.',
                    },
                ],
            }
        }
    }

    return merge_action_lists(root_options, build_actions, clean_actions, help_action)
