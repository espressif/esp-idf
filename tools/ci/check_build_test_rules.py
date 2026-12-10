#!/usr/bin/env python
# SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import argparse
import os
import re
import subprocess
import sys
import tomllib
from collections import defaultdict
from pathlib import Path

from idf_build_apps import App
from idf_build_apps import find_apps
from idf_build_apps.constants import SUPPORTED_TARGETS
from idf_build_apps.manifest.manifest import Manifest
from idf_build_apps.manifest.manifest import SwitchClause
from idf_ci_utils import IDF_PATH
from idf_ci_utils import idf_relpath
from rich.console import Console
from rich.table import Table

# | Supported Target | ... |
# | ---------------- | --- |
SUPPORTED_TARGETS_TABLE_REGEX = re.compile(r'^\|\s*Supported Targets.+$\n^\|(?:\s*|-).+$\n?', re.MULTILINE)

# same as idf-ci default `component_mapping_regexes`
COMPONENT_MAPPING_REGEX = re.compile(r'/(?:common_)?components/(.+?)/')

USUAL_TO_FORMAL = {
    'esp32': 'ESP32',
    'esp32s2': 'ESP32-S2',
    'esp32s3': 'ESP32-S3',
    'esp32c3': 'ESP32-C3',
    'esp32c2': 'ESP32-C2',
    'esp32c6': 'ESP32-C6',
    'esp32c5': 'ESP32-C5',
    'esp32h2': 'ESP32-H2',
    'esp32p4': 'ESP32-P4',
    'esp32c61': 'ESP32-C61',
    'esp32h21': 'ESP32-H21',
    'esp32h4': 'ESP32-H4',
    'esp32s31': 'ESP32-S31',
    'linux': 'Linux',
}

FORMAL_TO_USUAL = {v: k for k, v in USUAL_TO_FORMAL.items()}

# Targets under bringup: suppress check-test-scripts warnings for these.
# Reset to [] once bringup is complete.
BYPASS_CHECK_TEST_TARGETS: list[str] = []


def print_diff_table(
    list1: list[str], list2: list[str], title1: str, title2: str, excluded: list[str] | None = None
) -> None:
    left_set = set(list1)
    right_set = set(list2)

    if left_set == right_set:
        return

    all_items = sorted(left_set.union(right_set))
    left_column = []
    right_column = []

    for item in all_items:
        if item in left_set and item not in right_set:
            if excluded and item in excluded:
                left_column.append(f'[red]{item}[/red] (excluded)')
            else:
                left_column.append(f'[red]{item}[/red]')
            right_column.append('')
        elif item in right_set and item not in left_set:
            if excluded and item in excluded:
                right_column.append(f'[green]{item}[/green] (excluded)')
            else:
                right_column.append(f'[green]{item}[/green]')
            left_column.append('')
        else:
            left_column.append(item)
            right_column.append(item)

    table = Table(show_header=True, header_style='bold magenta')
    table.add_column(title1.strip(), justify='left')
    table.add_column(title2.strip(), justify='left')

    for l_col, r_col in zip(left_column, right_column):
        table.add_row(l_col, r_col)

    console = Console()
    console.print(table)


def get_readme_path(app_dir: str) -> str | None:
    readme_path = os.path.join(app_dir, 'README.md')

    if not os.path.isfile(readme_path):
        readme_path = os.path.join(app_dir, '..', 'README.md')

        if not os.path.isfile(readme_path):
            readme_path = None  # type: ignore

    return readme_path


def generate_new_support_table(targets: list[str]) -> str:
    # extra space here
    table_headers = [f'{USUAL_TO_FORMAL[target]}' for target in targets]
    table_headers = ['Supported Targets'] + table_headers

    res = '| ' + ' | '.join(table_headers) + ' |\n'
    res += '| ' + ' | '.join(['-' * len(item) for item in table_headers]) + ' |'

    return res


def parse_existing_table(app_dir: str) -> tuple[str | None, list[str]]:
    readme_path = get_readme_path(app_dir)
    if not readme_path:
        return None, SUPPORTED_TARGETS

    with open(readme_path, encoding='utf8') as _fr:
        readme_str = _fr.read()

    support_string = SUPPORTED_TARGETS_TABLE_REGEX.findall(readme_str)
    if not support_string:
        return None, SUPPORTED_TARGETS

    # old style
    parts = [part.strip() for part in support_string[0].split('\n', 1)[0].split('|') if part.strip()]
    return support_string[0].strip(), [FORMAL_TO_USUAL[part] for part in parts[1:] if part in FORMAL_TO_USUAL]


def get_grouped_apps(
    paths: list[str],
    exclude_dirs: list[str] | None = None,
) -> dict[str, list[App]]:
    apps = sorted(
        find_apps(
            paths,
            'all',
            exclude_list=exclude_dirs or [],
        )
    )

    grouped_apps: dict[str, list[App]] = defaultdict(list)
    for app in apps:
        grouped_apps[app.app_dir].append(app)

    return grouped_apps


