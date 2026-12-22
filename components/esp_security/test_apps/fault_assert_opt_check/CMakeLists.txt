# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
set(COMPONENTS main)

project(fault_assert_opt_check)

# Regression guard: fail the build if ESP_FAULT_ASSERT() gets optimized away.
idf_build_get_property(python PYTHON)
idf_build_get_property(elf EXECUTABLE)
add_custom_command(
    TARGET ${elf} POST_BUILD
    COMMAND ${python} "${CMAKE_CURRENT_SOURCE_DIR}/check_fault_asserts.py"
            "$<TARGET_FILE:${elf}>" "${CMAKE_OBJDUMP}" "${CMAKE_C_COMPILER_ID}"
    COMMENT "Verifying ESP_FAULT_ASSERT() survived optimization"
    VERBATIM)
