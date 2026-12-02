# A CMake project that builds ESP-IDF as a library and exports it, so that
# another build system can compile an application and link it with ESP-IDF.
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmakev2/idf.cmake)
project(idf_export C CXX ASM)

idf_project_init()

# Bundle the components that the application uses, and their dependencies,
# into one library. Without COMPONENTS, the library has all discovered
# components.
idf_build_library(idf_lib COMPONENTS esp_system freertos log)

# Write the compile flags, the link line, a pkg-config file, a CMake package and
# a Meson machine file to build/export/idf_lib.
idf_export_library(idf_lib)

# Export the library again as a standalone directory in
# build/export/idf_lib_standalone. It also has the headers, the archives and
# the linker scripts, so it can be moved and used without ESP-IDF.
idf_export_library(idf_lib DESTINATION ${CMAKE_BINARY_DIR}/export/idf_lib_standalone STANDALONE)
