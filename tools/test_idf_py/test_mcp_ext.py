# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0

"""Tests for idf_py_actions/mcp_ext.py.

Most tests mock external imports and subprocess calls. The protocol test uses
the installed confserver, when available, without configuring an IDF project.
"""

import importlib
import importlib.util
import json
import locale
import os
import subprocess
import sys
import tempfile
import types
from collections.abc import Callable
from pathlib import Path
from typing import Any
from unittest import mock

import pytest

# ---------------------------------------------------------------------------
# Helpers for creating fake project directories
# ---------------------------------------------------------------------------

IDF_CMAKE_LINE = r'include($ENV{IDF_PATH}/tools/cmake/project.cmake)'


def _make_valid_project(path: Path) -> Path:
    """Write a minimal valid ESP-IDF CMakeLists.txt into *path*."""
    path.mkdir(parents=True, exist_ok=True)
    (path / 'CMakeLists.txt').write_text(
        f'cmake_minimum_required(VERSION 3.22)\n{IDF_CMAKE_LINE}\nproject(hello_world)\n',
        encoding='utf-8',
    )
    return path


def _make_invalid_project(path: Path) -> Path:
    """Write a CMakeLists.txt that does NOT include the IDF line."""
    path.mkdir(parents=True, exist_ok=True)
    (path / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.22)\nproject(plain_cmake)\n',
        encoding='utf-8',
    )
    return path


# ---------------------------------------------------------------------------
# Fixture: stub out all non-stdlib imports so the module can be loaded
# without an IDF installation.
# ---------------------------------------------------------------------------


class _MockMCPServer:
    """Captures tool/resource registrations so tests can invoke them."""

    def __init__(self, name: str) -> None:
        self.name = name
        self.tools: dict[str, Callable[..., Any]] = {}
        self.resources: dict[str, Callable[..., Any]] = {}

    def tool(self, **kwargs: Any) -> Callable[[Callable[..., Any]], Callable[..., Any]]:
        def decorator(fn: Callable[..., Any]) -> Callable[..., Any]:
            self.tools[fn.__name__] = fn
            return fn

        return decorator

    def resource(self, uri: str) -> Callable[[Callable[..., Any]], Callable[..., Any]]:
        def decorator(fn: Callable[..., Any]) -> Callable[..., Any]:
            self.resources[uri] = fn
            return fn

        return decorator

    def run(self) -> None:
        pass  # don't block in tests


@pytest.fixture()
def mcp_ext(monkeypatch: pytest.MonkeyPatch, tmp_path: Path) -> tuple[types.ModuleType, _MockMCPServer]:
    """
    Import (or reimport) mcp_ext with all external dependencies mocked.
    Returns the module object plus a _MockMCPServer instance that was used so
    that tests can inspect registered tools/resources.
    """
    # Build a fresh _MockMCPServer for this test
    mock_mcp_instance = _MockMCPServer('ESP-IDF')

    # Stub rich_click
    rich_click = types.ModuleType('rich_click')
    rich_click.Context = object  # type: ignore[attr-defined]

    # Stub idf_py_actions hierarchy
    idf_py_actions_pkg = types.ModuleType('idf_py_actions')
    errors_mod = types.ModuleType('idf_py_actions.errors')

    class FatalError(Exception):
        pass

    errors_mod.FatalError = FatalError  # type: ignore[attr-defined]

    tools_mod = types.ModuleType('idf_py_actions.tools')
    tools_mod.PropertyDict = dict  # type: ignore[attr-defined]
    tools_mod.get_target = mock.Mock(return_value='esp32')  # type: ignore[attr-defined]
    tools_mod.idf_version = mock.Mock(return_value='5.4.0')  # type: ignore[attr-defined]
    tools_mod.get_sdkconfig_value = mock.Mock(return_value=None)  # type: ignore[attr-defined]

    idf_py_actions_pkg.errors = errors_mod  # type: ignore[attr-defined]
    idf_py_actions_pkg.tools = tools_mod  # type: ignore[attr-defined]

    # Stub mcp.server — MCPServer constructor returns our mock (mcp >= 2.0 path)
    mcp_pkg = types.ModuleType('mcp')
    mcp_server_pkg = types.ModuleType('mcp.server')
    mcp_server_pkg.MCPServer = lambda name: mock_mcp_instance  # type: ignore[attr-defined]

    # Stub monitor exit codes (same values as esp_idf_monitor.base.constants).
    esp_idf_monitor_pkg = types.ModuleType('esp_idf_monitor')
    esp_idf_monitor_base = types.ModuleType('esp_idf_monitor.base')
    esp_idf_monitor_constants = types.ModuleType('esp_idf_monitor.base.constants')
    esp_idf_monitor_constants.EXIT_EXPECT_TIMEOUT = 110  # type: ignore[attr-defined]
    esp_idf_monitor_constants.EXIT_SCRIPT_ERROR = 2  # type: ignore[attr-defined]

    stubs = {
        'rich_click': rich_click,
        'idf_py_actions': idf_py_actions_pkg,
        'idf_py_actions.errors': errors_mod,
        'idf_py_actions.tools': tools_mod,
        'mcp': mcp_pkg,
        'mcp.server': mcp_server_pkg,
        'esp_idf_monitor': esp_idf_monitor_pkg,
        'esp_idf_monitor.base': esp_idf_monitor_base,
        'esp_idf_monitor.base.constants': esp_idf_monitor_constants,
    }
    for name, stub_mod in stubs.items():
        monkeypatch.setitem(sys.modules, name, stub_mod)

    # Load mcp_ext directly from its file so that the stub 'idf_py_actions'
    # package (which is not a real package) doesn't prevent import.
    mcp_ext_path = Path(__file__).parent.parent / 'idf_py_actions' / 'mcp_ext.py'
    spec = importlib.util.spec_from_file_location('idf_py_actions.mcp_ext', mcp_ext_path)
    mod = importlib.util.module_from_spec(spec)  # type: ignore[arg-type]
    # Register under both names so cross-references inside the module work
    monkeypatch.setitem(sys.modules, 'idf_py_actions.mcp_ext', mod)
    spec.loader.exec_module(mod)  # type: ignore[union-attr]

    return mod, mock_mcp_instance


# ---------------------------------------------------------------------------
# Helper: call start_mcp_server and return registered tools/resources
# ---------------------------------------------------------------------------


def _start_server(
    mcp_ext_module: tuple[types.ModuleType, _MockMCPServer],
    mock_mcp_instance: _MockMCPServer,
    project_path: str,
) -> tuple[dict[str, Callable[..., Any]], dict[str, Callable[..., Any]]]:
    """
    Call action_extensions / start_mcp_server with *project_path* so that
    tools and resources are registered on *mock_mcp_instance*.
    """
    mod, _ = mcp_ext_module
    ext = mod.action_extensions({}, project_path)
    callback = ext['actions']['mcp-server']['callback']
    # ctx and args are only used inside resources, so simple stubs are enough.
    fake_args = {'build_dir': os.path.join(project_path, 'build')}
    callback('mcp-server', ctx=None, args=fake_args)
    return mock_mcp_instance.tools, mock_mcp_instance.resources


# ---------------------------------------------------------------------------
# Tests: _is_valid_project_dir
# ---------------------------------------------------------------------------


