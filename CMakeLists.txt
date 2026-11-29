cmake_minimum_required(VERSION 3.22)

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

if(CONFIG_COMPILER_LTO_COMPILETIME AND NOT BOOTLOADER_BUILD AND NOT ESP_TEE_BUILD)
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
            target_compile_options(${component_lib} PRIVATE -flto=auto)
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

# KASAN: exclude low-level / hardware-access components from instrumentation.
# Apply the exclusion after add_subdirectory() so every target already exists.
# The exclusion set itself is defined in tools/cmake/kasan.cmake and shared with
# the Build system v2, which applies it in idf_build_library().
if(CONFIG_COMPILER_KASAN AND NOT BOOTLOADER_BUILD AND NOT ESP_TEE_BUILD)
    include("${CMAKE_CURRENT_LIST_DIR}/tools/cmake/kasan.cmake")
    idf_build_get_property(__kasan_all_components BUILD_COMPONENTS)
    kasan_filter_excluded_components(__kasan_excluded_components ${__kasan_all_components})

    foreach(__kasan_comp ${__kasan_excluded_components})
        set(__kasan_lib "__idf_${__kasan_comp}")
        if(TARGET ${__kasan_lib})
            get_target_property(__kasan_type ${__kasan_lib} TYPE)
            if(NOT __kasan_type STREQUAL "INTERFACE_LIBRARY")
                # Only apply to real (non-INTERFACE) libraries that have source
                # files. INTERFACE libraries have no sources so there is nothing
                # to de-instrument, and adding an INTERFACE compile option would
                # propagate -fno-sanitize to all downstream consumers (including
                # the application under test).
                target_compile_options(${__kasan_lib} PRIVATE "-fno-sanitize=kernel-address")
            endif()
        endif()
    endforeach()
endif()
