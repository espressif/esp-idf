cmake_minimum_required(VERSION 3.22)
# cmake_minimum_required() unsets the policies added after CMake 3.22, so CMP0135 set by
# tools/cmake/project.cmake does not reach the components added from this directory. See
# tools/cmake/project.cmake for what the policy changes.
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

if(CMAKE_CURRENT_LIST_DIR STREQUAL CMAKE_SOURCE_DIR)
    message(FATAL_ERROR "Current directory '${CMAKE_CURRENT_LIST_DIR}' is not buildable. "
    "Change directories to one of the example projects in '${CMAKE_CURRENT_LIST_DIR}/examples' and try again.")
endif()

project(esp-idf C CXX ASM)

# Variables compile_options, c_compile_options, cxx_compile_options, compile_definitions, link_options shall
# not be unset as they may already contain flags, set by toolchain-TARGET.cmake files.

# Add the following build specifications here, since these seem to be dependent
# on config values on the root Kconfig.

__init_compiler_options()

if(CONFIG_IDF_TOOLCHAIN_GCC)
    idf_toolchain_rerun_abi_detection()
endif()

idf_build_get_property(build_component_targets __BUILD_COMPONENT_TARGETS)

# Add each component as a subdirectory, processing each component's CMakeLists.txt
foreach(component_target ${build_component_targets})
    __component_get_property(dir ${component_target} COMPONENT_DIR)
    __component_get_property(_name ${component_target} COMPONENT_NAME)
    __component_get_property(prefix ${component_target} __PREFIX)
    __component_get_property(alias ${component_target} COMPONENT_ALIAS)
    set(COMPONENT_NAME ${_name})
    set(COMPONENT_DIR ${dir})
    set(COMPONENT_ALIAS ${alias})
    set(COMPONENT_PATH ${dir}) # for backward compatibility only, COMPONENT_DIR is preferred
    idf_build_get_property(build_prefix __PREFIX)
    set(__idf_component_context 1)
    if(NOT prefix STREQUAL build_prefix)
        add_subdirectory(${dir} ${prefix}_${_name})
    else()
        add_subdirectory(${dir} ${_name})
    endif()
    set(__idf_component_context 0)
endforeach()

__get_compile_time_lto_option(lto_compile_option)
if(lto_compile_option)
    include("${CMAKE_CURRENT_LIST_DIR}/tools/cmake/lto.cmake")
    idf_build_get_property(build_components BUILD_COMPONENTS)
    # Components whose object code is placed by a linker fragment (their own or
    # another component's) must not be compiled with LTO, otherwise the placement
    # stops matching. See tools/cmake/lto.cmake for details.
    __lto_collect_fragment_placed_components(lto_placed_components ${build_components})
    # For each component, enable LTO unless it has its own linker fragments, is
    # placed by some fragment, has opted out via NO_LTO, or is not a static library.
    foreach(component_name ${build_components})
        idf_component_get_property(ldfragment ${component_name} LDFRAGMENTS)
        idf_component_get_property(no_lto ${component_name} NO_LTO)
        idf_component_get_property(component_lib ${component_name} COMPONENT_LIB)
        get_target_property(type ${component_lib} TYPE)
        if(NOT ldfragment AND NOT no_lto AND NOT component_name IN_LIST lto_placed_components
                AND type STREQUAL "STATIC_LIBRARY")
            target_compile_options(${component_lib} PRIVATE ${lto_compile_option})
        endif()
    endforeach()
endif()

# Run component validation checks after all components have been processed
# Only run validation for the main project, not subprojects like bootloader
idf_build_get_property(bootloader_build BOOTLOADER_BUILD)
idf_build_get_property(esp_tee_build ESP_TEE_BUILD)
if(NOT bootloader_build AND NOT esp_tee_build)
    include("${CMAKE_CURRENT_LIST_DIR}/tools/cmake/component_validation.cmake")
    __component_validation_run_checks()
endif()

# Build the low-level and hardware-access components without KASAN instrumentation.
# Apply the exclusion after add_subdirectory() so every target already exists.
idf_build_get_property(build_components BUILD_COMPONENTS)
__kasan_exclude_components(${build_components})
