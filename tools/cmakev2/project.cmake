# SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0

include_guard(GLOBAL)

#[[
    __init_project_name()

    Initialize the PROJECT_NAME build property, using CMAKE_PROJECT_NAME as a
    fallback.
#]]
function(__init_project_name)
    __get_default_value(VARIABLE PROJECT_NAME
                        DEFAULT "${CMAKE_PROJECT_NAME}"
                        OUTPUT project_name)
    idf_build_set_property(PROJECT_NAME "${project_name}")
endfunction()

#[[
    __init_project_version()

    Initialize the PROJECT_VER build property based on the following
    precedence.

    1. The PROJECT_VER environment or CMake variable.
    2. The version.txt file located in the top-level project directory.
    3. The VERSION argument, if provided, in the project() macro.
    4. The output of git describe if the project is within a Git repository.
    5. Defaults to 1 if none of the above conditions are met.

    The value of PROJECT_VER will be overridden later if
    CONFIG_APP_PROJECT_VER_FROM_CONFIG is defined. For more details, refer to
    components/esp_app_format/CMakeLists.txt.
#]]
function(__init_project_version)
    idf_build_get_property(project_dir PROJECT_DIR)

    # 1. The PROJECT_VER environment or CMake variable.
    __get_default_value(VARIABLE PROJECT_VER
                        DEFAULT NOTFOUND
                        OUTPUT project_ver)
    if(project_ver)
        idf_build_set_property(PROJECT_VER "${project_ver}")
        return()
    endif()

    # 2. The version.txt file located in the top-level project directory.
    if(EXISTS "${project_dir}/version.txt")
        file(STRINGS "${project_dir}/version.txt" project_ver)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${project_dir}/version.txt")
        idf_build_set_property(PROJECT_VER "${project_ver}")
        return()
    endif()

    # 3. The VERSION argument, if provided, in the project() macro.
    if(PROJECT_VERSION)
        idf_build_set_property(PROJECT_VER "${PROJECT_VERSION}")
        return()
    endif()

    # 4. The output of git describe if the project is within a Git repository.
    git_describe(project_ver "${project_dir}")
    if(project_ver)
        idf_build_set_property(PROJECT_VER "${project_ver}")
        return()
    endif()

    # 5. Defaults to 1 if none of the above conditions are met.
    idf_build_set_property(PROJECT_VER 1)
endfunction()

#[[
    __init_project_configuration()

    Configure the build settings in one location, incorporating preset
    compilation flags, definitions, and settings based on sdkconfig.