def check_readme(
    paths: list[str],
    exclude_dirs: list[str] | None = None,
) -> None:
    grouped_apps = get_grouped_apps(paths, exclude_dirs)
    exit_code = 0

    for app_dir, apps in grouped_apps.items():
        old_table, old_targets = parse_existing_table(app_dir)
        manifest_targets = sorted(
            {
                target
                for app in apps
                for target in (
                    App.MANIFEST.enable_build_targets(app_dir)
                    + App.MANIFEST.enable_build_targets(app_dir, config_name=app.config_name)
                )
            }
        )

        if sorted(manifest_targets) != sorted(old_targets):
            print(f'Build target MISMATCH!!!: {app_dir}')
            print_diff_table(manifest_targets, old_targets, 'Manifest', 'README')
            print(f'Corresponding manifest file: {App.MANIFEST.most_suitable_rule(app_dir).by_manifest_file}')
            exit_code = 1

        readme_path = get_readme_path(app_dir)
        new_table = generate_new_support_table(manifest_targets)
        # no readme, create a new file
        if not readme_path:
            with open(os.path.join(app_dir, 'README.md'), 'w') as fw:
                fw.write(new_table + '\n')
            print(f'Auto-fixing: Added new README: {os.path.join(app_dir, "README.md")}')
            exit_code = 1
        # has old table, but different string
        elif old_table and old_table != new_table:
            with open(readme_path) as fr:
                readme_str = fr.read()

            with open(readme_path, 'w') as fw:
                fw.write(readme_str.replace(old_table, new_table))
            print(f'Auto-fixing: Updated README: {readme_path}')
            exit_code = 1
        # does not have old table
        elif not old_table:
            with open(readme_path) as fr:
                readme_str = fr.read()

            with open(readme_path, 'w') as fw:
                fw.write(new_table + '\n\n' + readme_str)  # extra new line
            print(f'Auto-fixing: Modified README: {readme_path}')
            exit_code = 1

    if exit_code != 0:
        print('')  # extra new line for readability
        print('Related documentation:')
        print(
            '\t- https://docs.espressif.com/projects/idf-build-apps/en/latest/references/manifest.html#enable-disable-rules'
        )
    sys.exit(exit_code)


def get_grouped_cases(paths: list[str]) -> dict[str, dict[str, set[str]]]:
    """
    return something like this:
    {
         app_dir: {
             'script_paths': {'path/to/script1', 'path/to/script2'},
             'targets': {'esp32', 'esp32s2', 'esp32s3', 'esp32c3', 'esp32c2', 'linux'},
         }
    }
    """
    from idf_ci import get_pytest_cases

    pytest_cases = get_pytest_cases(
        paths=paths,
        marker_expr=None,  # don't filter host_test
    )

    grouped_cases = {}
    for case in pytest_cases:
        # disabled cases are kept by `--collect-only`, but never run
        if case.is_disabled:
            continue

        for pytest_app in case.apps:
            app_dir = idf_relpath(pytest_app.path)
            if app_dir not in grouped_cases:
                grouped_cases[app_dir] = {
                    'script_paths': {case.path},
                    'targets': {pytest_app.target},
                }
            else:
                grouped_cases[app_dir]['script_paths'].add(case.path)
                grouped_cases[app_dir]['targets'].add(pytest_app.target)

    return grouped_cases


def check_test_scripts(
    paths: list[str],
    exclude_dirs: list[str] | None = None,
    *,
    bypass_targets: list[str] | None = None,
) -> None:
    # takes long time, run only in CI
    grouped_apps = get_grouped_apps(paths, exclude_dirs)
    grouped_cases = get_grouped_cases(paths)
    exit_code = 0

    for app_dir, apps in grouped_apps.items():
        if app_dir not in grouped_cases:
            continue

        # targets the manifest allows this app to be built for
        build_targets = {
            target
            for app in apps
            for target in (
                App.MANIFEST.enable_build_targets(app_dir)
                + App.MANIFEST.enable_build_targets(app_dir, config_name=app.config_name)
            )
        }

        # targets that have a pytest case defined
        defined_targets = set(grouped_cases[app_dir]['targets'])

        missing_builds = defined_targets - build_targets - set(bypass_targets or [])
        if not missing_builds:
            continue

        print(f'Test case without a build!!!: {app_dir}')
        print_diff_table(sorted(build_targets), sorted(defined_targets), 'Manifest', 'Test Scripts', bypass_targets)
        print(
            f'Target(s) {sorted(missing_builds)} have test cases defined for {app_dir}, '
            f'but the manifest does NOT build the app for them, so those tests can never run! '
            f'Either enable the target in the manifest, or drop it from the test.'
        )
        print(f'Corresponding manifest file: {App.MANIFEST.most_suitable_rule(app_dir).by_manifest_file}')
        print('Corresponding test scripts:')
        for script_path in grouped_cases[app_dir]['script_paths']:
            print('  - ' + script_path)
        exit_code = 1

    if exit_code != 0:
        print('')  # extra new line for readability
        print('Related documentation:')
        print(
            '\t- https://docs.espressif.com/projects/idf-build-apps/en/latest/references/manifest.html#enable-disable-rules'
        )
        print(
            '\t- https://docs.espressif.com/projects/esp-idf/en/latest/esp32/contribute/esp-idf-tests-with-pytest.html'
        )

    sys.exit(exit_code)


