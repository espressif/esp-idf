# Build the application with CMake. The toolchain file and the CMake package
# come from the export, see README.md.
cmake_minimum_required(VERSION 3.22)
project(app C CXX)
find_package(idf_lib CONFIG REQUIRED)
add_executable(app.elf main.c)
target_link_libraries(app.elf PRIVATE idf_lib::idf_lib)
