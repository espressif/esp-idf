# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Write the files that another build system needs to use an ESP-IDF library.

The target that idf_export_library() creates runs this script. main() does
four steps:

1. read_export(): read the compile commands and the link command of the probe
   executable from the CMake File API reply. The probe is an executable that
   links the library.
2. Standalone.convert(), only for a standalone export: copy the header files,
   the linker scripts and the archives into the export directory, and make the
   commands refer to the copies.
3. Create the content of the exported files from the commands:

       c.rsp, cxx.rsp, asm.rsp    response_files()        compile flags for GCC
       link.rsp                   response_files()        link line for GCC
       <library>.pc               pkg_config()            pkg-config file
       <library>Config.cmake      cmake_package()         CMake package
       toolchain.cmake            cmake_toolchain()       CMake toolchain file
       meson.ini                  meson_machine_file()    Meson machine file

4. write() and remove_old_files(): write the files whose content changed, and
   delete the files that the last export wrote and this one does not.
"""

import glob
import json
import os
import posixpath
import re
import shlex
import shutil
import subprocess
from dataclasses import dataclass
from types import SimpleNamespace
from typing import Any
from typing import NamedTuple

import rich_click as click
from esp_pylib.excepthook import install_exception_reporting
from esp_pylib.logger import log
from rich.markup import escape

HEADER_EXTENSIONS = ('.h', '.hpp', '.hh', '.hxx', '.inc')
INCLUDE_DIRECTIVE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)
COMPILE_RESPONSE_FILES = {'C': 'c.rsp', 'CXX': 'cxx.rsp', 'ASM': 'asm.rsp'}


@dataclass
class IncludeDir:
    """An include directory in a compile command."""

    path: str
    system: bool


@dataclass
class CompileCommand:
    """The command that compiles the source files of one language."""

    defines: list[str]
    include_dirs: list[IncludeDir]
    # The other arguments, without the toolchain flags, which are in
    # Export.toolchain_flags. There is one list for each File API fragment,
    # because the arguments of a fragment belong together, for example
    # ['-include', 'config.h'].
    options: list[list[str]]


@dataclass
class Archive:
    """An archive in the link command."""

    path: str


@dataclass
class LinkCommand:
    """The command that links an executable with the library."""

    # The compiler of this language links, for example CXX.
    language: str
    # The flags and the -L options, without the toolchain flags, which are in
    # Export.toolchain_flags. As in the link rule of CMake, the flags of the
    # link language, for example -g for Debug, are before the link options.
    language_flags: list[str]
    options: list[str]
    # The items after the object files. An item is an archive, or a list of
    # arguments that belong together, for example ['-u', 'app_main'].
    libraries: list[Archive | list[str]]


@dataclass
class Export:
    """The data of an export. Step 1 reads it, step 2 changes it and step 3 uses it."""

    # The name of the library and the absolute path of the export directory.
    library: str
    directory: str
    # The ESP-IDF version for pkg-config, for example 6.3.0, and IDF_VER, for
    # example v6.3-dev-476-gd7f27228c2e0.
    version: str
    idf_ver: str
    # CMAKE_SYSTEM_NAME, IDF_TARGET_ARCH and IDF_TARGET. They are set only if
    # ESP-IDF cross compiles, so not for the linux target.
    system_name: str | None
    arch: str | None
    cpu: str | None
    # The compiler of each language: C, CXX and ASM.
    compilers: dict[str, str]
    # The toolchain flags from --flags: the CMake variables CMAKE_<LANG>_FLAGS
    # and CMAKE_EXE_LINKER_FLAGS with their values, in the quoting of the
    # native shell. For example, the value of CMAKE_C_FLAGS is
    # @"<build>/toolchain/cflags", a response file with -march and other
    # flags. The commands do not have these flags. strip_toolchain_flags()
    # explains why.
    toolchain_flags: dict[str, str]
    # The compile command of each language: C, CXX and ASM.
    compile_commands: dict[str, CompileCommand]
    link_command: LinkCommand
    # Step 2 sets it. Then all paths are relative to the export directory.
    standalone: bool = False


@click.command(
    context_settings={'help_option_names': ['-h', '--help']},
    help='Write the files that another build system needs to use an ESP-IDF library.',
)
@click.option('--build-dir', required=True)
@click.option('--probe', required=True)
@click.option('--library', required=True)
@click.option('--version', required=True, help='version for pkg-config, for example 6.3.0')
@click.option('--idf-ver', required=True, help='IDF_VER, for example v6.3-dev-476-gd7f27228c2e0')
@click.option('--compiler', multiple=True, help='LANG=PATH')
@click.option('--flags', multiple=True, help='LANG=CMAKE_<LANG>_FLAGS or LINK=CMAKE_EXE_LINKER_FLAGS')
@click.option('--system-name', help='CMAKE_SYSTEM_NAME for the toolchain file, when cross compiling')
@click.option('--arch', help='IDF_TARGET_ARCH for the Meson machine file, when cross compiling')
@click.option('--cpu', help='IDF_TARGET for the Meson machine file, when cross compiling')
@click.option('--output-dir', required=True)
@click.option('--standalone', is_flag=True, help='copy the files that the flags refer to')
@click.option('--roots', help='file with NAME=PATH lines, the roots for the copied files')
@click.option('--file-list', required=True, help='JSON file with the files that the last export wrote')
def main(**options: Any) -> None:
    cli = SimpleNamespace(**options)
    export_dir = os.path.abspath(cli.output_dir)
    os.makedirs(export_dir, exist_ok=True)
    last_files = read_file_list(cli.file_list, export_dir)

    # Step 1: read the commands.
    export = read_export(cli, export_dir)

    # Step 2: copy the files of a standalone export.
    copies: dict[str, Source] = {}
    if cli.standalone:
        standalone = Standalone(export_dir, read_roots(cli.roots), last_files)
        standalone.convert(export)
        copies = standalone.copies

    # Step 3: create the content of the exported files.
    contents = {name: format_response_file(args) for name, args in response_files(export).items()}
    contents[f'{export.library}.pc'] = pkg_config(export)
    contents[f'{export.library}Config.cmake'] = cmake_package(export)
    contents['toolchain.cmake'] = cmake_toolchain(export)
    contents['meson.ini'] = meson_machine_file(export)

    # Step 4: write the files and delete the old ones. The file list has all
    # files of this export. A copied file has its source as the value.
    for name, content in contents.items():
        write(os.path.join(export_dir, name), content)
    files: dict[str, Source | None] = {name: None for name in contents}
    files.update(copies)
    remove_old_files(export_dir, last_files, files)
    write(cli.file_list, json.dumps({'output_dir': export_dir, 'files': files}, indent=4) + '\n')


def read_export(cli: SimpleNamespace, export_dir: str) -> Export:
    toolchain_flags = read_toolchain_flags(cli.flags)
    probe = load_probe(cli.build_dir, cli.probe)
    return Export(
        library=cli.library,
        directory=export_dir,
        version=cli.version,
        idf_ver=cli.idf_ver,
        system_name=cli.system_name,
        arch=cli.arch,
        cpu=cli.cpu,
        compilers=dict(compiler.split('=', 1) for compiler in cli.compiler),
        toolchain_flags=toolchain_flags,
        compile_commands={
            group['language']: read_compile_command(group, toolchain_flags) for group in probe['compileGroups']
        },
        link_command=read_link_command(probe['link'], cli.build_dir, toolchain_flags),
    )


def read_toolchain_flags(flags: tuple[str, ...]) -> dict[str, str]:
    """Return the CMake variables with toolchain flags and their values, from the --flags arguments."""
    toolchain_flags = {}
    for flag in flags:
        key, value = flag.split('=', 1)
        if value.strip():
            variable = 'CMAKE_EXE_LINKER_FLAGS' if key == 'LINK' else f'CMAKE_{key}_FLAGS'
            toolchain_flags[variable] = value.strip()
    return toolchain_flags


def load_probe(build_dir: str, probe: str) -> dict[str, Any]:
    """Return the File API target object of the probe executable."""
    reply_dir = os.path.join(build_dir, '.cmake', 'api', 'v1', 'reply')
    for target in codemodel_targets(reply_dir):
        if target['name'] == probe:
            return dict(read_json(os.path.join(reply_dir, target['jsonFile'])))
    log.die(f'Target {escape(probe)} is not in the CMake File API reply in {escape(reply_dir)}. Run CMake again.')


def codemodel_targets(reply_dir: str) -> list[dict[str, Any]]:
    """Return the targets in the codemodel reply. The list is empty if there is no reply."""
    # The index file with the largest name is the current one.
    indexes = sorted(glob.glob(os.path.join(reply_dir, 'index-*.json')))
    if not indexes:
        return []
    for reply in read_json(indexes[-1])['objects']:
        if reply['kind'] == 'codemodel':
            codemodel = read_json(os.path.join(reply_dir, reply['jsonFile']))
            return list(codemodel['configurations'][0]['targets'])
    return []


def read_compile_command(group: dict[str, Any], toolchain_flags: dict[str, str]) -> CompileCommand:
    """Read the compile command of one language from a File API compile group."""
    options = []
    for fragment in group.get('compileCommandFragments', []):
        _, rest = strip_toolchain_flags(fragment['fragment'], toolchain_flags)
        args = split_command_line(rest)
        if args:
            options.append(args)
    return CompileCommand(
        defines=[define['define'] for define in group.get('defines', [])],
        include_dirs=[
            IncludeDir(include['path'], include.get('isSystem', False)) for include in group.get('includes', [])
        ],
        options=options,
    )


def read_link_command(link: dict[str, Any], build_dir: str, toolchain_flags: dict[str, str]) -> LinkCommand:
    """Read the link command from the File API link object.

    The fragments with the role "libraries" are the items after the object
    files. The other fragments are flags and -L options.
    """
    language_flags: list[str] = []
    options: list[str] = []
    libraries: list[Archive | list[str]] = []
    for fragment in link['commandFragments']:
        if fragment['role'] != 'libraries':
            variable, rest = strip_toolchain_flags(fragment['fragment'], toolchain_flags)
            if variable == f'CMAKE_{link["language"]}_FLAGS':
                language_flags += split_command_line(rest)
            else:
                options += split_command_line(rest)
            continue
        args = split_command_line(fragment['fragment'])
        if len(args) == 1 and not args[0].startswith('-'):
            # An archive that the project builds is relative to the build
            # directory.
            libraries.append(Archive(os.path.join(build_dir, args[0])))
        else:
            libraries.append(args)
    return LinkCommand(link['language'], language_flags, options, libraries)


def strip_toolchain_flags(fragment: str, toolchain_flags: dict[str, str]) -> tuple[str | None, str]:
    """Remove the toolchain flags from the start of a File API fragment.

    The options must not have the toolchain flags. cmake_toolchain() puts them
    in CMAKE_<LANG>_FLAGS_INIT, so the consumer adds them to all its targets.
    If the CMake package had them too, a target that links it would get them
    twice, and GCC fails when it reads -specs=picolibc.specs twice.
    response_files() adds them back with toolchain_args().

    CMake puts the whole value of the variable at the start of one fragment,
    and adds other flags after it, for example -g of CMAKE_C_FLAGS_DEBUG. They
    stay in the rest. The values come from build.cmake with --flags, so the
    start must be the same text, or nothing is removed.

    Return the CMake variable of the removed flags, or None, and the rest of
    the fragment. read_link_command() uses the variable to find the flags of
    the link language.
    """
    fragment = fragment.strip()
    for variable, flags in toolchain_flags.items():
        if fragment == flags or fragment.startswith(flags + ' '):
            return variable, fragment[len(flags) :].strip()
    return None, fragment


def read_roots(path: str) -> list[tuple[str, str]]:
    """Read the roots of a standalone export from a file with NAME=PATH lines."""
    roots = []
    for line in read_text(path).splitlines():
        if line:
            name, root = line.split('=', 1)
            roots.append((name, os.path.normpath(root)))
    return roots


class Source(NamedTuple):
    """The source of a copied file. The copy is current while these values stay the same."""

    path: str
    mtime_ns: int
    size: int


class Standalone:
    """Make an export standalone, so that it needs no file of ESP-IDF or of the build directory.

    convert() copies the files that the commands refer to into the export
    directory, and makes the commands refer to the copies.

    A copy keeps the path of its source relative to the most specific root. A
    root is a directory with a name. For example, the build directory of the
    freertos component is a root with the name freertos, so the copy of its
    archive is freertos/libfreertos.a.
    """

    def __init__(self, export_dir: str, roots: list[tuple[str, str]], last_files: dict[str, Any]) -> None:
        self.export_dir = export_dir
        # The most specific root has the longest path, so it is first.
        self.roots = sorted(roots, key=lambda root: len(root[1]), reverse=True)
        self.last_files = last_files
        # The copied files: the path in the export directory and the source.
        self.copies: dict[str, Source] = {}
        # The -L directories of the link command.
        self.library_dirs: list[str] = []

    def convert(self, export: Export) -> None:
        export.standalone = True
        self.convert_toolchain(export)
        self.convert_compile_commands(export.compile_commands)
        self.convert_link_command(export.link_command)
        self.check(export)

    def convert_toolchain(self, export: Export) -> None:
        # The compilers must be in PATH.
        export.compilers = {language: os.path.basename(compiler) for language, compiler in export.compilers.items()}
        # The response files of the toolchain flags are not copied. Their
        # content replaces them, in the quoting of the native shell.
        for variable, flags in export.toolchain_flags.items():
            args = expand_response_files(split_command_line(flags))
            export.toolchain_flags[variable] = subprocess.list2cmdline(args) if os.name == 'nt' else shlex.join(args)

    def convert_compile_commands(self, commands: dict[str, CompileCommand]) -> None:
        # The languages have the same include directories. Copy each one once.
        include_dirs: list[str] = []
        for command in commands.values():
            for include_dir in command.include_dirs:
                path = os.path.abspath(include_dir.path)
                if path not in include_dirs:
                    include_dirs.append(path)
        self.copy_headers(include_dirs)

        for command in commands.values():
            for include_dir in command.include_dirs:
                include_dir.path = self.path(include_dir.path)
            command.options = [expand_response_files(args) for args in command.options]

    def copy_headers(self, include_dirs: list[str]) -> None:
        """Copy the header files in the include directories, and the files that they include."""
        pending = []
        for include_dir in include_dirs:
            # The directory must exist also without header files. CMake checks
            # the include directories of an imported target.
            os.makedirs(os.path.join(self.export_dir, self.path(include_dir)), exist_ok=True)
            for directory, subdirs, names in os.walk(include_dir):
                # The export directory can be in an include directory, for
                # example in the build directory. Do not copy it into itself.
                subdirs[:] = [name for name in subdirs if os.path.join(directory, name) != self.export_dir]
                pending += [os.path.join(directory, name) for name in names if name.endswith(HEADER_EXTENSIONS)]

        done = set()
        while pending:
            file = os.path.normpath(pending.pop())
            if file not in done:
                done.add(file)
                self.copy(file)
                pending += self.included_files(file, include_dirs)

    def included_files(self, file: str, include_dirs: list[str]) -> list[str]:
        """Return the files that a file includes and that are not header files in an include directory.

        copy_headers() copies all header files in the include directories.
        This function finds the other files: a file outside the include
        directories, and a file without a header extension. For example, GCC
        finds the include "../adc_continuous_internal.h" in
        esp_adc/include/esp_private/adc_dma.h as
        esp_adc/adc_continuous_internal.h.
        """
        files = []
        for delimiter, name in INCLUDE_DIRECTIVE.findall(read_text(file, errors='ignore')):
            # GCC looks for a quoted include in the directory of the current
            # file first.
            search_dirs = [os.path.dirname(file)] if delimiter == '"' else []
            # Then it looks in the include directories. Only a name with ".."
            # or without a header extension can be a file that is not copied.
            if '..' in name or not name.endswith(HEADER_EXTENSIONS):
                search_dirs += include_dirs
            for search_dir in search_dirs:
                path = os.path.join(search_dir, name)
                if os.path.isfile(path):
                    files.append(path)
        return files

    def convert_link_command(self, link: LinkCommand) -> None:
        # A -L option can be before or after the object files.
        args = link.language_flags + link.options
        for item in link.libraries:
            if not isinstance(item, Archive):
                args += item
        self.library_dirs = library_dirs(expand_response_files(args))
        link.language_flags = self.convert_link_args(link.language_flags)
        link.options = self.convert_link_args(link.options)
        link.libraries = [self.convert_library(item) for item in link.libraries]

    def convert_link_args(self, args: list[str]) -> list[str]:
        """Copy the files in the arguments of the link command, and refer to the copies.

        The consumer passes -L<export directory>. The linker finds the copied
        linker scripts and archives by their paths relative to it. So the -L
        options of the ESP-IDF build are removed.
        """
        converted = []
        remaining = iter(expand_response_files(args))
        for arg in remaining:
            if arg == '-L':
                # The directory is the next argument.
                next(remaining)
            elif arg.startswith('-L'):
                continue
            elif arg == '-T':
                # The linker script is the next argument.
                converted += ['-T', self.copy(next(remaining))]
            elif arg.startswith('-Wl,-T,'):
                converted.append('-Wl,-T,' + self.copy(arg.removeprefix('-Wl,-T,')))
            elif arg.startswith('-l'):
                library = self.find_library(arg)
                if library:
                    arg = '-l:' + self.copy(library)
                converted.append(arg)
            elif os.path.isabs(arg):
                converted.append('-l:' + self.copy(arg))
            else:
                converted.append(arg)
        return converted

    def convert_library(self, item: Archive | list[str]) -> Archive | list[str]:
        """Copy the files of an item after the object files, and refer to the copies."""
        if isinstance(item, Archive):
            return Archive(self.copy(item.path))
        if len(item) == 1 and item[0].startswith('-l'):
            # A library in a -L directory of the ESP-IDF build is an archive
            # of the export.
            library = self.find_library(item[0])
            if library:
                return Archive(self.copy(library))
        return self.convert_link_args(item)

    def find_library(self, arg: str) -> str | None:
        """Return the file of a -l<name> or -l:<file> argument, if it is in a -L directory.

        Toolchain libraries, for example -lc, are not in these directories.
        """
        if arg.startswith('-l:'):
            name = arg.removeprefix('-l:')
        else:
            name = 'lib' + arg.removeprefix('-l') + '.a'
        for library_dir in self.library_dirs:
            path = os.path.join(library_dir, name)
            if os.path.isfile(path):
                return path
        return None

    def check(self, export: Export) -> None:
        """Stop if an argument still refers to a file in one of the roots.

        A prefix map only changes the file names in __FILE__ and in the debug
        information, so it can stay.
        """
        for args in response_files(export).values():
            for arg in args:
                if 'prefix-map=' not in arg and any(root in arg for _, root in self.roots):
                    log.die(f'Cannot make {escape(repr(arg))} relative to the export directory.')

    def copy(self, source: str) -> str:
        """Copy a file into the export directory. Return the path of the copy, relative to that directory."""
        source = os.path.abspath(source)
        path = self.path(source)
        other = self.copies.get(path)
        if other:
            # The directory and the build directory of a component have the
            # same name, so two files can have the same path.
            if other.path != source:
                log.die(f'Both {escape(other.path)} and {escape(source)} would be copied to {escape(path)}.')
            return path

        stat = os.stat(source)
        self.copies[path] = Source(source, stat.st_mtime_ns, stat.st_size)
        destination = os.path.join(self.export_dir, path)
        # Copy a file only when its source changed since the last export. The
        # copy gets a new mtime, so that other build systems rebuild.
        if not os.path.exists(destination) or self.last_files.get(path) != list(self.copies[path]):
            os.makedirs(os.path.dirname(destination), exist_ok=True)
            shutil.copyfile(source, destination)
        return path

    def path(self, source: str) -> str:
        """Return the path of the copy of a file or directory, relative to the export directory.

        The path has forward slashes on all systems, as the exported files need.
        """
        source = os.path.abspath(source)
        for name, root in self.roots:
            if source == root or source.startswith(root + os.sep):
                relative = os.path.relpath(source, root).replace(os.sep, '/')
                # normpath() removes the "." of the root itself.
                return posixpath.normpath(posixpath.join(name, relative))
        # A file outside all roots keeps its absolute path, in ext/.
        drive, tail = os.path.splitdrive(source)
        return posixpath.join('ext', drive.rstrip(':'), tail.lstrip(os.sep).replace(os.sep, '/'))


def library_dirs(args: list[str]) -> list[str]:
    """Return the directories of the -L options in the arguments of a link command."""
    directories = []
    for index, arg in enumerate(args):
        if arg == '-L':
            directories.append(args[index + 1])
        elif arg.startswith('-L'):
            directories.append(arg.removeprefix('-L'))
    return directories


def response_files(export: Export) -> dict[str, list[str]]:
    """Return the arguments in each response file."""
    files = {COMPILE_RESPONSE_FILES[language]: compile_args(export, language) for language in export.compile_commands}
    files['link.rsp'] = link_args(export)
    return files


def compile_args(export: Export, language: str) -> list[str]:
    """Return the arguments that compile a source file of a language.

    They have the order of the CMake compile rule: defines, include
    directories, flags.
    """
    command = export.compile_commands[language]
    args = ['-D' + define for define in command.defines]
    for include_dir in command.include_dirs:
        if export.standalone:
            # The consumer passes -iprefix<export directory>/. GCC has no such
            # form of -isystem, so a system include directory becomes a normal
            # one.
            args += ['-iwithprefixbefore', include_dir.path]
        elif include_dir.system:
            args += ['-isystem', include_dir.path]
        else:
            args.append('-I' + include_dir.path)
    args += toolchain_args(export, f'CMAKE_{language}_FLAGS')
    for options in command.options:
        args += options
    return args


def link_args(export: Export) -> list[str]:
    """Return the arguments that link an executable. The consumer puts them after the object files."""
    link = export.link_command
    args = toolchain_args(export, f'CMAKE_{link.language}_FLAGS') + link.language_flags
    args += toolchain_args(export, 'CMAKE_EXE_LINKER_FLAGS') + link.options
    for item in link.libraries:
        if not isinstance(item, Archive):
            args += item
        elif export.standalone:
            # The consumer passes -L<export directory>. The linker finds the
            # copied archive by its path relative to it.
            args.append('-l:' + item.path)
        else:
            args.append(item.path)
    return args


def toolchain_args(export: Export, variable: str) -> list[str]:
    """Return the toolchain flags in a CMake variable as a list of arguments."""
    return split_command_line(export.toolchain_flags.get(variable, ''))


def pkg_config(export: Export) -> str:
    """Return the pkg-config file. Its variables have the compilers and the compile response files."""
    lines = [
        f'Name: {export.library}',
        f'Description: ESP-IDF library {export.library}',
        f'Version: {export.version}',
        f'cc={export.compilers["C"]}',
        f'cxx={export.compilers["CXX"]}',
        f'asm={export.compilers["ASM"]}',
        'c_rsp=${pcfiledir}/c.rsp',
        'cxx_rsp=${pcfiledir}/cxx.rsp',
        'asm_rsp=${pcfiledir}/asm.rsp',
        f'idf_ver={export.idf_ver}',
    ]
    if export.standalone:
        lines += ['Cflags: -iprefix${pcfiledir}/', 'Libs: -L${pcfiledir} @${pcfiledir}/link.rsp']
    else:
        lines.append('Libs: @${pcfiledir}/link.rsp')
    return '\n'.join(lines) + '\n'


def cmake_package(export: Export) -> str:
    """Return the CMake package for find_package(<library> CONFIG).

    The package has the imported target <library>::<library> with the compile
    and link properties of the probe, without the toolchain flags, which are in
    toolchain.cmake:

        if(NOT TARGET idf_lib::idf_lib)
            ...
            add_library(idf_lib::idf_lib INTERFACE IMPORTED)
            set_property(TARGET idf_lib::idf_lib PROPERTY INTERFACE_COMPILE_DEFINITIONS
                "ESP_PLATFORM"
                ...
            )
            ...
        endif()
    """
    library = export.library
    link = export.link_command

    # CMake takes the link language from a STATIC IMPORTED library, but not
    # from an INTERFACE IMPORTED library. So the first archive is the target
    # <library>::link_language with the link language of the probe. Then CMake
    # links with the same compiler as ESP-IDF.
    link_libraries = cmake_link_libraries(export)
    first_archive = next(index for index, item in enumerate(link.libraries) if isinstance(item, Archive))
    link_language_location = link_libraries[first_archive]
    link_libraries[first_archive] = f'{library}::link_language'

    properties = {
        **cmake_compile_properties(export),
        'INTERFACE_LINK_OPTIONS': cmake_link_options(export),
        'INTERFACE_LINK_LIBRARIES': link_libraries,
    }

    lines = [
        f'if(NOT TARGET {library}::{library})',
        # Without the language in the project, CMake links with another compiler.
        '    get_property(languages GLOBAL PROPERTY ENABLED_LANGUAGES)',
        f'    if(NOT "{link.language}" IN_LIST languages)',
        f'        message(WARNING "{library} links with the {link.language} compiler, as ESP-IDF does. '
        f'Add {link.language} to project().")',
        '    endif()',
        f'    add_library({library}::link_language STATIC IMPORTED)',
        f'    set_target_properties({library}::link_language PROPERTIES',
        f'        IMPORTED_LOCATION "{cmake_quote(link_language_location)}"',
        f'        IMPORTED_LINK_INTERFACE_LANGUAGES {link.language})',
        f'    add_library({library}::{library} INTERFACE IMPORTED)',
    ]
    for name, values in properties.items():
        if values:
            lines.append(f'    set_property(TARGET {library}::{library} PROPERTY {name}')
            lines += [f'        "{cmake_quote(value)}"' for value in values]
            lines.append('    )')
    lines.append('endif()')
    return '\n'.join(lines) + '\n'


def cmake_compile_properties(export: Export) -> dict[str, list[str]]:
    """Return the compile properties of the imported target."""
    defines: dict[str, list[str]] = {}
    include_dirs: dict[str, list[str]] = {}
    system_include_dirs: dict[str, list[str]] = {}
    options: dict[str, list[str]] = {}
    for language, command in export.compile_commands.items():
        defines[language] = command.defines
        # CMake uses only the directories in INTERFACE_INCLUDE_DIRECTORIES.
        # The SYSTEM property marks some of them as system directories.
        include_dirs[language] = [cmake_path(export, include_dir.path) for include_dir in command.include_dirs]
        system_include_dirs[language] = [
            cmake_path(export, include_dir.path) for include_dir in command.include_dirs if include_dir.system
        ]
        # CMake removes duplicate options, so a fragment with more arguments
        # stays one item.
        options[language] = [args[0] if len(args) == 1 else 'SHELL:' + shlex.join(args) for args in command.options]
    return {
        'INTERFACE_COMPILE_DEFINITIONS': cmake_merge_languages(defines),
        'INTERFACE_INCLUDE_DIRECTORIES': cmake_merge_languages(include_dirs),
        'INTERFACE_SYSTEM_INCLUDE_DIRECTORIES': cmake_merge_languages(system_include_dirs),
        'INTERFACE_COMPILE_OPTIONS': cmake_merge_languages(options),
    }


def cmake_merge_languages(values: dict[str, list[str]]) -> list[str]:
    """Return the values of a property of the imported target, from its values for each language.

    If all languages have the same values, they are used as they are.
    Otherwise each value gets a condition for its language. In ESP-IDF, only
    the options are different.
    """
    first = list(values.values())[0]
    if all(language_values == first for language_values in values.values()):
        return first
    return [
        f'$<$<COMPILE_LANGUAGE:{language}>:{value.replace(">", "$<ANGLE-R>").replace(",", "$<COMMA>")}>'
        for language, language_values in values.items()
        for value in language_values
    ]


def cmake_link_options(export: Export) -> list[str]:
    """Return the link options of the imported target: the arguments before the object files."""
    options: list[str] = []
    if export.standalone:
        # As for link.rsp, the linker finds the copied linker scripts and
        # archives in the export directory.
        options.append('-L${CMAKE_CURRENT_LIST_DIR}')
    for arg in export.link_command.language_flags + export.link_command.options:
        if options and options[-1] == '-T':
            # One item for -T and its linker script, because CMake removes
            # duplicate options.
            options[-1] += arg
        else:
            options.append(arg)
    return options


def cmake_link_libraries(export: Export) -> list[str]:
    """Return the link libraries of the imported target: the items after the object files.

    As in the File API reply, each fragment is one item, for example
    "-u app_main".
    """
    libraries = []
    for item in export.link_command.libraries:
        if isinstance(item, Archive):
            libraries.append(cmake_path(export, item.path))
        else:
            libraries.append(shlex.join(item))
    return libraries


def cmake_path(export: Export, path: str) -> str:
    """Return a path for the CMake package. A standalone package refers to its own directory."""
    return '${CMAKE_CURRENT_LIST_DIR}/' + path if export.standalone else path


def cmake_toolchain(export: Export) -> str:
    """Return the CMake toolchain file with the compilers and the toolchain flags.

    In the toolchain file, the toolchain flags apply to all code of the
    project, not only to the code that uses the CMake package.
    """
    lines = []
    if export.system_name:
        lines.append(f'set(CMAKE_SYSTEM_NAME {export.system_name})')
    lines += [f'set(CMAKE_{language}_COMPILER "{compiler}")' for language, compiler in export.compilers.items()]
    # CMake adds the flags to the command line unchanged, so they keep the
    # quoting of the native shell.
    lines += [f'set({variable}_INIT "{cmake_quote(flags)}")' for variable, flags in export.toolchain_flags.items()]
    return '\n'.join(lines) + '\n'


def meson_machine_file(export: Export) -> str:
    """Return the Meson machine file with the compilers, the compile response files and the pkg-config path.

    pkg-config has one Cflags for all languages, and a C++ file must not get
    the C flags, for example -std=gnu23. So the compile response files are
    variables in the pkg-config file. dependency() does not read them, so
    they are in c_args and cpp_args.
    """
    # A standalone export refers to its own directory with @DIRNAME@. Its
    # response files need -iprefix<export directory>/ before them.
    directory = '@DIRNAME@' if export.standalone else export.directory
    iprefix = "'-iprefix' + export + '/', " if export.standalone else ''
    lines = [
        '[constants]',
        f'export = {meson_quote(directory)}',
        '',
        '[binaries]',
        f'c = {meson_quote(export.compilers["C"])}',
        f'cpp = {meson_quote(export.compilers["CXX"])}',
        "pkg-config = 'pkg-config'",
        '',
        '[built-in options]',
        f"c_args = [{iprefix}'@' + export / 'c.rsp']",
        f"cpp_args = [{iprefix}'@' + export / 'cxx.rsp']",
        'pkg_config_path = [export]',
    ]
    if export.standalone:
        # Meson drops the -L option in Libs of the pkg-config file.
        lines += ["c_link_args = ['-Wl,-L,' + export]", "cpp_link_args = ['-Wl,-L,' + export]"]
    if export.system_name:
        cpu_family = 'riscv32' if export.arch == 'riscv' else export.arch
        lines += [
            '',
            '[host_machine]',
            "system = 'none'",
            f"cpu_family = '{cpu_family}'",
            f"cpu = '{export.cpu}'",
            "endian = 'little'",
        ]
    return '\n'.join(lines) + '\n'


def read_file_list(path: str, export_dir: str) -> dict[str, Any]:
    """Return the files that the last export wrote to the export directory.

    The keys are the paths of the files, relative to the export directory. A
    copied file has its Source as the value. The other files have no value.
    """
    if not os.path.exists(path):
        return {}
    file_list = read_json(path)
    # The list is for another directory if DESTINATION changed.
    return dict(file_list['files']) if file_list['output_dir'] == export_dir else {}


def write(path: str, content: str) -> None:
    """Write a file. Keep it unchanged if the content is the same, so that other build systems do not rebuild."""
    if os.path.exists(path) and read_text(path) == content:
        return
    with open(path, 'w') as f:
        f.write(content)


def remove_old_files(export_dir: str, last_files: dict[str, Any], files: dict[str, Any]) -> None:
    """Delete the files that the last export wrote and this one does not, and the directories that become empty."""
    for name in sorted(last_files.keys() - files.keys()):
        path = os.path.normpath(os.path.join(export_dir, name))
        if not path.startswith(export_dir + os.sep) or not os.path.isfile(path):
            continue
        os.remove(path)
        parent = os.path.dirname(path)
        while parent != export_dir and not os.listdir(parent):
            os.rmdir(parent)
            parent = os.path.dirname(parent)


def read_json(path: str) -> Any:
    with open(path) as f:
        return json.load(f)


def read_text(path: str, errors: str | None = None) -> str:
    with open(path, errors=errors) as f:
        return f.read()


def split_command_line(text: str) -> list[str]:
    """Split a command line in the quoting of the native shell.

    The File API fragments and the toolchain flags have this quoting.
    """
    if os.name == 'nt':
        return split_windows_command_line(text)
    return shlex.split(text)


def split_windows_command_line(text: str) -> list[str]:
    """Split a Windows command line as CommandLineToArgvW does.

    A quote can start anywhere in an argument, for example
    @"C:/My Dir/cflags" from tools/cmake/toolchain.cmake. Backslashes escape
    only a quote. 2n backslashes and a quote give n backslashes and start or
    end a quoted part. 2n+1 backslashes and a quote give n backslashes and a
    quote.
    """
    args: list[str] = []
    arg = ''
    in_arg = False
    quoted = False
    backslashes = 0
    for c in text:
        if c == '\\':
            backslashes += 1
            in_arg = True
        elif c == '"':
            arg += '\\' * (backslashes // 2)
            if backslashes % 2:
                arg += '"'
            else:
                quoted = not quoted
            backslashes = 0
            in_arg = True
        else:
            arg += '\\' * backslashes
            backslashes = 0
            if c in ' \t' and not quoted:
                if in_arg:
                    args.append(arg)
                    arg = ''
                    in_arg = False
            else:
                arg += c
                in_arg = True
    arg += '\\' * backslashes
    if in_arg:
        args.append(arg)
    return args


def expand_response_files(args: list[str]) -> list[str]:
    """Replace each @file argument with the arguments in the file, as GCC does."""
    expanded: list[str] = []
    for arg in args:
        if arg.startswith('@') and os.path.isfile(arg[1:]):
            # A response file has the quoting of GCC on all systems.
            expanded += expand_response_files(shlex.split(read_text(arg[1:])))
        else:
            expanded.append(arg)
    return expanded


def format_response_file(args: list[str]) -> str:
    """Return the content of a GCC response file with one argument per line.

    GCC reads response files like a shell: white space separates arguments,
    double quotes group them and a backslash escapes the next character.
    """

    def quote(arg: str) -> str:
        if arg and not any(c in arg for c in ' \t"\'\\'):
            return arg
        return '"' + arg.replace('\\', '\\\\').replace('"', '\\"') + '"'

    return ''.join(quote(arg) + '\n' for arg in args)


def cmake_quote(value: str) -> str:
    """Return a value for a quoted CMake argument."""
    return value.replace('\\', '\\\\').replace('"', '\\"')


def meson_quote(value: str) -> str:
    """Return a string for a Meson machine file."""
    return "'" + value.replace('\\', '\\\\').replace("'", "\\'") + "'"


if __name__ == '__main__':
    install_exception_reporting()
    main()