def get_mappable_components() -> set[str]:
    """
    Component names that idf-ci can derive from a modified file path, mirroring its default
    `component_mapping_regexes` and `component_mapping_exclude_regexes`.
    """
    output = subprocess.check_output(['git', 'ls-files'], cwd=IDF_PATH, text=True)
    components = set()
    for file in output.splitlines():
        file = '/' + file
        if '/test_apps/' in file:
            continue
        match = COMPONENT_MAPPING_REGEX.search(file)
        if match:
            components.add(match.group(1))

    return components


def check_depends_components() -> None:
    """
    A `depends_components` entry that no modified file can map to never triggers the app, and the
    app silently loses coverage. Typical causes are typos and renamed/split components.
    """
    known_components = get_mappable_components()
    with open(os.path.join(IDF_PATH, '.idf_build_apps.toml'), 'rb') as f:
        common_components = tomllib.load(f)['common_components']
    manifest_files = subprocess.check_output(
        ['git', 'ls-files', '*.build-test-rules.yml'], cwd=IDF_PATH, text=True
    ).splitlines()

    exit_code = 0
    for component in sorted(set(common_components) - known_components):
        print(f'.idf_build_apps.toml: unknown component "{component}" in common_components')
        exit_code = 1

    for manifest_file in sorted(manifest_files):
        manifest = Manifest.from_file(
            os.path.join(IDF_PATH, manifest_file), root_path=IDF_PATH, common_components=common_components
        )
        # rules often share an anchor, so report each unknown component once per manifest file
        unknown: dict[str, list[str]] = defaultdict(list)
        for rule in manifest.rules:
            depends_components = rule.depends_components
            if isinstance(depends_components, SwitchClause):
                depends_components = [
                    c for content in depends_components.contents for c in content
                ] + depends_components.default_clause

            for component in set(depends_components) - known_components:
                unknown[component].append(idf_relpath(rule.folder))

        for component, folders in sorted(unknown.items()):
            print(f'{manifest_file}: unknown component "{component}", used by: {", ".join(sorted(folders))}')
            exit_code = 1

    if exit_code != 0:
        print('')
        print('"depends_components" entries must match a component directory in this repository.')
        print('Managed components and misspelled names never match a modified file, so they never trigger the app.')

    sys.exit(exit_code)


if __name__ == '__main__':
    if 'CI_JOB_ID' not in os.environ:
        os.environ['CI_JOB_ID'] = 'fake'  # this is a CI script

    parser = argparse.ArgumentParser(description='ESP-IDF apps build/test checker')
    action = parser.add_subparsers(dest='action')

    readme_parser = action.add_parser('check-readmes')
    readme_parser.add_argument('paths', nargs='+', help='check under paths')

    test_parser = action.add_parser('check-test-scripts')
    test_parser.add_argument('paths', nargs='+', help='check under paths')

    action.add_parser('check-depends-components')
    arg = parser.parse_args()

    if arg.action == 'check-depends-components':
        check_depends_components()

    check_dirs = set()

    # check if *_caps.h files changed
    check_all = False
    soc_caps_header_files = list((Path(IDF_PATH) / 'components' / 'soc').glob('**/*_caps.h'))
    for p in arg.paths:
        if Path(p).resolve() in soc_caps_header_files:
            check_all = True
            break

        if os.path.isfile(p):
            check_dirs.add(os.path.dirname(p))
        else:
            check_dirs.add(p)

    if 'tools/idf_py_actions/constants.py' in arg.paths or 'tools/ci/check_build_test_rules.py' in arg.paths:
        check_all = True

    if check_all:
        check_dirs = {IDF_PATH}

    _exclude_dirs = [
        os.path.join(IDF_PATH, 'tools', 'test_build_system'),
        os.path.join(IDF_PATH, 'tools', 'templates', 'sample_project'),
        os.path.join(IDF_PATH, 'tools', 'templates', 'sample_project_cpp'),
        os.path.join(IDF_PATH, 'tools', 'cmakev2', 'test'),
    ]

    os.environ.update(
        {
            'IDF_PATH': IDF_PATH,
            'INCLUDE_NIGHTLY_RUN': '1',
            'NIGHTLY_RUN': '1',
        }
    )

    if arg.action == 'check-readmes':
        check_readme(
            list(check_dirs),
            _exclude_dirs,
        )
    elif arg.action == 'check-test-scripts':
        check_test_scripts(
            list(check_dirs),
            _exclude_dirs,
            bypass_targets=BYPASS_CHECK_TEST_TARGETS,
        )