#]]
function(__init_project_configuration)
    set(compile_definitions)
    set(compile_options)
    set(c_compile_options)
    set(cxx_compile_options)
    set(asm_compile_options)
    set(link_options)

    idf_build_get_property(idf_ver IDF_VER)
    idf_build_get_property(idf_target IDF_TARGET)
    idf_build_get_property(project_name PROJECT_NAME)

    # Set the LINKER_TYPE build property. Different linkers may have varying
    # options, so it's important to identify the linker type to configure the
    # options correctly. Currently, LINKER_TYPE is used to set the appropriate
    # linker options for linking the entire archive, which differs between the
    # GNU and Apple linkers when building on the host.
    if(CONFIG_IDF_TARGET_LINUX AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        # Compiling for macOS, so the linker is Darwin LD.
        # Note, when adding support for Clang and LLD based toolchain this check will
        # need to be modified.
        set(linker_type "Darwin")
    else()
        set(linker_type "GNU")
    endif()
    idf_build_set_property(LINKER_TYPE "${linker_type}")

    __set_default_compiler_options()

    idf_build_set_property(COMPILE_DEFINITIONS "ESP_PLATFORM" APPEND)
    if(CONFIG_APP_BUILD_DEFINE_IDF_VER)
        idf_build_set_property(COMPILE_DEFINITIONS "IDF_VER=\"${idf_ver}\"" APPEND)
    endif()

    __init_compiler_options()

    if("${linker_type}" STREQUAL "GNU")
        set(target_upper "${idf_target}")
        string(TOUPPER ${target_upper} target_upper)
        # Add this symbol as a hint for esp_idf_size to guess the target name
        list(APPEND link_options "-Wl,--defsym=IDF_TARGET_${target_upper}=0")
        if(CONFIG_COMPILER_USE_LLD)
            if(CMAKE_C_COMPILER_ID MATCHES "Clang")
                # The last --ld-path on the link line takes precedence over the
                # one set in the toolchain file, selecting LLD for the link.
                # The bare name is looked up in PATH.
                list(APPEND link_options "--ld-path=ld.lld")
            else()
                # GCC has no --ld-path; -fuse-ld=lld makes the driver search
                # its search paths and PATH for a binary named "ld.lld".
                list(APPEND link_options "-fuse-ld=lld")
            endif()
            # Bare-metal images have no dynamic loader, so PT_GNU_RELRO is
            # meaningless. LLD enables relro by default and errors out when
            # relro sections (e.g. TLS .flash.tdata) are not contiguous in the
            # IDF linker scripts, so disable it.
            list(APPEND link_options "-Wl,-z,norelro")
            # Some targets (e.g. esp32s3) use NOLOAD dummy sections that
            # deliberately overlap other sections' address ranges, because two
            # memory regions alias the same bus address space. GNU ld skips
            # NOBITS sections in its overlap check; LLD does not, so disable
            # the check there.
            list(APPEND link_options "-Wl,--no-check-sections")
            set(linker_binary "ld.lld")
        else()
            set(linker_binary "${CMAKE_LINKER}")
        endif()
        # Report which linker the link will use, with its version banner
        execute_process(COMMAND ${linker_binary} "-v"
            OUTPUT_VARIABLE linker_version
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REGEX REPLACE "\n.*" "" linker_version "${linker_version}")
        message(STATUS "Linker: ${linker_binary} (${linker_version})")
        unset(linker_version)
        # Check if linker supports --no-warn-rwx-segments
        execute_process(COMMAND ${linker_binary} "--no-warn-rwx-segments" "--version"
            RESULT_VARIABLE result
            OUTPUT_QUIET
            ERROR_QUIET)
        if(${result} EQUAL 0)
            # Do not print RWX segment warnings
            list(APPEND link_options "-Wl,--no-warn-rwx-segments")
        endif()
        if(CONFIG_COMPILER_ORPHAN_SECTIONS_WARNING)
            # Print warnings if orphan sections are found
            list(APPEND link_options "-Wl,--orphan-handling=warn")
        endif()
    endif()

    __generate_prefix_map(prefix_map_compile_options lto_compile_options lto_link_options)
    list(APPEND compile_options ${prefix_map_compile_options})
    list(APPEND link_options ${lto_link_options})
    list(APPEND compile_options ${lto_compile_options})

    idf_build_set_property(COMPILE_OPTIONS "${compile_options}" APPEND)
    idf_build_set_property(LINK_OPTIONS "${link_options}" APPEND)
endfunction()

#[[
    __create_project_flash_targets()

    Add placeholder flash targets to the build. This is used by components to
    declare dependencies on the flash target.
#]]
function(__create_project_flash_targets)
    if(NOT TARGET flash)
        add_custom_target(flash)
    endif()

    # When flash encryption is enabled, a corresponding 'encrypted-flash' target will be created.
    idf_build_get_property(sdkconfig SDKCONFIG)
    __get_sdkconfig_option(OPTION CONFIG_SECURE_FLASH_ENCRYPTION_MODE_DEVELOPMENT
                           SDKCONFIG "${sdkconfig}"
                           OUTPUT sdkconfig_target)
    if(encrypted_flash_enabled AND NOT TARGET encrypted-flash)
        add_custom_target(encrypted-flash)
    endif()
endfunction()

#[[
    __init_project_flash_targets()

    If binary generation is enabled, initialize the esptool component and
    enable the generation of esptool flash argument files for the flash and
    encrypted-flash targets. Note that this is done after including the
    project_include.cmake files, as we need the functions defined in the
    esptool_py component.
#]]
function(__init_project_flash_targets)
    # Skip if esptool_py is not in the build set; the flash-target function
    # would otherwise be undefined.
    if(CONFIG_APP_BUILD_GENERATE_BINARIES AND COMMAND esptool_py_flash_target)
        idf_component_get_property(main_args esptool_py FLASH_ARGS)
        idf_component_get_property(sub_args esptool_py FLASH_SUB_ARGS)
        esptool_py_flash_target(flash "${main_args}" "${sub_args}")
    endif()
endfunction()

#[[
    __check_project_languages()

    Stop with an error if the ASM language is not enabled. CMake does not
    compile assembly sources when ASM is not enabled, and it prints no
    warning. The build then fails at link time with undefined references.
#]]
function(__check_project_languages)
    get_property(enabled_languages GLOBAL PROPERTY ENABLED_LANGUAGES)
    if(NOT ASM IN_LIST enabled_languages)
        idf_die("The ASM language is not enabled. Add ASM to the project() call, "
                "for example: project(<name> C CXX ASM)")
    endif()
endfunction()

#[[
    __generate_project_index()

    Write <build>/project_index.json. The idf_build_generate_metadata and
    idf_build_generate_flasher_args functions store the generated files in the
    __PROJECT_DESCRIPTION_FILES and __FLASHER_ARGS_JSON_FILES properties of the
    executable, and the executable in the __PROJECT_INDEX_EXECUTABLES build
    property. A flasher args file generated without BINARY is stored on the
    global flash target, and belongs to every executable in the
    __PROJECT_INDEX_FLASH_EXECUTABLES build property. Each executable is listed
    by its target name, which is unique. Called at the end of the top-level
    CMakeLists.txt, see idf_project_init.
#]]
function(__generate_project_index)
    idf_build_get_property(executables __PROJECT_INDEX_EXECUTABLES)
    idf_build_get_property(flash_executables __PROJECT_INDEX_FLASH_EXECUTABLES)
    get_property(flash_files TARGET flash PROPERTY __FLASHER_ARGS_JSON_FILES)
    if(flash_files)
        list(APPEND executables ${flash_executables})
    endif()
    if(NOT executables)
        return()
    endif()
    list(REMOVE_DUPLICATES executables)

    set(apps)
    foreach(executable IN LISTS executables)
        get_property(project_description TARGET "${executable}" PROPERTY __PROJECT_DESCRIPTION_FILES)
        get_property(flasher_args TARGET "${executable}" PROPERTY __FLASHER_ARGS_JSON_FILES)
        if(executable IN_LIST flash_executables)
            # The files of the global flash target come first.
            list(PREPEND flasher_args ${flash_files})
        endif()

        # Quote the paths and join them for JSON.
        list(TRANSFORM project_description PREPEND "\"")
        list(TRANSFORM project_description APPEND "\"")
        list(JOIN project_description ", " project_description)
        list(TRANSFORM flasher_args PREPEND "\"")
        list(TRANSFORM flasher_args APPEND "\"")
        list(JOIN flasher_args ", " flasher_args)

        string(CONCAT app "        \"${executable}\": {\n"
                          "            \"project_description\": [${project_description}],\n"
                          "            \"flasher_args\": [${flasher_args}]\n"
                          "        }")
        list(APPEND apps "${app}")
    endforeach()
    list(JOIN apps ",\n" apps)

    idf_build_get_property(build_dir BUILD_DIR)
    file_generate("${build_dir}/project_index.json"
                  CONTENT "{\n    \"version\": 1,\n    \"apps\": {\n${apps}\n    }\n}\n")
endfunction()

#[[api
.. cmakev2:macro:: idf_project_init

    .. code-block:: cmake

        idf_project_init()

    Initialize settings that need to be configured after the ``project()``
    function is called. This must occur after the ``project()`` function and
    before any other build system functions. It initializes the
    ``PROJECT_NAME`` and ``PROJECT_VER`` build properties, as well as all
    default C, CXX, and ASM compile options, link options, and compile
    definitions.

    This macro also includes ``project_include.cmake`` files for the discovered
    components, as these files define project-wide functionality that needs to
    be available before any component's ``CMakeLists.txt`` is evaluated. The
    ``project_include.cmake`` files should be evaluated in the global scope.
    Therefore, this is defined as a macro and should be called only from the
    global scope or from within another macro.

    At the end of the top-level ``CMakeLists.txt``, this macro writes
    ``<build>/project_index.json`` for tools. For each executable, the file
    lists the files generated by :cmakev2:ref:`idf_build_generate_metadata`
    and :cmakev2:ref:`idf_build_generate_flasher_args`, in the order of the
    calls. An executable is listed by its target name. A flasher args file
    generated without ``BINARY`` is listed first for each executable whose
    binary is passed to :cmakev2:ref:`idf_flash_binary` with ``FLASH``. The
    paths are relative to the build directory. The file is not written if
    none of these files is generated. Example:

    .. code-block:: json

        {
            "version": 1,
            "apps": {
                "app1": {
                    "project_description": ["project_description.json"],
                    "flasher_args": ["flasher_args.json"]
                },
                "app2": {
                    "project_description": ["project_description_app2.json"],
                    "flasher_args": ["flasher_args_app2.json"]
                }
            }
        }
#]]
macro(idf_project_init)
    idf_build_get_property(project_initialized __PROJECT_INITIALIZED)
    if(NOT project_initialized)
        # Ensure this function is executed only once throughout the entire
        # project.

        # Stop early if the project() call did not enable ASM.
        __check_project_languages()

        # The IDF_TOOLCHAIN variable is established as a CMake cache variable
        # during the toolchain initialization process in
        # ``tools/cmake/toolchain.cmake``.
        idf_build_set_property(IDF_TOOLCHAIN "${IDF_TOOLCHAIN}")

        # Warn about the use of deprecated variables.
        deprecate_variable(COMPONENTS)

        # Set PROJECT_NAME build property
        __init_project_name()

        # Set PROJECT_VER build property
        __init_project_version()

        # Create global flash targets.
        __create_project_flash_targets()

        # Discover and initialize components
        __init_components()

        # Save original sdkconfig before kconfgen may drop unknown options.
        # Only creates a backup when the component manager is enabled.
        __create_sdkconfig_orig_copy()

        # When the component manager is enabled, suppress kconfgen warnings
        # on this initial pass. Managed component symbols are unknown at this
        # stage and will be resolved after __fetch_components_from_registry().
        idf_build_get_property(idf_component_manager IDF_COMPONENT_MANAGER)
        if(idf_component_manager EQUAL 1)
            idf_build_set_property(__KCONFGEN_QUIET YES)
        endif()

        # Generate initial sdkconfig with discovered components
        __generate_sdkconfig()

        # Fetch managed components from registry if the component manager is enabled
        idf_build_get_property(idf_component_manager IDF_COMPONENT_MANAGER)
        if(idf_component_manager EQUAL 1)
            __fetch_components_from_registry()
        else()
            __component_manager_warn_if_disabled_and_manifests_exist()
        endif()

        # Include sdkconfig.cmake
        idf_build_get_property(sdkconfig_cmake __SDKCONFIG_CMAKE)
        if(NOT EXISTS "${sdkconfig_cmake}")
            idf_die("sdkconfig.cmake file not found.")
        endif()
        include("${sdkconfig_cmake}")
        unset(sdkconfig_cmake)

        # Initialize all compilation options and defines.
        # This must be done after including sdkconfig.cmake
        __init_project_configuration()

        # Initialize the target architecture based on the configuration
        # Ensure this is done after including the sdkconfig.
        __init_idf_target_arch()

        # Make build properties available as CMake variables for backward
        # compatibility with project_include.cmake files (e.g. ULP component
        # references ${SDKCONFIG_HEADER} and ${SDKCONFIG_CMAKE} directly).
        idf_build_get_property(build_properties BUILD_PROPERTIES)
        foreach(build_property IN LISTS build_properties)
            idf_build_get_property(val ${build_property})
            set(${build_property} "${val}")
        endforeach()

        # Include all project_include.cmake files for the components that have
        # been discovered.
        idf_build_get_property(component_interfaces COMPONENT_INTERFACES)
        foreach(component_interface IN LISTS component_interfaces)
            __idf_component_get_property_unchecked(project_include ${component_interface} __PROJECT_INCLUDE)
            __idf_component_get_property_unchecked(component_dir ${component_interface} COMPONENT_DIR)
            __idf_component_get_property_unchecked(component_name ${component_interface} COMPONENT_NAME)
            if(project_include)
                set(COMPONENT_NAME ${component_name})
                set(COMPONENT_DIR ${component_dir})
                # The use of COMPONENT_PATH is deprecated in cmakev1. Users
                # are encouraged to use COMPONENT_DIR instead.
                set(COMPONENT_PATH ${component_dir})
                idf_dbg("Including ${project_include}")
                include("${project_include}")
                unset(COMPONENT_NAME)
                unset(COMPONENT_DIR)
                unset(COMPONENT_PATH)
            endif()
        endforeach()

        if(COMMAND idf_toolchain_rerun_abi_detection)
            idf_toolchain_rerun_abi_detection()
        endif()

        # Initialize global flash targets.
        __init_project_flash_targets()

        # If explicitly requested, include all components by calling
        # `add_subdirectory` for every discovered component. The default
        # behavior is to include only the components based on the requirements.
        __get_default_value(VARIABLE IDF_INCLUDE_ALL_COMPONENTS
                            DEFAULT NO
                            OUTPUT include_all_components)
        if(include_all_components)
            idf_msg("Including all discovered components")
            foreach(component_name IN LISTS component_names)
                idf_component_include("${component_name}")
            endforeach()
        endif()
        unset(include_all_components)

        # Write project_index.json when all metadata and flasher args files
        # are known.
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL __generate_project_index)

        idf_build_set_property(__PROJECT_INITIALIZED YES)
    endif()
    unset(project_initialized)