class TestIsValidProjectDir:
    def test_valid_project(self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        proj = _make_valid_project(tmp_path / 'my_proj')
        assert mod._is_valid_project_dir(str(proj)) is True

    def test_missing_directory(self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        assert mod._is_valid_project_dir(str(tmp_path / 'nonexistent')) is False

    def test_directory_without_cmakelists(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        d = tmp_path / 'no_cmake'
        d.mkdir()
        assert mod._is_valid_project_dir(str(d)) is False

    def test_cmakelists_without_idf_line(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        proj = _make_invalid_project(tmp_path / 'plain')
        assert mod._is_valid_project_dir(str(proj)) is False

    def test_cmakelists_with_spaces_in_include(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        path = tmp_path / 'spaced'
        path.mkdir()
        (path / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.22)\n'
            'include( $ENV{IDF_PATH}/tools/cmake/project.cmake )\n'
            'project(hello_world)\n',
            encoding='utf-8',
        )
        assert mod._is_valid_project_dir(str(path)) is True

    def test_commented_out_include_is_rejected(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        path = tmp_path / 'commented'
        path.mkdir()
        (path / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.22)\n'
            '# include($ENV{IDF_PATH}/tools/cmake/project.cmake)\n'
            'project(hello_world)\n',
            encoding='utf-8',
        )
        assert mod._is_valid_project_dir(str(path)) is False

    def test_empty_string(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        assert mod._is_valid_project_dir('') is False


# ---------------------------------------------------------------------------
# Tests: resolve_default_project_dir
# ---------------------------------------------------------------------------


class TestResolveDefaultProjectDir:
    def test_env_var_takes_priority_over_default(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, _ = mcp_ext
        env_proj = _make_valid_project(tmp_path / 'env_proj')
        default = _make_valid_project(tmp_path / 'default')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', str(env_proj))
        result = mod.resolve_default_project_dir(str(default))
        assert result == str(env_proj)

    def test_default_used_when_env_not_set(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, _ = mcp_ext
        default = _make_valid_project(tmp_path / 'default')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        result = mod.resolve_default_project_dir(str(default))
        assert result == str(default)

    def test_returns_none_when_nothing_valid(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, _ = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        result = mod.resolve_default_project_dir(str(invalid))
        assert result is None


# ---------------------------------------------------------------------------
# Tests: tools
# ---------------------------------------------------------------------------


class TestBuildProject:
    def test_returns_error_when_no_valid_dir(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        tools, _ = _start_server(mcp_ext, mock_mcp, str(invalid))
        result = tools['build_project'](project_dir=None)
        assert 'No valid ESP-IDF project directory found' in result

    def test_explicit_invalid_dir_returns_error_not_fallback(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        bad = _make_invalid_project(tmp_path / 'bad')
        good_env = _make_valid_project(tmp_path / 'good_env')
        # Even though IDF_MCP_WORKSPACE_FOLDER is a valid project, passing an
        # explicit but invalid project_dir must return an error, not silently
        # fall through to the env var project.
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', str(good_env))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(bad))
        result = tools['build_project'](project_dir=str(bad))
        assert str(bad) in result
        assert 'not a valid' in result

    def test_explicit_dir_builds_in_correct_location(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(invalid))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stderr='')
            result = tools['build_project'](project_dir=str(proj))

        assert result == 'Successfully built project'
        call_args = mock_run.call_args
        cmd = call_args[0][0]
        assert '-C' in cmd
        assert str(proj) in cmd
        assert cmd[cmd.index('-C') + 1] == str(proj)
        # cwd is intentionally not passed — -C is authoritative for idf.py
        assert call_args[1].get('cwd') is None

    def test_build_failure_returns_error(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=1, stderr='cmake error')
            result = tools['build_project']()

        assert 'Build failed' in result
        assert 'cmake error' in result


class TestSetTarget:
    def test_returns_error_when_no_valid_dir(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        tools, _ = _start_server(mcp_ext, mock_mcp, str(invalid))
        result = tools['set_target']('esp32c6')
        assert 'No valid ESP-IDF project directory found' in result

    def test_explicit_dir_sets_target(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stderr='')
            result = tools['set_target']('esp32s3', project_dir=str(proj))

        assert result == 'Target set to: esp32s3'
        cmd = mock_run.call_args[0][0]
        assert 'set-target' in cmd
        assert 'esp32s3' in cmd
        assert '-C' in cmd
        assert cmd[cmd.index('-C') + 1] == str(proj)


class TestFlashProject:
    def test_returns_error_when_no_valid_dir(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        tools, _ = _start_server(mcp_ext, mock_mcp, str(invalid))
        result = tools['flash_project']()
        assert 'No valid ESP-IDF project directory found' in result

    def test_port_and_dir_forwarded(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stderr='')
            result = tools['flash_project'](port='/dev/ttyUSB0', project_dir=str(proj))

        assert 'Successfully flashed' in result
        assert '/dev/ttyUSB0' in result
        cmd = mock_run.call_args[0][0]
        assert '-p' in cmd
        assert '/dev/ttyUSB0' in cmd
        assert '-C' in cmd
        assert cmd[cmd.index('-C') + 1] == str(proj)


class TestCreateProject:
    def test_creates_project_with_explicit_path(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        # Start from a non-project directory — that is the whole point of this tool
        tools, _ = _start_server(mcp_ext, mock_mcp, str(tmp_path))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
            result = tools['create_project']('my_app', path=str(tmp_path))

        assert 'my_app' in result
        assert str(tmp_path) in result
        cmd = mock_run.call_args[0][0]
        assert 'create-project' in cmd
        assert 'my_app' in cmd
        assert '-C' in cmd
        assert cmd[cmd.index('-C') + 1] == str(tmp_path)

    def test_uses_project_path_when_no_path_given(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(tmp_path))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
            tools['create_project']('my_app')

        cmd = mock_run.call_args[0][0]
        assert cmd[cmd.index('-C') + 1] == str(tmp_path)

    def test_returns_error_when_parent_dir_missing(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        tools, _ = _start_server(mcp_ext, mock_mcp, str(tmp_path))

        result = tools['create_project']('my_app', path=str(tmp_path / 'nonexistent'))
        assert 'does not exist' in result

    def test_returns_error_on_idf_failure(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(tmp_path))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=3, stdout='', stderr='directory not empty')
            result = tools['create_project']('my_app', path=str(tmp_path))

        assert 'Failed to create project' in result
        assert 'directory not empty' in result


class TestCleanProject:
    def test_returns_error_when_no_valid_dir(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        tools, _ = _start_server(mcp_ext, mock_mcp, str(invalid))
        result = tools['clean_project']()
        assert 'No valid ESP-IDF project directory found' in result

    def test_explicit_dir_cleans(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stderr='')
            result = tools['clean_project'](project_dir=str(proj))

        assert result == 'Project cleaned successfully'
        cmd = mock_run.call_args[0][0]
        assert 'clean' in cmd
        assert '-C' in cmd
        assert cmd[cmd.index('-C') + 1] == str(proj)


# ---------------------------------------------------------------------------
# Tests: what a failed idf.py call returns
# ---------------------------------------------------------------------------

# Shapes taken from real idf.py runs. Ninja prints a failed step as
# 'FAILED: <outputs>', the command line, then the command's own output.
_COMPILE_COMMAND = 'xtensa-esp32-elf-gcc ' + '-I/opt/esp-idf/components/some/include ' * 150 + '-c main.c'
_COMPILE_ERROR = 'main.c:1:10: fatal error: esp_wifi.h: No such file or directory'
_FAILED_COMPILE_STEP = (
    '[356/376] Building C object esp-idf/main/CMakeFiles/__idf_main.dir/main.c.obj\n'
    'FAILED: esp-idf/main/CMakeFiles/__idf_main.dir/main.c.obj \n'
    f'{_COMPILE_COMMAND}\n'
    f'{_COMPILE_ERROR}\n'
    '    1 | #include "esp_wifi.h"\n'
    '      |          ^~~~~~~~~~~~\n'
    'compilation terminated.\n'
)
_HINT = (
    'HINT: Compilation failed because main.c (in "main" component) includes esp_wifi.h, '
    'provided by esp_wifi component(s).\n'
    'To fix this, add esp_wifi to PRIV_REQUIRES list of idf_component_register call.\n'
)
_MISSING_COMPONENT_HINT = (
    "HINT: The component 'no_such_component' could not be found. This could be because: component name was "
    'misspelled, the component was not added to the build, the component has been moved to the IDF component '
    'manager, the component has been removed and refactored into some other component or the component may not '
    'be supported by the selected target.\n'
    "Please look out for component in 'https://components.espressif.com' and add using 'idf.py add-dependency' "
    'command.\n'
    'Refer to the migration guide for more details about moved components.\n'
    'Refer to the build-system guide for more details about how components are found and included in the build.\n'
)
_NINJA_ERROR = 'ERROR: ninja failed with exit code 1'
_NINJA_STDERR = (
    f'{_NINJA_ERROR}, output of the command is in the '
    '/proj/build/log/idf_py_stderr_output_42 and /proj/build/log/idf_py_stdout_output_42'
)
_CMAKE_FATAL_STDERR = (
    'cmake failed with exit code 1, output of the command is in the '
    '/proj/build/log/idf_py_stderr_output_42 and /proj/build/log/idf_py_stdout_output_42'
)
_LOG_FILES_NOTE = (
    'If the output above does not explain the failure, the full idf.py output is in '
    '/proj/build/log/idf_py_stdout_output_42 and /proj/build/log/idf_py_stderr_output_42.'
)
# GCC notes each macro level an error passes through, from the definition out to the call.
_MACRO_ERROR_STEP = (
    'FAILED: main.c.obj\n'
    'gcc -c main.c\n'
    "main.c:26:37: error: 's' undeclared (first use in this function)\n"
    '   26 |     ESP_LOGI(TAG, "%d", s);\n'
    '      |                         ^\n'
    "esp_log.h:221:167: note: in definition of macro 'ESP_LOG_LEVEL'\n"
    '  221 |         if (level==ESP_LOG_ERROR) { esp_log(tag, format, ##__VA_ARGS__); }\n'
    '      |                                                          ^~~~~~~~~~~\n'
    "esp_log.h:128:41: note: in expansion of macro 'ESP_LOG_LEVEL_LOCAL'\n"
    '  128 | #define ESP_LOGI(tag, format, ...) ESP_LOG_LEVEL_LOCAL(ESP_LOG_INFO, tag, format)\n'
    '      |                                    ^~~~~~~~~~~~~~~~~~~\n'
    "main.c:26:5: note: in expansion of macro 'ESP_LOGI'\n"
    '   26 |     ESP_LOGI(TAG, "%d", s);\n'
    '      |     ^~~~~~~~\n'
)
# Likewise for each template level, each line carrying a full template signature.
_TEMPLATE_ERROR_STEP = (
    'FAILED: cpp_part.cpp.obj\n'
    'g++ -c cpp_part.cpp\n'
    "stl_function.h: In instantiation of 'bool std::less<_Tp>::operator()(const _Tp&, const _Tp&) [with _Tp = Item]':\n"
    "stl_tree.h:1406:33:   required from 'bool std::_Rb_tree<_Key, _Val>::_M_key_compare(const _Key&, const _Key&)'\n"
    ' 1406 |           return _M_impl._M_key_compare(__k1, __k2);\n'
    '      |                  ~~~~~~~~~~~~~~~~~~~~~~^~~~~~~~~~~~\n'
    "stl_set.h:546:25:   required from 'std::pair<iterator, bool> std::set<_Key>::insert(value_type&&)'\n"
    '  546 |           _M_t._M_insert_unique(std::move(__x));\n'
    '      |           ~~~~~~~~~~~~~~~~~~~~~^~~~~~~~~~~~~~~~\n'
    'cpp_part.cpp:17:13:   required from here\n'
    '   17 |     s.insert(Item{1});\n'
    '      |     ~~~~~~~~^~~~~~~~~\n'
    "stl_function.h:408:20: error: no match for 'operator<' (operand types are 'const Item' and 'const Item')\n"
    '  408 |       { return __x < __y; }\n'
    '      |                ~~~~^~~~~\n'
)


def _failed_run(stdout: str, stderr: str = _NINJA_STDERR) -> subprocess.CompletedProcess[str]:
    return subprocess.CompletedProcess(args=[], returncode=2, stdout=stdout, stderr=stderr)


# The tools that run idf.py, their arguments, and how their result starts when idf.py fails.
_TOOLS_RUNNING_IDF_PY = pytest.mark.parametrize(
    'tool, kwargs, prefix',
    [
        ('build_project', {}, 'Build failed:'),
        ('set_target', {'target': 'esp32s3'}, 'Failed to set target:'),
        ('set_config_options', {'options': {'FREERTOS_HZ': 250}}, 'Failed to set config options:'),
        ('flash_project', {}, 'Flash failed:'),
        ('clean_project', {}, 'Clean failed:'),
        ('create_project', {'name': 'my_app'}, 'Failed to create project "my_app":'),
    ],
    ids=['build', 'set_target', 'set_config_options', 'flash', 'clean', 'create_project'],
)


class TestIdfPyFailureOutput:
    def test_failed_step_is_found_behind_later_build_output(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # On a clean build the bootloader keeps building after the app fails,
        # so the error ends up tens of KB before the end of stdout.
        mod, _ = mcp_ext
        later = ''.join(f'[{n}/400] Building C object bootloader/file_{n}.c.obj\n' for n in range(357, 400))
        stdout = '[1/376] Generating project_elf_src_esp32.c\n' + _FAILED_COMPILE_STEP + later * 20
        stdout += 'ninja: build stopped: subcommand failed.\n'

        result = mod.idf_py_failure_output(_failed_run(stdout))

        assert _COMPILE_ERROR in result
        assert 'FAILED: esp-idf/main/CMakeFiles/__idf_main.dir/main.c.obj' in result
        assert 'bootloader/file_' not in result
        assert 'ninja: build stopped' not in result

    def test_command_line_of_failed_step_is_dropped(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        result = mod.idf_py_failure_output(_failed_run(_FAILED_COMPILE_STEP))

        assert _COMPILE_ERROR in result
        assert '-I/opt/esp-idf/components/some/include' not in result

    def test_first_errors_are_kept_when_failed_step_exceeds_limit(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # The first error is usually the root cause; later ones follow from it.
        mod, _ = mcp_ext
        cascade = ''.join(f'main.c:{n}:5: error: follow-up error number {n}\n' for n in range(2, 400))
        stdout = 'FAILED: main.c.obj\ngcc -c main.c\nmain.c:1:5: error: the root cause\n' + cascade

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr=''))

        assert 'main.c:1:5: error: the root cause' in result
        assert 'follow-up error number 399' not in result
        assert len(result) < len(stdout) // 4
        kept = result.splitlines()
        assert kept[-1] == '[...truncated...]'
        assert kept[-2] in cascade.splitlines()

    def test_each_failed_step_is_limited_separately(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # Several broken files fail in parallel; each one's error has to show up.
        mod, _ = mcp_ext
        cascade = ''.join(f'main.c:{n}:5: error: follow-up error number {n}\n' for n in range(2, 400))
        stdout = (
            f'FAILED: main.c.obj\ngcc -c main.c\nmain.c:1:5: error: the root cause\n{cascade}'
            'FAILED: other.c.obj\ngcc -c other.c\nother.c:1:9: error: undeclared_in_other\n'
        )

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr=''))

        assert 'main.c:1:5: error: the root cause' in result
        assert 'other.c:1:9: error: undeclared_in_other' in result

    def test_failed_steps_beyond_limit_are_counted(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # A broken header fails every file that includes it, with the same error.
        mod, _ = mcp_ext
        stdout = ''.join(
            f'FAILED: file_{n}.c.obj\ngcc -c file_{n}.c\nhelper.h:3:1: error: broken header in file_{n}\n'
            for n in range(5)
        )

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr=''))

        assert 'broken header in file_2' in result
        assert 'broken header in file_3' not in result
        assert result.endswith('broken header in file_2\n[...2 more failed steps...]')

    def test_macro_notes_keep_only_the_call_site(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        result = mod.idf_py_failure_output(_failed_run(_MACRO_ERROR_STEP, stderr=''))

        assert "main.c:26:37: error: 's' undeclared (first use in this function)" in result
        assert "main.c:26:5: note: in expansion of macro 'ESP_LOGI'\n   26 |" in result
        assert 'esp_log.h' not in result
        assert result.endswith('      |     ^~~~~~~~')

    def test_template_notes_keep_only_the_call_site(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # With the whole chain, the error for a std::set of a type without operator< starts
        # after 5 KB of template signatures.
        mod, _ = mcp_ext
        result = mod.idf_py_failure_output(_failed_run(_TEMPLATE_ERROR_STEP, stderr=''))

        assert 'cpp_part.cpp:17:13:   required from here\n   17 |     s.insert(Item{1});' in result
        assert "error: no match for 'operator<' (operand types are 'const Item' and 'const Item')" in result
        assert 'stl_tree.h' not in result
        assert 'stl_set.h' not in result

    def test_long_failed_line_is_shortened(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # When ninja re-runs CMake, the FAILED line lists every regenerated file.
        mod, _ = mcp_ext
        outputs = ' '.join(f'/proj/build/esp-idf/component_{n}/cmake_install.cmake' for n in range(100))
        stdout = f'[0/1] Re-running CMake...\nFAILED: build.ninja {outputs}\ncmake --regenerate-during-build\n'

        result = mod.idf_py_failure_output(_failed_run(stdout))

        failed_line = next(line for line in result.splitlines() if line.startswith('FAILED: build.ninja'))
        assert 'component_99' not in failed_line
        assert failed_line.endswith(' ...')

    def test_error_after_long_line_is_kept(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # A C++ error line can carry kilobytes of template types after the message.
        mod, _ = mcp_ext
        long_type = 'Item' + '_long_name' * 400
        stdout = (
            'FAILED: cpp_part.cpp.obj\n'
            'g++ -c cpp_part.cpp\n'
            'In file included from /opt/xtensa/include/c++/14.2.0/set:62,\n'
            '                 from cpp_part.cpp:1:\n'
            f"stl_function.h: In instantiation of 'bool std::less<_Tp>::operator() [with _Tp = {long_type}]':\n"
            'cpp_part.cpp:17:13:   required from here\n'
            f"stl_function.h:408:20: error: no match for 'operator<' (operand types are 'const {long_type}')\n"
        )

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr=''))

        assert 'cpp_part.cpp:17:13:   required from here' in result
        assert (
            "stl_function.h:408:20: error: no match for 'operator<' (operand types are 'const Item_long_name" in result
        )
        assert '[...truncated...]' not in result
        assert len(result) < len(stdout) // 4

    def test_every_failed_step_is_returned(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        stdout = (
            'FAILED: other.c.obj\ngcc -c other.c\nother.c:1:9: error: undeclared_in_other\n'
            '[357/376] Building C object main.c.obj\n'
            'FAILED: main.c.obj\ngcc -c main.c\nmain.c:6:9: error: undeclared_in_main\n'
            'ninja: build stopped: subcommand failed.\n'
        )

        result = mod.idf_py_failure_output(_failed_run(stdout))

        assert 'undeclared_in_other' in result
        assert 'undeclared_in_main' in result

    def test_hints_are_returned_after_failed_steps(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        stdout = _FAILED_COMPILE_STEP + 'ninja: build stopped: subcommand failed.\n' + _HINT

        result = mod.idf_py_failure_output(_failed_run(stdout))

        assert result.index(_COMPILE_ERROR) < result.index('HINT: Compilation failed')
        assert 'add esp_wifi to PRIV_REQUIRES' in result

    def test_hint_is_returned_once_when_ninja_summary_is_on_stderr(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # After a failed CMake re-run, ninja's 'ninja: error: ...' line goes to stderr,
        # so the hints are inside the last failed step.
        mod, _ = mcp_ext
        stdout = _FAILED_COMPILE_STEP + _HINT

        result = mod.idf_py_failure_output(_failed_run(stdout))

        assert result.count('HINT: Compilation failed') == 1

    def test_hints_are_returned_without_failed_step(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # A missing REQUIRES component fails in CMake: the error is on stderr,
        # the hint on stdout.
        mod, _ = mcp_ext
        stdout = (
            '-- Configuring incomplete, errors occurred!\nHINT: The component no_such_component could not be found.\n'
        )
        stderr = "CMake Error: Failed to resolve component 'no_such_component'"

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr))

        assert 'HINT: The component no_such_component could not be found.' in result
        assert stderr in result
        assert 'Configuring incomplete' not in result

    def test_hint_printed_during_cmake_run_ends_before_failed_line(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # The CMake re-run streams its output, so ninja's FAILED line comes after the hint.
        mod, _ = mcp_ext
        outputs = ' '.join(f'/proj/build/esp-idf/component_{n}/cmake_install.cmake' for n in range(100))
        stdout = (
            '[0/1] Re-running CMake...\n'
            'NOTE: Dependencies lock does not exist, solving dependencies.\n'
            'HINT: Please check manifest file of the following component(s): main\n'
            '-- Configuring incomplete, errors occurred!\n'
            f'FAILED: build.ninja {outputs}\n'
            'cmake --regenerate-during-build -S/proj -B/proj/build\n'
        )

        result = mod.idf_py_failure_output(_failed_run(stdout))

        assert 'HINT: Please check manifest file of the following component(s): main' in result
        assert result.count('FAILED: build.ninja') == 1
        assert 'component_99' not in result
        assert 'Configuring incomplete' not in result

    def test_hint_after_component_manager_dots_is_returned(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # The component manager prints a dot for each solved component, without a newline.
        mod, _ = mcp_ext
        stdout = (
            "NOTE: Dependencies lock doesn't exist, solving dependencies.\n"
            'NOTE: Using component placed at /proj/local_a for dependency "local_a", '
            'specified in /proj/main/idf_component.yml\n'
            '.HINT: Please check manifest file of the following component(s): main\n'
            '-- Configuring incomplete, errors occurred!\n'
        )

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr=''))

        assert result == 'HINT: Please check manifest file of the following component(s): main'

    def test_hint_inside_failed_step_is_returned_with_the_step(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # In interactive mode, idf.py prints a hint right after the line it matched.
        mod, _ = mcp_ext
        errors = ''.join(f"main.c:{n}:5: error: 'undeclared_{n}' undeclared\n" for n in range(4, 304))
        stdout = (
            'FAILED: main.c.obj\n'
            'gcc -c main.c\n'
            "main.c:3:23: error: 'portTICK_RATE_MS' undeclared (first use in this function)\n"
            'HINT: You are maybe using pre FreeRTOS V8.0.0 APIs.\n'
            f'{errors}'
            'ninja: build stopped: subcommand failed.\n'
        )

        result = mod.idf_py_failure_output(_failed_run(stdout))

        failed_steps = result.partition('idf.py stderr:')[0]
        assert 'HINT: You are maybe using pre FreeRTOS V8.0.0 APIs.' in failed_steps
        assert "'undeclared_4' undeclared" in failed_steps
        assert '[...truncated...]' in failed_steps
        assert result.count('HINT: ') == 1

    def test_long_hint_is_cut(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        stdout = _HINT + ''.join(f'line {n} after the hint\n' for n in range(300))

        result = mod.idf_py_failure_output(_failed_run(stdout))

        assert result.startswith('HINT: Compilation failed')
        assert 'line 0 after the hint' in result
        assert 'line 299 after the hint' not in result
        assert '[...truncated...]' in result

    @pytest.mark.parametrize('sep', ['\n', ''], ids=['newline', 'no_trailing_newline'])
    def test_stderr_hint_does_not_push_out_cmake_error(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer], sep: str
    ) -> None:
        # RunTool prints idf.py hints to stderr with yellow_print() right before FatalError.
        # A 640-char hint at the end of a ~2.7 KB CMake error must not push out the error line,
        # even when the tool's stderr had no trailing newline before yellow_print().
        mod, _ = mcp_ext
        cmake_error = (
            'CMake Error at /opt/esp-idf/tools/cmake/build.cmake:619 (message):\n'
            "  Failed to resolve component 'no_such_component' required by component 'my_driver': unknown name.\n"
            'Call Stack (most recent call first):\n'
            + ''.join(
                f'  /opt/esp-idf/tools/cmake/component.cmake:{100 + n} (__component_add_dependency_frame_{n:02d})\n'
                for n in range(31)
            )
            + '  CMakeLists.txt:3 (project)'
        )
        coloured_hint = f'\x1b[0;33m{_MISSING_COMPONENT_HINT.rstrip()}\x1b[0m\n'
        stderr = f'{cmake_error}{sep}{coloured_hint}{_CMAKE_FATAL_STDERR}'

        result = mod.idf_py_failure_output(_failed_run('', stderr))

        assert '\x1b' not in result
        hints_part, stderr_header, stderr_part = result.partition('idf.py stderr:\n')
        assert stderr_header
        assert "required by component 'my_driver'" in stderr_part
        assert 'HINT: ' not in stderr_part
        assert hints_part == _MISSING_COMPONENT_HINT
        assert '[...truncated...]' not in result
        assert result.endswith(f'cmake failed with exit code 1\n{_LOG_FILES_NOTE}')

    def test_long_stderr_hint_is_cut_without_pushing_out_error(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        cmake_error = (
            'CMake Error at /opt/esp-idf/tools/cmake/build.cmake:619 (message):\n'
            "  Failed to resolve component 'no_such_component' required by component 'my_driver': unknown name.\n"
        )
        long_hint = _HINT + ''.join(f'line {n} after the hint\n' for n in range(300))
        signal_stderr = _CMAKE_FATAL_STDERR.replace('exit code 1', 'exit code -9')
        stderr = f'{cmake_error}{long_hint}{signal_stderr}'

        result = mod.idf_py_failure_output(_failed_run('', stderr))

        hints_part, stderr_header, stderr_part = result.partition('idf.py stderr:\n')
        assert stderr_header
        assert hints_part.startswith('HINT: Compilation failed')
        assert 'line 299 after the hint' not in hints_part
        assert '[...truncated...]' in hints_part
        assert "required by component 'my_driver'" in stderr_part
        assert '[...truncated...]' not in stderr_part
        assert result.endswith(f'cmake failed with exit code -9\n{_LOG_FILES_NOTE}')

    def test_stderr_with_only_a_hint_omits_empty_stderr_section(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        result = mod.idf_py_failure_output(_failed_run('', _MISSING_COMPONENT_HINT))

        assert 'idf.py stderr:' not in result
        assert result == _MISSING_COMPONENT_HINT.rstrip('\n')

    def test_long_stderr_keeps_its_end(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # parttool.py runs several times during configuration and prints its traceback each time.
        mod, _ = mcp_ext
        traceback = (
            'Traceback (most recent call last):\n'
            + '  File "/opt/esp-idf/components/partition_table/parttool.py", line 545, in <module>\n' * 30
            + 'gen_esp32part.InputError: CSV Error at line 4: Partitions overlap.\n'
        )
        stderr = traceback * 3 + _NINJA_STDERR

        result = mod.idf_py_failure_output(_failed_run('', stderr))

        stderr_part = result.split('idf.py stderr:\n')[1]
        assert stderr_part.startswith('[...truncated...]\n')
        assert f'CSV Error at line 4: Partitions overlap.\n{_NINJA_ERROR}\n' in stderr_part
        assert len(stderr_part) < len(stderr) // 2

    def test_long_stderr_line_does_not_push_out_the_error(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # cmakev2 lists every available component on one line after the error.
        mod, _ = mcp_ext
        components = ';'.join(f'app_feature_component_{n}' for n in range(150))
        stderr = (
            'CMake Error at /opt/esp-idf/tools/cmakev2/utilities.cmake:44 (message):\n'
            "   IDF: Failed to resolve component 'not_a_component'.\n"
            '\n'
            '  Available components:\n'
            f'  {components}\n'
            'Call Stack (most recent call first):\n'
            '  /opt/esp-idf/tools/cmakev2/component.cmake:475 (idf_die)\n'
            '  main/CMakeLists.txt:1 (idf_component_register)\n'
            '\n'
            'ERROR: cmake failed with exit code 1, output of the command is in the '
            '/proj/build/log/idf_py_stderr_output_42 and /proj/build/log/idf_py_stdout_output_42'
        )

        result = mod.idf_py_failure_output(_failed_run('', stderr))

        assert "IDF: Failed to resolve component 'not_a_component'." in result
        assert 'app_feature_component_149' not in result
        assert '[...truncated...]' not in result
        assert result.endswith(f'ERROR: cmake failed with exit code 1\n{_LOG_FILES_NOTE}')

    def test_idf_py_log_files_are_named_last(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        result = mod.idf_py_failure_output(_failed_run(_FAILED_COMPILE_STEP))

        assert result.endswith(f'{_NINJA_ERROR}\n{_LOG_FILES_NOTE}')
        assert 'output of the command is in' not in result

    def test_colour_codes_are_removed(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # With FORCE_COLOR set, idf.py colours its own 'HINT:' and 'ERROR:' prefixes.
        mod, _ = mcp_ext
        stdout = _FAILED_COMPILE_STEP + _HINT.replace('HINT:', '\x1b[38;2;0;160;160mHINT:\x1b[0m', 1)
        stderr = _NINJA_STDERR.replace('ERROR:', '\x1b[1;38;2;204;51;17mERROR:\x1b[0m', 1)

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr))

        assert '\x1b' not in result
        assert 'add esp_wifi to PRIV_REQUIRES' in result
        assert result.endswith(f'{_NINJA_ERROR}\n{_LOG_FILES_NOTE}')

    def test_only_stderr_when_stdout_has_no_failed_step_or_hint(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        # CMake errors, esptool errors and the Make generator all report on stderr.
        mod, _ = mcp_ext
        stdout = '-- Configuring incomplete, errors occurred!\nExecuting action: all (aliases: build)\n'
        stderr = 'CMake Error at main/CMakeLists.txt:1:\n  Cannot find source file: nope.c'

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr))

        assert result == f'idf.py stderr:\n{stderr}'

    def test_failed_steps_come_before_stderr(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        result = mod.idf_py_failure_output(_failed_run(_FAILED_COMPILE_STEP))

        assert result.index(_COMPILE_ERROR) < result.index('idf.py stderr:') < result.index(_NINJA_ERROR)

    def test_output_streams_may_be_missing(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        result = mod.idf_py_failure_output(subprocess.CompletedProcess(args=[], returncode=1))

        assert result == 'idf.py failed with exit code 1, without a failed step, hint or stderr in its output.'

    def test_non_english_diagnostics_are_preserved(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        # The failed step is found by ninja's lines, not by the compiler's wording.
        mod, _ = mcp_ext
        stdout = (
            'FAILED: src/main.o\n'
            'gcc -c src/main.c\n'
            "src/main.c:5:3: error: niezdefiniowany identyfikator 'wartosc'\n"
            'src/main.c:5:3: note: sprawdz nazwe zmiennej\n'
        )

        result = mod.idf_py_failure_output(_failed_run(stdout, stderr=''))

        assert "niezdefiniowany identyfikator 'wartosc'" in result
        assert 'FAILED: src/main.o' in result

    @_TOOLS_RUNNING_IDF_PY
    def test_tools_return_failed_step_and_stderr(
        self,
        tmp_path: Path,
        mcp_ext: tuple[types.ModuleType, _MockMCPServer],
        monkeypatch: pytest.MonkeyPatch,
        tool: str,
        kwargs: dict[str, Any],
        prefix: str,
    ) -> None:
        # flash rebuilds the app first, so it can fail on a compile error as well.
        _, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = _failed_run(_FAILED_COMPILE_STEP)
            result = tools[tool](**kwargs)

        assert result.startswith(prefix)
        assert _COMPILE_ERROR in result
        assert result.endswith(f'{_NINJA_ERROR}\n{_LOG_FILES_NOTE}')

    def test_idf_py_runs_with_parseable_ninja_output(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        # A custom NINJA_STATUS would hide where a failed step's output ends.
        _, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        monkeypatch.setenv('NINJA_STATUS', '%p ')
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stderr='')
            tools['build_project']()

        env = mock_run.call_args[1]['env']
        assert env['NINJA_STATUS'] == '[%f/%t] '
        assert env['PYTHONUNBUFFERED'] == '1'
        assert env['IDF_PATH'] == str(tmp_path)
        assert mock_run.call_args.kwargs['stdin'] == subprocess.DEVNULL


# ---------------------------------------------------------------------------
# Tests: kconfserver request and set_config_options tool
# ---------------------------------------------------------------------------


@pytest.fixture()
def config_tool(
    mcp_ext: tuple[types.ModuleType, _MockMCPServer],
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> Callable[..., str]:
    _, mock_mcp = mcp_ext
    monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
    monkeypatch.setenv('IDF_PATH', str(tmp_path))
    tools, _ = _start_server(mcp_ext, mock_mcp, str(_make_valid_project(tmp_path / 'proj')))
    return tools['set_config_options']


def _confserver_run(
    values: dict[str, Any],
    *,
    initial: dict[str, Any] | None = None,
    stderr: str = 'Saving config to sdkconfig...',
    **response: Any,
) -> subprocess.CompletedProcess[str]:
    """Return a startup snapshot and a reply mixed with build output."""
    snapshot = {
        'version': 3,
        'values': {'FREERTOS_HZ': 100, 'LOG_COLORS': False},
        'ranges': {'FREERTOS_HZ': [1, 1000]},
        'defaults': {'FREERTOS_HZ': True},
        **(initial or {}),
    }
    reply = {'version': 3, 'values': values, **response}
    stdout = (
        f'Executing action: confserver\n{json.dumps(snapshot)}\n{{not JSON}}\n{{"version": 3}}\n{json.dumps(reply)}\n'
    )
    return subprocess.CompletedProcess(args=[], returncode=0, stdout=stdout, stderr=stderr)


class TestSetConfigOptions:
    @pytest.mark.parametrize(
        'kwargs, expected',
        [
            ({}, 'Pass at least one Kconfig symbol'),
            ({'reset': ['CONFIG_all']}, 'Pass only individual Kconfig symbol names'),
            ({'reset': ['menu-id']}, 'Pass only individual Kconfig symbol names'),
            ({'options': {'TEXT': 'one\ntwo'}}, 'TEXT: not sent'),
        ],
        ids=['empty', 'reset-all', 'reset-menu', 'multiline-only'],
    )
    def test_invalid_requests_do_not_run(
        self, config_tool: Callable[..., str], kwargs: dict[str, Any], expected: str
    ) -> None:
        with mock.patch('subprocess.run') as mock_run:
            assert expected in config_tool(**kwargs)

        mock_run.assert_not_called()

    @pytest.mark.parametrize('extra_options', [{}, {'TEXT': 'one\ntwo'}], ids=['valid', 'skip-multiline'])
    def test_confserver_request_and_result(
        self, config_tool: Callable[..., str], tmp_path: Path, extra_options: dict[str, str]
    ) -> None:
        proj = _make_valid_project(tmp_path / 'another')
        run = _confserver_run({'LOG_COLORS': True, **{f'SIDE_EFFECT_{i}': i for i in range(31)}})
        with mock.patch('subprocess.run', return_value=run) as mock_run:
            result = config_tool(
                options={'CONFIG_LOG_COLORS': True, **extra_options},
                reset=['CONFIG_FREERTOS_HZ'],
                project_dir=str(proj),
            )

        mock_run.assert_called_once()
        assert mock_run.call_args.args[0] == [
            sys.executable,
            str(tmp_path / 'tools' / 'idf.py'),
            '-C',
            str(proj),
            'confserver',
        ]
        request = mock_run.call_args.kwargs['input']
        assert request.endswith('\n') and len(request.splitlines()) == 1
        assert json.loads(request) == {
            'version': 3,
            'set': {'LOG_COLORS': True},
            'reset': ['FREERTOS_HZ'],
            'save': None,
        }
        if extra_options:
            assert 'TEXT: not sent' in result
            assert 'Confserver saved sdkconfig.' in result
        else:
            assert 'Changes saved to sdkconfig.' in result
        assert 'LOG_COLORS: true' in result
        assert 'FREERTOS_HZ: 100 (using default)' in result
        assert 'Other options changed:' in result
        assert result.count('SIDE_EFFECT_') == 30
        assert '[...1 more]' in result

    @pytest.mark.parametrize(
        'symbol, requested, resulting, expected, saved_cleanly',
        [
            ('FREERTOS_HZ', 100, {}, '100', True),
            ('FREERTOS_HZ', '0x9000', {'FREERTOS_HZ': 36864}, '36864', True),
            ('FREERTOS_HZ', '5000', {}, '100, not applied, requested "5000", prior range 1..1000', False),
            ('FREERTOS_HZ', '500ms', {}, '100, not applied, requested "500ms", prior range 1..1000', False),
            (
                'FREERTOS_HZ',
                '10',
                {'FREERTOS_HZ': 16},
                '16, requested "10", acceptance not confirmed, previous value was 100, prior range 1..1000',
                False,
            ),
            ('FREERTOS_HZ', 100.0, {}, '100, not applied, requested 100.0, prior range 1..1000', False),
            (
                'FREERTOS_HZ',
                True,
                {'FREERTOS_HZ': 1},
                '1, not applied, requested true, previous value was 100, prior range 1..1000',
                False,
            ),
            ('GAIN', '1.5', {}, '1.5', True),
            ('GAIN', 'nan', {}, '1.5, not applied, requested "nan"', False),
        ],
        ids=[
            'unchanged',
            'hex-string',
            'out-of-range-str',
            'invalid-str',
            'radix',
            'float-for-int',
            'bool-for-int',
            'float-str-match',
            'float-str-nan',
        ],
    )
    def test_reports_numeric_results(
        self,
        config_tool: Callable[..., str],
        symbol: str,
        requested: Any,
        resulting: dict[str, Any],
        expected: str,
        saved_cleanly: bool,
    ) -> None:
        run = _confserver_run(resulting, initial={'values': {'FREERTOS_HZ': 100, 'GAIN': 1.5}})
        with mock.patch('subprocess.run', return_value=run):
            result = config_tool(options={symbol: requested})

        if saved_cleanly:
            assert result.startswith('Changes saved to sdkconfig.')
        else:
            assert result.startswith('Some requested changes were not applied or could not be confirmed.')
        assert f'{symbol}: {expected}' in result.splitlines()

    def test_surfaces_kconfserver_stderr_notes_and_catches_invalid_hex_on_int(
        self, config_tool: Callable[..., str]
    ) -> None:
        note = (
            "NOTE: the value '0x64' is invalid for FREERTOS_HZ (defined at Kconfig:2), "
            'which has type int -- assignment ignored'
        )
        quoted_other = (
            "NOTE: the value 'is invalid for LOG_COLORS' is invalid for OTHER_INT (defined at Kconfig:3), "
            'which has type int -- assignment ignored'
        )
        stderr = (
            'CMake startup warning before server\n'
            'Server running, waiting for requests on stdin...\n'
            f'\x1b[33m{note}\x1b[0m\n'
            f'{quoted_other}\n'
            'Set FREERTOS_HZ\n'
            'Saving config to sdkconfig...\n'
        )
        run = _confserver_run(
            {'LOG_COLORS': True},
            initial={'values': {'FREERTOS_HZ': 100, 'OTHER_INT': 1, 'LOG_COLORS': False}},
            stderr=stderr,
        )
        with mock.patch('subprocess.run', return_value=run):
            result = config_tool(
                options={'FREERTOS_HZ': '0x64', 'OTHER_INT': 'is invalid for LOG_COLORS', 'LOG_COLORS': True}
            )

        assert result.startswith('Some requested changes were not applied or could not be confirmed.')
        assert 'FREERTOS_HZ: 100, not applied, requested "0x64", prior range 1..1000' in result.splitlines()
        assert 'LOG_COLORS: true' in result.splitlines()
        assert note in result
        assert 'CMake startup warning' not in result
        assert 'Set FREERTOS_HZ' not in result

    def test_float_overflow_int_reports_partial_save(self, config_tool: Callable[..., str]) -> None:
        huge = 10**400
        run = _confserver_run(
            {'LOG_COLORS': True},
            initial={'values': {'GAIN': 1.5, 'LOG_COLORS': False}},
            error=['Float symbol GAIN requires a valid float value'],
        )
        with mock.patch('subprocess.run', return_value=run):
            result = config_tool(options={'GAIN': huge, 'LOG_COLORS': True})

        assert result.startswith('Some requested changes were not applied or could not be confirmed.')
        assert f'GAIN: 1.5, not applied, requested {huge}' in result.splitlines()
        assert 'LOG_COLORS: true' in result.splitlines()

    @pytest.mark.parametrize(
        'snapshot_ver, reply_ver, errors, expected_snippet',
        [
            (4, 3, [], 'Changes saved to sdkconfig.'),
            (4, 3, ['Unsupported request version 3. Server supports versions 4-4'], 'Nothing was saved to sdkconfig.'),
            (4, 4, [], 'replied with protocol version 4, expected 3'),
        ],
        ids=['newer-snapshot', 'unsupported-request-version', 'unexpected-reply-version'],
    )
    def test_handles_protocol_versions(
        self,
        config_tool: Callable[..., str],
        snapshot_ver: int,
        reply_ver: int,
        errors: list[str],
        expected_snippet: str,
    ) -> None:
        extra: dict[str, Any] = {'version': reply_ver}
        if errors:
            extra['error'] = errors
        run = _confserver_run({'LOG_COLORS': True} if not errors else {}, initial={'version': snapshot_ver}, **extra)
        with mock.patch('subprocess.run', return_value=run):
            result = config_tool(options={'LOG_COLORS': True})

        assert expected_snippet in result
        if errors:
            assert 'Confserver saved sdkconfig.' not in result
            assert errors[0] in result

    @pytest.mark.parametrize(
        'ranges, expected', [({}, 'prior range 1..1000'), ({'FREERTOS_HZ': [10, 500]}, 'allowed range 10..500')]
    )
    def test_reports_previous_value_and_range_on_partial_apply(
        self, config_tool: Callable[..., str], ranges: dict[str, list[int]], expected: str
    ) -> None:
        run = _confserver_run(
            {'FREERTOS_HZ': 100, 'LOG_COLORS': True}, initial={'values': {'FREERTOS_HZ': 250}}, ranges=ranges
        )
        with mock.patch('subprocess.run', return_value=run):
            result = config_tool(options={'FREERTOS_HZ': 99999, 'LOG_COLORS': True})

        assert result.startswith('Some requested changes were not applied or could not be confirmed.')
        assert f'FREERTOS_HZ: 100, not applied, requested 99999, previous value was 250, {expected}' in result
        assert 'LOG_COLORS: true' in result

    def test_saves_valid_changes_and_reports_hidden_options(
        self, config_tool: Callable[..., str], tmp_path: Path
    ) -> None:
        pytest.importorskip('kconfserver')
        kconfig = tmp_path / 'Kconfig'
        kconfig.write_text(
            'mainmenu "Test"\n'
            'config PARENT\n    bool "Parent"\n'
            'config CHILD\n    string "Child"\n    depends on PARENT\n'
            'config FLAG\n    bool "Flag"\n'
            'config HZ\n    int "HZ"\n    range 1 1000\n    default 100\n'
            'config OFFSET\n    hex "Offset"\n    default 0x8000\n',
            encoding='utf-8',
        )
        sdkconfig = tmp_path / 'sdkconfig'
        sdkconfig.write_text('CONFIG_PARENT=y\nCONFIG_CHILD="before"\n', encoding='utf-8')
        cmd = [sys.executable, '-m', 'kconfserver', '--kconfig', str(kconfig), '--config', str(sdkconfig)]
        run = subprocess.run
        with mock.patch('subprocess.run', side_effect=lambda _, **kwargs: run(cmd, timeout=15, **kwargs)):
            result = config_tool(options={'PARENT': False, 'CHILD': 'before', 'FLAG': True, 'OFFSET': '0x9000'})

            assert 'CHILD: no longer visible, cannot confirm saved value' in result
            assert 'OFFSET: 36864' in result.splitlines()
            saved = sdkconfig.read_text(encoding='utf-8')
            assert 'CONFIG_CHILD=' not in saved
            assert 'CONFIG_FLAG=y' in saved
            assert 'CONFIG_OFFSET=0x9000' in saved

            bad_result = config_tool(options={'HZ': '500ms'})
            assert bad_result.startswith('Some requested changes were not applied or could not be confirmed.')
            assert 'HZ: 100, not applied, requested "500ms", prior range 1..1000' in bad_result.splitlines()
            assert 'which has type int' in bad_result

            result = config_tool(reset=['FLAG'])

        assert 'FLAG: false (using default)' in result
        assert '# CONFIG_FLAG is not set' in sdkconfig.read_text(encoding='utf-8')

    def test_save_error_does_not_claim_success(self, config_tool: Callable[..., str]) -> None:
        error = 'Failed to save to /proj/sdkconfig: Permission denied'
        with mock.patch('subprocess.run', return_value=_confserver_run({'FREERTOS_HZ': 250}, error=[error])):
            result = config_tool(options={'FREERTOS_HZ': 250})

        assert result.startswith('Failed to save sdkconfig.')
        assert error in result

    def test_reports_final_reset_states(self, config_tool: Callable[..., str]) -> None:
        error = 'The following config symbol(s) were not found: BAD'
        run = _confserver_run(
            {'LOG_COLORS': False},
            initial={'values': {'CHILD': 'stale', 'LOG_COLORS': True}, 'visible': {'CHILD': False}},
            defaults={'CHILD': True, 'LOG_COLORS': True},
            error=[error],
        )
        with mock.patch('subprocess.run', return_value=run):
            result = config_tool(options={'CONFIG_LOG_COLORS': True}, reset=['LOG_COLORS', 'CHILD', 'BAD'])

        assert result.count('LOG_COLORS:') == 1
        assert 'LOG_COLORS: false (using default), reset requested after set' in result
        assert 'CHILD: not visible (using default)' in result
        assert 'stale' not in result
        assert 'BAD: null, reset not applied' in result
        assert error in result
        assert 'sdkconfig.defaults' in result

    def test_missing_reply_includes_stderr(self, config_tool: Callable[..., str]) -> None:
        stdout = '{"version": 3, "values": {}}\n{"version":'
        run = subprocess.CompletedProcess(args=[], returncode=0, stdout=stdout, stderr='buffer full')
        with mock.patch('subprocess.run', return_value=run):
            result = config_tool(options={'LOG_COLORS': True})

        assert 'kconfserver did not answer' in result
        assert 'buffer full' in result


# ---------------------------------------------------------------------------
# Tests: monitor script building
# ---------------------------------------------------------------------------


class TestBuildMonitorScript:
    """Covers only what the MCP server itself is responsible for: framing the
    agent's command body (exit/comments) and computing the effective
    timeout. Validity of esp-idf-monitor's own 'expect --timeout' syntax is
    esp-idf-monitor's job, not duplicated here."""

    def test_commands_without_an_actual_command_are_rejected(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        with pytest.raises(ValueError, match='No monitor commands given'):
            mod.assemble_monitor_script_from_agent_commands('   \n# just a note\n')

    def test_bare_expect_gets_default_timeout_and_framing(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]
    ) -> None:
        mod, _ = mcp_ext
        script, effective = mod.assemble_monitor_script_from_agent_commands('expect Hello world!')
        assert script == 'expect --timeout 20 Hello world!\nexit\n'
        assert effective == 20.0

    @pytest.mark.parametrize(
        'commands, timeout_sec, expected_effective, expected_snippet',
        [
            ('expect --timeout 45 ALL TESTS PASSED', 20.0, 45.0, 'expect --timeout 45 ALL TESTS PASSED'),
            (
                'expect --timeout 5 first\nexpect --timeout 90 second\nexpect third',
                30.0,
                125.0,
                'expect --timeout 30 third',
            ),
            ('sleep 120\nexpect ready\nsleep 30', 20.0, 170.0, 'expect --timeout 20 ready'),
            ('expect --timeout abc pattern', 20.0, 20.0, 'expect --timeout abc pattern'),
            ('send hello', 20.0, 20.0, 'send hello'),
        ],
        ids=[
            'keeps_explicit_timeout',
            'expect_timeouts_are_summed_and_default_is_injected',
            'sleeps_are_added_to_the_sum',
            'malformed_timeout_left_to_the_monitor',
            'send_only_uses_timeout_sec_as_kill_bound',
        ],
    )
    def test_timeout_handling(
        self,
        mcp_ext: tuple[types.ModuleType, _MockMCPServer],
        commands: str,
        timeout_sec: float,
        expected_effective: float,
        expected_snippet: str,
    ) -> None:
        mod, _ = mcp_ext
        script, effective = mod.assemble_monitor_script_from_agent_commands(commands, timeout_sec=timeout_sec)
        assert expected_snippet in script
        assert effective == expected_effective

    def test_script_at_max_duration_is_accepted(self, mcp_ext: tuple[types.ModuleType, _MockMCPServer]) -> None:
        mod, _ = mcp_ext
        _, effective = mod.assemble_monitor_script_from_agent_commands(
            'sleep 580\nexpect --timeout 20 ready', timeout_sec=20.0
        )
        assert effective == 600.0

    @pytest.mark.parametrize(
        'commands, timeout_sec',
        [
            ('sleep 99999\nexpect ready', 20.0),
            ('expect --timeout 601 ready', 20.0),
            ('expect --timeout 400 a\nexpect --timeout 250 b', 20.0),
        ],
        ids=['long_sleep', 'long_expect', 'sum_of_expects'],
    )
    def test_script_over_max_duration_is_rejected(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer], commands: str, timeout_sec: float
    ) -> None:
        mod, _ = mcp_ext
        with pytest.raises(ValueError, match='The limit is'):
            mod.assemble_monitor_script_from_agent_commands(commands, timeout_sec=timeout_sec)

    @pytest.mark.parametrize(
        'commands, expected_script',
        [
            ('expect uptime', 'expect --timeout 20 uptime\nexit\n'),
            ('reset\nexpect done\nexit\n', 'reset\nexpect --timeout 20 done\nexit\n'),
            (
                'expect first\nreset\nexpect second',
                'expect --timeout 20 first\nreset\nexpect --timeout 20 second\nexit\n',
            ),
        ],
        ids=['exit_appended_and_reset_not_prepended', 'agent_reset_and_exit_kept', 'mid_script_reset_kept'],
    )
    def test_script_framing(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer], commands: str, expected_script: str
    ) -> None:
        mod, _ = mcp_ext
        script, _ = mod.assemble_monitor_script_from_agent_commands(commands)
        assert script == expected_script

    @pytest.mark.parametrize('command', ['flash', 'app-flash', 'log', 'output'])
    def test_disallowed_commands_are_rejected(
        self, mcp_ext: tuple[types.ModuleType, _MockMCPServer], command: str
    ) -> None:
        mod, _ = mcp_ext
        with pytest.raises(ValueError, match=rf'Unsupported monitor command {command!r}'):
            mod.assemble_monitor_script_from_agent_commands(f'{command}\nexpect ready')


# ---------------------------------------------------------------------------
# Tests: monitor_device tool
# ---------------------------------------------------------------------------


@pytest.fixture()
def monitor_tools(
    mcp_ext: tuple[types.ModuleType, _MockMCPServer],
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> dict[str, Callable[..., Any]]:
    """Registered tools with monitor logs redirected into tmp_path."""
    _, mock_mcp = mcp_ext
    monkeypatch.setattr(tempfile, 'tempdir', str(tmp_path))
    tools, _ = _start_server(mcp_ext, mock_mcp, str(tmp_path))
    return tools


def _log_path_from(result: str) -> Path:
    """Extract the log file path the tool reported."""
    for line in result.splitlines():
        if line.startswith('Log file: '):
            return Path(line.split(': ', 1)[1])
    raise AssertionError(f'no serial log path in result:\n{result}')


class TestMonitorDevice:
    """Covers what the MCP tool itself is responsible for: turning a script and
    exit code into a status message, wiring subprocess/log-file plumbing, and
    forwarding its own arguments. Behaviour of esp-idf-monitor's non-interactive
    command mode (e.g. what makes an 'expect --timeout' line valid) is exercised
    by esp-idf-monitor's own tests, not duplicated here."""

    @pytest.mark.parametrize(
        'commands, timeout_sec, expected_snippet',
        [
            ('   ', 20.0, 'No monitor commands given'),
            ('expect ready', 0, 'timeout_sec must be a finite number greater than 0'),
            ('flash\nexpect ready', 20.0, "Unsupported monitor command 'flash'"),
        ],
        ids=['empty_commands', 'invalid_timeout_sec', 'disallowed_command'],
    )
    def test_guard_clauses_return_error_without_running(
        self, monitor_tools: dict[str, Callable[..., Any]], commands: str, timeout_sec: float, expected_snippet: str
    ) -> None:
        with mock.patch('subprocess.run') as mock_run:
            result = monitor_tools['monitor_device'](commands=commands, timeout_sec=timeout_sec)

        assert expected_snippet in result
        mock_run.assert_not_called()

    def test_unencodable_script_is_rejected_without_running(
        self, monitor_tools: dict[str, Callable[..., Any]], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """A character replaced on the way to the monitor would silently change
        what the script expects or sends, e.g. 'expect ok ?' matches any 'ok'."""
        # Windows before Python 3.15 encodes pipes with the ANSI code page.
        monkeypatch.setattr(locale, 'getpreferredencoding', lambda do_setlocale=True: 'cp1252')
        with mock.patch('subprocess.run') as mock_run:
            result = monitor_tools['monitor_device'](commands='expect ok ✓')

        assert 'cannot be sent to the monitor' in result
        mock_run.assert_not_called()

    @pytest.mark.parametrize(
        'returncode, output, expected_status',
        [
            (0, 'Hello world!\n', 'completed successfully (exit code 0)'),
            (110, "boot\nExpect pattern 'nope' timed out after 20.0s", 'not seen before its --timeout elapsed'),
            (2, 'Invalid expect timeout value: (must be a finite number > 0)', 'rejected the script'),
            (1, 'could not open port', 'exited with code 1'),
        ],
        ids=['success', 'expect_timeout', 'script_error', 'unexpected_code'],
    )
    def test_status_message_and_log_reflect_exit_code(
        self,
        monitor_tools: dict[str, Callable[..., Any]],
        returncode: int,
        output: str,
        expected_status: str,
    ) -> None:
        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=returncode, stdout=output, stderr=None)
            result = monitor_tools['monitor_device'](commands='expect ready')

        assert expected_status in result
        if returncode != 0:
            # Why the monitor stopped is its last output, so the tail carries it.
            assert output in result
        log_file = _log_path_from(result)
        assert log_file.is_absolute()
        assert log_file.read_text(encoding='utf-8') == output

    @pytest.mark.parametrize(
        'call_kwargs, expected_in_cmd, expected_not_in_cmd',
        [
            ({'port': '/dev/ttyUSB0'}, ['-p', '/dev/ttyUSB0'], []),
            ({'no_reset': True}, ['--no-reset'], []),
        ],
        ids=['port_forwarded', 'no_reset_passed_to_the_monitor'],
    )
    def test_cli_arguments_are_forwarded(
        self,
        monitor_tools: dict[str, Callable[..., Any]],
        call_kwargs: dict[str, Any],
        expected_in_cmd: list[str],
        expected_not_in_cmd: list[str],
    ) -> None:
        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
            monitor_tools['monitor_device'](commands='expect ready', **call_kwargs)

        cmd = mock_run.call_args[0][0]
        assert cmd[:3] == [sys.executable, '-m', 'esp_idf_monitor']
        for item in expected_in_cmd:
            assert item in cmd
        for item in expected_not_in_cmd:
            assert item not in cmd

    def test_hard_timeout_is_twice_the_effective_timeout(self, monitor_tools: dict[str, Callable[..., Any]]) -> None:
        """The effective-timeout math itself (sum of waits plus sleeps) is covered
        by TestBuildMonitorScript. This only checks that the tool passes twice the effective timeout."""
        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
            monitor_tools['monitor_device'](commands='sleep 60\nexpect --timeout 20 ready')

        assert mock_run.call_args[1]['timeout'] == 2 * 80.0

    def test_process_timeout_keeps_partial_output(self, monitor_tools: dict[str, Callable[..., Any]]) -> None:
        with mock.patch('subprocess.run') as mock_run:
            mock_run.side_effect = subprocess.TimeoutExpired(
                cmd=['python', '-m', 'esp_idf_monitor'],
                timeout=60.0,
                output=b'partial serial output\nExpect still waiting\n',
            )
            result = monitor_tools['monitor_device'](commands='expect ready')

        assert 'was killed after 40 seconds' in result
        assert 'Expect still waiting' in result
        logged = _log_path_from(result).read_text(encoding='utf-8')
        assert logged == 'partial serial output\nExpect still waiting\n'

    def test_launch_failure_is_reported(self, monitor_tools: dict[str, Callable[..., Any]]) -> None:
        with mock.patch('subprocess.run') as mock_run:
            mock_run.side_effect = OSError('no such interpreter')
            result = monitor_tools['monitor_device'](commands='expect ready')

        assert 'Failed to run the monitor' in result
        assert 'no such interpreter' in result

    def test_log_write_failure_falls_back_to_inline_tail(
        self,
        monitor_tools: dict[str, Callable[..., Any]],
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        monkeypatch.setattr(Path, 'mkdir', mock.Mock(side_effect=OSError('disk full')))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='important tail\n', stderr='')
            result = monitor_tools['monitor_device'](commands='expect ready')

        assert 'Log file could not be written (disk full)' in result
        assert 'important tail' in result

    def test_long_output_is_not_inlined(self, monitor_tools: dict[str, Callable[..., Any]]) -> None:
        """The whole point of the log file: a huge serial dump must not come back
        through the tool result."""
        big_output = 'x' * 200000
        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout=big_output, stderr='')
            result = monitor_tools['monitor_device'](commands='expect ready')

        assert len(result) < 500
        assert _log_path_from(result).read_text(encoding='utf-8') == big_output

    def test_both_streams_are_captured_through_one_pipe(self, monitor_tools: dict[str, Callable[..., Any]]) -> None:
        """esp-idf-monitor prints decoded panic backtraces on stderr, so a log
        built from stdout alone would lose exactly what the ELF files enable."""
        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr=None)
            monitor_tools['monitor_device'](commands='expect ready')

        assert mock_run.call_args[1]['stderr'] == subprocess.STDOUT

    def test_no_baud_elf_or_metadata_when_description_absent(
        self, monitor_tools: dict[str, Callable[..., Any]]
    ) -> None:
        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
            monitor_tools['monitor_device'](commands='expect ready')

        cmd = mock_run.call_args[0][0]
        assert '-b' not in cmd
        assert '--toolchain-prefix' not in cmd
        assert '--target' not in cmd
        assert '--revision' not in cmd
        assert '--decode-coredumps' not in cmd
        assert '--decode-panic' not in cmd
        assert not any(str(arg).endswith('.elf') for arg in cmd)

    def test_forwards_baud_elf_order_and_metadata_when_description_has_elfs(
        self,
        mcp_ext: tuple[types.ModuleType, _MockMCPServer],
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        mod, mock_mcp = mcp_ext
        monkeypatch.setattr(tempfile, 'tempdir', str(tmp_path))
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        proj = _make_valid_project(tmp_path / 'proj')
        build_dir = proj / 'build'
        boot_dir = build_dir / 'bootloader'
        boot_dir.mkdir(parents=True)
        app_elf = build_dir / 'hello_world.elf'
        boot_elf = boot_dir / 'bootloader.elf'
        app_elf.write_bytes(b'')
        boot_elf.write_bytes(b'')
        (build_dir / 'project_description.json').write_text(
            json.dumps(
                {
                    'app_elf': 'hello_world.elf',
                    'monitor_baud': '115200',
                    'monitor_toolprefix': 'xtensa-esp32-elf-',
                    'target': 'esp32',
                    'min_rev': '3',
                    'config_file': str(proj / 'sdkconfig'),
                }
            ),
            encoding='utf-8',
        )
        monkeypatch.setattr(
            mod,
            'get_sdkconfig_value',
            lambda _path, key: {
                'CONFIG_ESP_COREDUMP_DECODE': 'info',
                'CONFIG_IDF_TARGET_ARCH_RISCV': 'y',
            }.get(key),
        )
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
            tools['monitor_device'](commands='expect ready')

        cmd = mock_run.call_args[0][0]
        assert cmd[cmd.index('-b') + 1] == '115200'
        elf_args = [arg for arg in cmd if str(arg).endswith('.elf')]
        assert elf_args[0] == str(app_elf)
        assert str(boot_elf) in elf_args
        assert cmd[cmd.index('--toolchain-prefix') + 1] == 'xtensa-esp32-elf-'
        assert cmd[cmd.index('--target') + 1] == 'esp32'
        assert cmd[cmd.index('--revision') + 1] == '3'
        assert cmd[cmd.index('--decode-coredumps') + 1] == 'info'
        assert cmd[cmd.index('--decode-panic') + 1] == 'backtrace'

    def test_explicit_baud_overrides_description_monitor_baud(
        self,
        mcp_ext: tuple[types.ModuleType, _MockMCPServer],
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        _, mock_mcp = mcp_ext
        monkeypatch.setattr(tempfile, 'tempdir', str(tmp_path))
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        proj = _make_valid_project(tmp_path / 'proj')
        build_dir = proj / 'build'
        build_dir.mkdir()
        (build_dir / 'project_description.json').write_text(
            json.dumps({'monitor_baud': '115200', 'app_elf': 'hello_world.elf'}),
            encoding='utf-8',
        )
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        with mock.patch('subprocess.run') as mock_run:
            mock_run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
            tools['monitor_device'](commands='expect ready', baud='9600')

        cmd = mock_run.call_args[0][0]
        assert cmd[cmd.index('-b') + 1] == '9600'
        assert '115200' not in cmd


# ---------------------------------------------------------------------------
# Test: output that is not valid UTF-8
# ---------------------------------------------------------------------------

# Writes 0xff, which is invalid UTF-8, to both streams and exits with argv[1].
_NON_UTF8_CHILD = (
    'import sys\n'
    "sys.stdout.buffer.write(b'tool said \\xff done\\n')\n"
    "sys.stderr.buffer.write(b'tool said \\xff done\\n')\n"
    'sys.exit(int(sys.argv[1]))\n'
)


class TestNonUtf8Output:
    """Build tools and serial devices can print bytes that are not UTF-8. One such
    byte must not hide the exit code or the rest of the output."""

    @pytest.mark.parametrize('returncode', [0, 1], ids=['success', 'failure'])
    @pytest.mark.parametrize(
        'tool, kwargs, success_snippet',
        [
            ('build_project', {}, 'Successfully built project'),
            ('set_target', {'target': 'esp32'}, 'Target set to: esp32'),
            ('flash_project', {}, 'Successfully flashed project'),
            ('monitor_device', {'commands': 'expect ready'}, 'completed successfully (exit code 0)'),
            ('create_project', {'name': 'my_app'}, 'Project "my_app" created'),
            ('clean_project', {}, 'Project cleaned successfully'),
        ],
        ids=['build', 'set_target', 'flash', 'monitor', 'create_project', 'clean'],
    )
    def test_undecodable_byte_keeps_exit_code_and_output(
        self,
        mcp_ext: tuple[types.ModuleType, _MockMCPServer],
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
        tool: str,
        kwargs: dict[str, Any],
        success_snippet: str,
        returncode: int,
    ) -> None:
        _, mock_mcp = mcp_ext
        monkeypatch.setattr(tempfile, 'tempdir', str(tmp_path))
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        monkeypatch.setenv('IDF_PATH', str(tmp_path))
        proj = _make_valid_project(tmp_path / 'proj')
        tools, _ = _start_server(mcp_ext, mock_mcp, str(proj))

        child = [sys.executable, '-c', _NON_UTF8_CHILD, str(returncode)]
        real_run = subprocess.run
        with mock.patch('subprocess.run', side_effect=lambda cmd, **kw: real_run(child, **kw)):
            result = tools[tool](**kwargs)

        if returncode == 0:
            assert success_snippet in result
        else:
            # Only the text around the byte is checked: before Python 3.15, Windows
            # decodes pipes with the locale code page, where 0xff is a valid character.
            assert 'tool said' in result
            assert 'done' in result


# ---------------------------------------------------------------------------
# Test: server starts without error when project_path is not valid
# ---------------------------------------------------------------------------


class TestServerStartsOutsideProject:
    def test_no_fatal_error_when_project_path_invalid(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """start_mcp_server must not raise when project_path is not a valid project."""
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'not_a_project')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')

        ext = mod.action_extensions({}, str(invalid))
        callback = ext['actions']['mcp-server']['callback']
        fake_args = {'build_dir': str(invalid / 'build')}

        # Should not raise
        callback('mcp-server', ctx=None, args=fake_args)

        # MCPServer was still initialised
        assert mock_mcp.name == 'ESP-IDF'

    def test_tools_registered_even_when_project_path_invalid(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'not_a_project')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')

        tools, _ = _start_server(mcp_ext, mock_mcp, str(invalid))
        assert 'build_project' in tools
        assert 'set_target' in tools
        assert 'set_config_options' in tools
        assert 'flash_project' in tools
        assert 'clean_project' in tools
        assert 'monitor_device' in tools


# ---------------------------------------------------------------------------
# Tests: resources use resolve_default_project_dir
# ---------------------------------------------------------------------------


class TestGetProjectStatus:
    def test_returns_error_json_when_no_valid_dir(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        _, resources = _start_server(mcp_ext, mock_mcp, str(invalid))

        result = json.loads(resources['project://status']())
        assert 'error' in result
        assert 'idf_version' in result

    def test_returns_status_when_valid_project(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        _, resources = _start_server(mcp_ext, mock_mcp, str(proj))

        result = json.loads(resources['project://status']())
        assert result['project_path'] == str(proj)
        assert result['target'] == 'esp32'
        assert 'error' not in result

    def test_uses_env_var_when_project_path_invalid(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        env_proj = _make_valid_project(tmp_path / 'env_proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', str(env_proj))
        _, resources = _start_server(mcp_ext, mock_mcp, str(invalid))

        result = json.loads(resources['project://status']())
        assert result['project_path'] == str(env_proj)
        assert 'error' not in result


class TestGetProjectConfig:
    def test_returns_error_json_when_no_valid_dir(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        invalid = _make_invalid_project(tmp_path / 'bad')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        _, resources = _start_server(mcp_ext, mock_mcp, str(invalid))

        result = json.loads(resources['project://config']())
        assert 'error' in result

    def test_returns_no_build_dir_when_build_missing(
        self, tmp_path: Path, mcp_ext: tuple[types.ModuleType, _MockMCPServer], monkeypatch: pytest.MonkeyPatch
    ) -> None:
        mod, mock_mcp = mcp_ext
        proj = _make_valid_project(tmp_path / 'proj')
        monkeypatch.setenv('IDF_MCP_WORKSPACE_FOLDER', '')
        _, resources = _start_server(mcp_ext, mock_mcp, str(proj))

        # build/ does not exist → build_dir_exists: False
        result = json.loads(resources['project://config']())
        assert result.get('build_dir_exists') is False
