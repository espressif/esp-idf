| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# Using ESP-IDF from Another Build System

This example builds ESP-IDF as a library with CMake and exports it, so that another build system can compile an application and link it with ESP-IDF. The application in `app/` is built with GNU Make, CMake or Meson.

## How it works

`CMakeLists.txt` creates a library with `idf_build_library()` and exports it twice with `idf_export_library()`. The first export writes these files to `build/export/idf_lib`:

- `c.rsp`, `cxx.rsp`, `asm.rsp`: compile flags for C, C++ and assembly sources as GCC response files.
- `link.rsp`: the link line as a GCC response file.
- `idf_lib.pc`: a pkg-config file. `Libs` is `@link.rsp`. Variables hold the compilers and the compile response files, see [Building the application with GNU Make](#building-the-application-with-gnu-make).
- `idf_libConfig.cmake`, `toolchain.cmake`: a CMake package and a toolchain file with the compilers and the toolchain flags, see [Building the application with CMake](#building-the-application-with-cmake).
- `meson.ini`: a Meson machine file with the compilers, the compile response files and the pkg-config path, see [Building the application with Meson](#building-the-application-with-meson).

These files refer to ESP-IDF and to the build directory. The second export uses `STANDALONE` and writes the same files to `build/export/idf_lib_standalone`. It also copies the header files, the archives and the linker scripts there. Each file goes into a directory with the name of its component, for example `build/export/idf_lib_standalone/freertos/libfreertos.a`, and `sdkconfig.h` goes into `config/`. The response files refer to the copies relative to `build/export/idf_lib_standalone`. This directory can be moved to another place or another machine and used without ESP-IDF. The toolchain must be in `PATH`.

The export reads the compile flags and the link line from the CMake File API. With CMake 3.27 or newer, `idf_export_library()` requests the File API reply for the current CMake run. Older CMake reads the File API query files only when it starts, so the query file must exist before the first run. To create it:

```
mkdir -p build/.cmake/api/v1/query/client-esp-idf
touch build/.cmake/api/v1/query/client-esp-idf/codemodel-v2
```

Without the file, the first CMake run creates it and stops with an error that asks to run CMake again.

## How to build

Build ESP-IDF and the exports:

```
cmake -G Ninja -B build -DIDF_TARGET=esp32c3
cmake --build build
```

Then build the application with one of the build systems below. Each of them builds into its own directory in `app/build/`.

## Building the application with GNU Make

`app/Makefile` gets the compilers and the flags with `pkg-config`. It compiles `main.c` with `@c.rsp`, and links `app.elf` with the C++ compiler and `@link.rsp`, as ESP-IDF does:

```
make -C app
```

The result is `app/build/make/app.elf`. To build it from the standalone export instead, for example from a moved copy of `build/export/idf_lib_standalone`, remove the build directory and pass the standalone export directory:

```
make -C app clean
make -C app IDF_EXPORT=../build/export/idf_lib_standalone
```

For the standalone export, `pkg-config --cflags` gives `-iprefix<dir>/`, which must come before `@c.rsp`, and `pkg-config --libs` gives `-L<dir>`.

## Building the application with CMake

`app/CMakeLists.txt` builds the same application with CMake. It gets the library with `find_package(idf_lib CONFIG REQUIRED)` and links the target `idf_lib::idf_lib`, which has the include directories, the defines, the options and the link items of the library. Configure it with the toolchain file and the package directory of the export:

```
cmake -G Ninja -S app -B app/build/cmake -DCMAKE_TOOLCHAIN_FILE=$PWD/build/export/idf_lib/toolchain.cmake -Didf_lib_DIR=$PWD/build/export/idf_lib
cmake --build app/build/cmake
```

The result is `app/build/cmake/app.elf`. To build it from the standalone export instead, for example from a moved copy of `build/export/idf_lib_standalone`, remove the build directory and pass the toolchain file and the package directory of the standalone export:

```
rm -rf app/build/cmake
cmake -G Ninja -S app -B app/build/cmake -DCMAKE_TOOLCHAIN_FILE=$PWD/build/export/idf_lib_standalone/toolchain.cmake -Didf_lib_DIR=$PWD/build/export/idf_lib_standalone
cmake --build app/build/cmake
```

The toolchain file also sets the toolchain flags of ESP-IDF, for example `-march`, so they apply to all code of the project. With `CXX` in `project()`, CMake links with the C++ compiler, as ESP-IDF does.

## Building the application with Meson

`app/meson.build` builds the same application with Meson. It gets the library with `dependency('idf_lib')` and links with the C++ compiler (`link_language: 'cpp'`), as ESP-IDF does. The machine file `meson.ini` from the export has the compilers, the compile response files in `c_args` and `cpp_args`, and the pkg-config path:

```
meson setup app/build/meson app --cross-file build/export/idf_lib/meson.ini
meson compile -C app/build/meson
```

The result is `app/build/meson/app.elf`. To build it from the standalone export instead, for example from a moved copy of `build/export/idf_lib_standalone`, remove the build directory and pass the machine file of the standalone export:

```
rm -rf app/build/meson
meson setup app/build/meson app --cross-file build/export/idf_lib_standalone/meson.ini
meson compile -C app/build/meson
```

The machine file of the standalone export refers to its own directory, so it needs Meson 1.3.0 or newer. For the linux target, pass the machine file with `--native-file` instead of `--cross-file`.

Making a binary image from `app.elf` and flashing it is not part of this example.