endmacro()

#[[api
.. cmakev2:function:: idf_build_generate_flasher_args

    .. code-block:: cmake

        idf_build_generate_flasher_args([BINARY <binary>]
                                        [OUTPUT_FILE <file>])

    *BINARY[in,opt]*

        Binary target passed to :cmakev2:ref:`idf_flash_binary`. If specified,
        the file contains the images of the global ``flash`` target, with the
        image at the binary's offset replaced by the binary.

    *OUTPUT_FILE[in,opt]*

        Optional output file path. If not provided, the default path
        ``<build>/flasher_args.json`` is used. A relative path is relative to
        the build directory. The file must be in the build directory, because
        the image paths in the file are relative to the build directory. Some
        tools resolve these paths against the directory of the file
        (``mkuf2.py``, ``mkdfu.py``), and others against the build directory
        (OpenOCD ``program_esp_bins``). Both give the same result only for a
        file in the build directory.

    Generate the flasher_args.json file for the global flash target for tools
    that require it. Use ``BINARY`` and ``OUTPUT_FILE`` for a binary that is
    not added to the global ``flash`` target, for example a second application
    for the same partition.
#]]
function(idf_build_generate_flasher_args)
    set(options)
    set(one_value BINARY OUTPUT_FILE)
    set(multi_value)
    cmake_parse_arguments(ARG "${options}" "${one_value}" "${multi_value}" ${ARGN})

    # The variables listed below are used to configure the template
    # flasher_args.json.in. Some of these variables, such as flash mode, size,
    # and frequency, are set as properties of the esptool_py component.

    idf_build_get_property(target IDF_TARGET)
    set(ESPTOOLPY_CHIP "${target}")
    set(ESPTOOLPY_BEFORE "${CONFIG_ESPTOOLPY_BEFORE}")
    set(ESPTOOLPY_AFTER  "${CONFIG_ESPTOOLPY_AFTER}")
    if(CONFIG_ESPTOOLPY_NO_STUB)
        set(ESPTOOLPY_WITH_STUB false)
    else()
        set(ESPTOOLPY_WITH_STUB true)
    endif()

    if(CONFIG_SECURE_BOOT OR CONFIG_SECURE_FLASH_ENC_ENABLED)
        # If security enabled then override post flash option
        set(ESPTOOLPY_AFTER "no-reset")
    endif()

    idf_component_get_property(ESPFLASHMODE esptool_py ESPFLASHMODE)
    idf_component_get_property(ESPFLASHFREQ esptool_py ESPFLASHFREQ)
    idf_component_get_property(ESPFLASHSIZE esptool_py ESPFLASHSIZE)
    idf_component_get_property(esptool_py_dir esptool_py COMPONENT_DIR)

    idf_build_get_property(build_dir BUILD_DIR)
    if(NOT DEFINED ARG_OUTPUT_FILE)
        set(ARG_OUTPUT_FILE "${build_dir}/flasher_args.json")
    endif()
    get_filename_component(output "${ARG_OUTPUT_FILE}" ABSOLUTE BASE_DIR "${build_dir}")
    get_filename_component(output_dir "${output}" DIRECTORY)
    if(NOT output_dir STREQUAL build_dir)
        idf_die("OUTPUT_FILE '${ARG_OUTPUT_FILE}' must be in the build directory '${build_dir}', "
                "because the image paths in the file are relative to the build directory.")
    endif()

    set(FLASHER_ARGS_FILES "$<TARGET_PROPERTY:flash,FLASH_FILE>")
    set(FLASHER_ARGS_ENTRIES "$<TARGET_PROPERTY:flash,FLASH_ENTRY>")

    if(DEFINED ARG_BINARY)
        # The FLASH_TARGET and FLASH_OFFSET properties are set by the
        # idf_flash_binary function.
        get_target_property(flash_target "${ARG_BINARY}" FLASH_TARGET)
        if(NOT flash_target)
            idf_die("Binary target '${ARG_BINARY}' has no flash target, call idf_flash_binary first.")
        endif()
        get_target_property(offset "${ARG_BINARY}" FLASH_OFFSET)

        # Images of the global flash target without the image at the binary's
        # offset, followed by the binary.
        set(files "$<FILTER:${FLASHER_ARGS_FILES},EXCLUDE,^\"${offset}\">")
        set(entries "$<FILTER:${FLASHER_ARGS_ENTRIES},EXCLUDE,\"offset\" : \"${offset}\">")
        list(APPEND files "$<TARGET_PROPERTY:${flash_target},FLASH_FILE>")
        list(APPEND entries "$<TARGET_PROPERTY:${flash_target},FLASH_ENTRY>")
        # Remove empty items, so that the JSON does not get an extra comma.
        set(FLASHER_ARGS_FILES "$<FILTER:${files},INCLUDE,.>")
        set(FLASHER_ARGS_ENTRIES "$<FILTER:${entries},INCLUDE,.>")
    endif()

    # Generate flasher args files
    file(READ "${esptool_py_dir}/flasher_args.json.in" flasher_args_content)
    string(CONFIGURE "${flasher_args_content}" flasher_args_content)

    # We need to create a flasher_args.json.in to create the final flasher_args.json
    # because CMake only resolves generator expressions in the file_generate command
    # with the INPUT keyword during the generation phase.
    file_generate("${output}.in"
                 CONTENT "${flasher_args_content}")
    file_generate("${output}"
                 INPUT "${output}.in")

    # Used by the __generate_project_index function. A file generated without
    # BINARY belongs to the global flash target.
    file(RELATIVE_PATH index_file "${build_dir}" "${output}")
    if(DEFINED ARG_BINARY)
        get_target_property(executable "${ARG_BINARY}" EXECUTABLE_TARGET)
        if(executable)
            set_property(TARGET "${executable}" APPEND PROPERTY __FLASHER_ARGS_JSON_FILES "${index_file}")
            idf_build_set_property(__PROJECT_INDEX_EXECUTABLES "${executable}" APPEND)
        endif()
    else()
        set_property(TARGET flash APPEND PROPERTY __FLASHER_ARGS_JSON_FILES "${index_file}")
    endif()
endfunction()

#[[api
.. cmakev2:function:: idf_project_add_default_build_component

    .. code-block:: cmake

        idf_project_add_default_build_component(<component>...)

    *component[in]*

        Component name to include in the executable created by
        :cmakev2:ref:`idf_project_default`.

    Add components to the default project executable. This is intended for
    components that need to be built based on sdkconfig alone, for example to
    provide linker-section registrations, without making another component
    depend on them. This is e.g. the case with coredump which is simply enabled
    based on CONFIG_ESP_COREDUMP_ENABLE option, but no other components depend it.
#]]
function(idf_project_add_default_build_component)
    idf_build_set_property(PROJECT_DEFAULT_EXTRA_COMPONENTS "${ARGN}" APPEND)
endfunction()

#[[
.. cmakev2:macro:: __project_default

    .. code-block:: cmake

        __project_default()

    Helper function implementing the main idf_project_default macro
    functionality, preventing global variable scope pollution.
#]]
function(__project_default)
    idf_build_get_property(build_dir BUILD_DIR)
    idf_build_get_property(executable PROJECT_NAME)

    # When the Build system v1 compatibility shim forwarded a COMPONENTS
    # list, use it instead of default main.
    idf_build_get_property(shim_components __SHIM_COMPONENTS)
    if(shim_components)
        set(root_components ${shim_components})
    else()
        set(root_components main)
        idf_build_get_property(extra_default_components PROJECT_DEFAULT_EXTRA_COMPONENTS)
        if(extra_default_components)
            list(APPEND root_components ${extra_default_components})
            list(REMOVE_DUPLICATES root_components)
        endif()
    endif()

    idf_build_executable("${executable}"
                         COMPONENTS ${root_components}
                         MAPFILE_TARGET "${executable}_mapfile")

    # In Build system v1, the ``project_elf`` variable (set to
    # "${project_name}.elf") is used by several app CMakeLists.txt files to add
    # linker flags after project(). In Build system v2 the executable target
    # is just "${executable}" (the .elf suffix is an output property, not part
    # of the target name). Propagate it to the caller's scope so existing
    # code keeps working.
    set(project_elf "${executable}" PARENT_SCOPE)

    # Provide Build system v1-compatible build properties so that existing
    # test apps and project CMakeLists.txt files that query EXECUTABLE
    # continue to work when built through the shim.
    idf_build_get_property(v1_compat __V1_COMPAT_SHIM)
    if(v1_compat)
        idf_build_set_property(EXECUTABLE "${executable}")
        idf_build_set_property(EXECUTABLE_NAME "${executable}")
    endif()

    if(CONFIG_APP_BUILD_GENERATE_BINARIES AND TARGET idf::esptool_py)
        # Is it possible to have a configuration where
        # CONFIG_APP_BUILD_GENERATE_BINARIES is not set?

        if(CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES)
            idf_build_binary("${executable}"
                             OUTPUT_FILE "${build_dir}/${executable}-unsigned.bin"
                             TARGET "${executable}_binary_unsigned")
            idf_sign_binary("${executable}_binary_unsigned"
                             OUTPUT_FILE "${build_dir}/${executable}.bin"
                             TARGET "${executable}_binary_signed")
            idf_check_binary_size("${executable}_binary_signed")

            add_custom_target(app ALL DEPENDS "${executable}_binary_signed")

            idf_flash_binary("${executable}_binary_signed"
                             TARGET app-flash
                             NAME "app"
                             FLASH)
            idf_build_generate_metadata(BINARY "${executable}_binary_signed"
                                        HINTS_OUTPUT_FILE "${BUILD_DIR}/hints.yml")
        else()
            idf_build_binary("${executable}"
                             OUTPUT_FILE "${build_dir}/${executable}.bin"
                             TARGET "${executable}_binary")
            idf_check_binary_size("${executable}_binary")
            idf_check_binary_signed("${executable}_binary")

            add_custom_target(app ALL DEPENDS "${executable}_binary")

            idf_flash_binary("${executable}_binary"
                             TARGET app-flash
                             NAME "app"
                             FLASH)

            idf_create_dfu("${executable}_binary"
                           TARGET dfu)
            idf_build_generate_metadata(BINARY "${executable}_binary"
                                        HINTS_OUTPUT_FILE "${BUILD_DIR}/hints.yml")
        endif()

        idf_build_generate_flasher_args()
    else()
        idf_build_generate_metadata(EXECUTABLE "${executable}"
                                    HINTS_OUTPUT_FILE "${BUILD_DIR}/hints.yml")
    endif()

    idf_create_menuconfig("${executable}"
                          TARGET menuconfig-app)
    idf_register_menuconfig(NAME "Main application"
                            TARGET menuconfig-app)
    __finalize_menuconfig()

    idf_create_confserver("${executable}"
                          TARGET confserver)

    idf_create_save_defconfig()

    idf_create_config_report("${executable}"
                             TARGET config-report)

    idf_create_uf2("${executable}"
                   TARGET uf2)
    idf_create_uf2("${executable}"
                   TARGET uf2-app
                   APP_NAME app)

    if(TARGET "${executable}_mapfile")
        idf_create_size_report("${executable}_mapfile"
                               TARGET size)
    endif()

    idf_build_generate_depgraph("${executable}")
endfunction()

#[[api
.. cmakev2:macro:: idf_project_default

    .. code-block:: cmake

        idf_project_default()

    Create a default project executable based on the main component and its
    transitive dependencies. The executable name is derived from the
    ``PROJECT_NAME`` variable, which by default uses the ``CMAKE_PROJECT_NAME``
    value specified in the CMake's ``project()`` call.

    Generate the binary image for the executable, signed or unsigned based on
    the configuration, and add flash targets for it.
#]]
macro(idf_project_default)
    idf_project_init()

    # Use DEFERRED optional-requires resolution only when this will be the sole
    # library being built.
    idf_build_set_property(IDF_COMPONENT_OPTIONAL_REQUIRES_MODE DEFERRED)

    # Only the idf_project_init macro needs be called within the global scope,
    # as it includes the project_include.cmake files and the cmake version of
    # the configuration. The remaining functionality of the idf_project_default
    # macro is implemented in a __project_default helper function to avoid
    # polluting the global variable space.
    __project_default()
endmacro()
