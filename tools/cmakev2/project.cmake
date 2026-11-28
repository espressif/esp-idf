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
    idf_build_get_property(idf_path IDF_PATH)
    idf_build_get_property(idf_target IDF_TARGET)
    idf_build_get_property(component_interfaces COMPONENT_INTERFACES)
    idf_build_get_property(build_dir BUILD_DIR)
    idf_build_get_property(project_dir PROJECT_DIR)
    idf_build_get_property(project_name PROJECT_NAME)
    get_property(enabled_languages GLOBAL PROPERTY ENABLED_LANGUAGES)

    set(c_enabled OFF)
    if(C IN_LIST enabled_languages)
        set(c_enabled ON)
    endif()

    set(cxx_enabled OFF)
    if(CXX IN_LIST enabled_languages)
        set(cxx_enabled ON)
    endif()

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

    list(APPEND compile_definitions "_GNU_SOURCE")

    list(APPEND compile_definitions "ESP_PLATFORM")
    if(CONFIG_APP_BUILD_DEFINE_IDF_VER)
        list(APPEND compile_definitions "IDF_VER=\"${idf_ver}\"")
    endif()

    list(APPEND compile_options     "-ffunction-sections"
                                    "-fdata-sections"
                                    # warning-related flags
                                    "-Wall"
                                    "-Wno-error=unused-function"
                                    "-Wno-error=unused-variable"
                                    "-Wno-error=unused-but-set-variable"
                                    "-Wno-error=deprecated-declarations"
                                    "-Wextra"
                                    "-Wno-error=extra"
                                    "-Wno-unused-parameter"
                                    "-Wno-sign-compare"
                                    # ignore multiple enum conversion warnings since gcc 11
                                    # TODO: IDF-5163
                                    "-Wno-enum-conversion"
                                    # Default is dwarf-5 since GCC 11, fallback to dwarf-4 because of binary size
                                    # TODO: IDF-5160
                                    "-gdwarf-4"
                                    # always generate debug symbols (even in release mode, these don't
                                    # go into the final binary so have no impact on size
                                    "-ggdb")

    if(CONFIG_COMPILER_DISABLE_DEFAULT_ERRORS AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        list(APPEND compile_options "-Werror=all")
    else()
        list(APPEND compile_options "-Werror")
    endif()

    # Subprojects that handle their own compiler optimization flags can set the
    # SET_COMPILER_OPTIMIZATION build property to NO before idf_project_init().
    idf_build_get_property(set_compiler_optimization SET_COMPILER_OPTIMIZATION)
    if(NOT DEFINED set_compiler_optimization OR set_compiler_optimization STREQUAL "")
        set(set_compiler_optimization YES)
    endif()
    if(set_compiler_optimization)
        if(CONFIG_COMPILER_OPTIMIZATION_SIZE)
            if(CMAKE_C_COMPILER_ID MATCHES "Clang")
                list(APPEND compile_options "-Oz")
            else()
                list(APPEND compile_options "-Os")
            endif()
            if(CMAKE_C_COMPILER_ID MATCHES "GNU")
                list(APPEND compile_options "-freorder-blocks")
                if(CONFIG_IDF_TARGET_ARCH_XTENSA)
                    list(APPEND compile_options "-mno-target-align")
                endif()
            endif()
        elseif(CONFIG_COMPILER_OPTIMIZATION_DEBUG)
            list(APPEND compile_options "-Og")
            if(CMAKE_C_COMPILER_ID MATCHES "GNU" AND NOT CONFIG_IDF_TARGET_LINUX)
                list(APPEND compile_options "-fno-shrink-wrap")  # Disable shrink-wrapping to reduce binary size
            endif()
        elseif(CONFIG_COMPILER_OPTIMIZATION_NONE)
            list(APPEND compile_options "-O0")
        elseif(CONFIG_COMPILER_OPTIMIZATION_PERF)
            list(APPEND compile_options "-O2")
        endif()
    endif()

    if(cxx_enabled)
        if(CONFIG_COMPILER_CXX_EXCEPTIONS)
            list(APPEND cxx_compile_options "-fexceptions")
        else()
            list(APPEND cxx_compile_options "-fno-exceptions")
        endif()

        if(CONFIG_COMPILER_CXX_RTTI)
            list(APPEND cxx_compile_options "-frtti")
        else()
            list(APPEND cxx_compile_options "-fno-rtti")
            list(APPEND link_options "-fno-rtti")  # used to invoke correct multilib variant (no-rtti) during linking
        endif()
    endif()

    if(CONFIG_COMPILER_SAVE_RESTORE_LIBCALLS)
        list(APPEND compile_options "-msave-restore")
    endif()

    if(CMAKE_C_COMPILER_ID MATCHES "GNU")
        list(APPEND c_compile_options "-Wno-old-style-declaration")
    endif()

    # Building for chip targets: we use a known version of the toolchain.
    # Use latest supported versions by default. For Linux target -std settings,
    # refer to the linux component's CMakeLists.txt, which checks the host
    # compiler support.
    # Please update docs/en/api-guides/c.rst, docs/en/api-guides/cplusplus.rst and
    # tools/test_apps/system/cxx_build_test/main/test_cxx_standard.cpp when changing this.
    if(c_enabled)
        list(APPEND c_compile_options "-std=gnu23")
    endif()
    if(cxx_enabled)
        list(APPEND cxx_compile_options "-std=gnu++26")
    endif()

    if(c_enabled)
        # TODO IDF-15784: remove in IDF v7.0 ?
        check_c_compiler_flag("-Wunused-but-set-variable=1" compiler_supports_wunused_but_set_variable_eq_1)
        if(compiler_supports_wunused_but_set_variable_eq_1)
            list(APPEND compile_options "-Wunused-but-set-variable=1")
        endif()
    endif()

    if(CONFIG_COMPILER_CXX_TRIVIAL_AUTO_VAR_INIT_UNINITIALIZED)
        set(compiler_cxx_trivial_auto_var_init "uninitialized")
    elseif(CONFIG_COMPILER_CXX_TRIVIAL_AUTO_VAR_INIT_PATTERN)
        set(compiler_cxx_trivial_auto_var_init "pattern")
    elseif(CONFIG_COMPILER_CXX_TRIVIAL_AUTO_VAR_INIT_ZERO)
        set(compiler_cxx_trivial_auto_var_init "zero")
    endif()
    if(NOT IDF_CUSTOM_TOOLCHAIN AND cxx_enabled AND compiler_cxx_trivial_auto_var_init)
        idf_toolchain_remove_flags(CXX_COMPILE_OPTIONS "-ftrivial-auto-var-init")
        check_cxx_compiler_flag("-ftrivial-auto-var-init=${compiler_cxx_trivial_auto_var_init}"
            compiler_supports_ftrivial_auto_var_init)
        if(compiler_supports_ftrivial_auto_var_init)
            idf_toolchain_add_flags(CXX_COMPILE_OPTIONS "-ftrivial-auto-var-init=${compiler_cxx_trivial_auto_var_init}")
        endif()
    endif()

    # Clang finds some warnings in IDF code which GCC doesn't.
    # All these warnings should be fixed before Clang is presented
    # as a toolchain choice for users.
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        # Clang checks Doxygen comments for being in sync with function prototype.
        # There are some inconsistencies, especially in ROM headers.
        list(APPEND compile_options "-Wno-documentation")
        # GCC allows repeated typedefs when the source and target types are the same.
        # Clang doesn't allow this. This occurs in many components due to forward
        # declarations.
        list(APPEND compile_options "-Wno-typedef-redefinition")
        # This issue is seemingly related to newlib's char type functions.
        # Fix is not clear yet.
        list(APPEND compile_options "-Wno-char-subscripts")
        # Clang seems to notice format string issues which GCC doesn't.
        list(APPEND compile_options "-Wno-format-security")
        # Some pointer checks in mDNS component check addresses which can't be NULL
        list(APPEND compile_options "-Wno-tautological-pointer-compare")
        # Similar to the above, in tcp_transport
        list(APPEND compile_options "-Wno-pointer-bool-conversion")
        # mbedTLS md5.c triggers this warning in md5_test_buf (false positive)
        list(APPEND compile_options "-Wno-string-concatenation")
        # multiple cases of implicit conversions between unrelated enum types
        list(APPEND compile_options "-Wno-enum-conversion")
        # When IRAM_ATTR is specified both in function declaration and definition,
        # it produces different section names, since section names include __COUNTER__.
        # Occurs in multiple places.
        list(APPEND compile_options "-Wno-section")
        # Multiple cases of attributes unknown to clang, for example
        # __attribute__((optimize("-O3")))
        list(APPEND compile_options "-Wno-unknown-attributes")
        # Disable Clang warnings for atomic operations with access size
        # more then 4 bytes
        list(APPEND compile_options "-Wno-atomic-alignment")
        # several warnings in wpa_supplicant component
        list(APPEND compile_options "-Wno-unused-but-set-variable")
        # Clang also produces many -Wunused-function warnings which GCC doesn't.
        list(APPEND compile_options "-Wno-unused-function")
        # many warnings in bluedroid code
        # warning: field 'hdr' with variable sized type 'BT_HDR' not at the end of a struct or class is a GNU extension
        list(APPEND compile_options "-Wno-gnu-variable-sized-type-not-at-end")
        # several warnings in bluedroid code
        list(APPEND compile_options "-Wno-constant-logical-operand")
        # warning: '_Static_assert' with no message is a C2x extension
        list(APPEND compile_options "-Wno-c2x-extensions")
        # warning on xMPU_SETTINGS for esp32s2 has size 0 for C and 1 for C++
        list(APPEND compile_options "-Wno-extern-c-compat")
        if(NOT (CONFIG_IDF_TARGET_LINUX AND CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
            # warning: implicit truncation from 'int' to a one-bit wide bit-field changes value from 1 to -1
            list(APPEND compile_options "-Wno-single-bit-bitfield-constant-conversion")
        endif()
        # warning: initializer overrides prior initialization of this subobject
        # in esp32c61 pmu_param.c when static unions are initialized (e.g. in pmu_hp_system_analog_param_default)
        list(APPEND compile_options "-Wno-initializer-overrides")
    endif()
    # More warnings may exist in unit tests and example projects.

    if(CONFIG_COMPILER_WARN_WRITE_STRINGS)
        list(APPEND compile_options "-Wwrite-strings")
    endif()

    if(CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_DISABLE)
        list(APPEND compile_definitions "-DNDEBUG")
    endif()

    if(CONFIG_COMPILER_NO_MERGE_CONSTANTS)
        list(APPEND compile_options "-fno-merge-constants")
    endif()

    if(CONFIG_COMPILER_ENABLE_TEXT_SECTION_LITERALS)
        list(APPEND compile_options "-mtext-section-literals")
    endif()

    if(CONFIG_COMPILER_STACK_CHECK_MODE_NORM)
        list(APPEND compile_options "-fstack-protector")
    elseif(CONFIG_COMPILER_STACK_CHECK_MODE_STRONG)
        list(APPEND compile_options "-fstack-protector-strong")
    elseif(CONFIG_COMPILER_STACK_CHECK_MODE_ALL)
        list(APPEND compile_options "-fstack-protector-all")
    endif()

    # Kernel Address Sanitizer (CONFIG_COMPILER_KASAN): instrument every memory
    # load and store with a shadow-memory check. The flag goes into the C and C++
    # options rather than the language-agnostic list because the assembler does
    # not accept -fsanitize. Low-level components are de-instrumented again in
    # idf_build_library(), see __kasan_exclude_components().
    #
    # A subproject that must never be instrumented (for example the bootloader,
    # which runs before the sanitizer shadow is initialised) sets the
    # SET_COMPILER_KASAN build property to NO before idf_project_init(), the
    # same way it uses SET_COMPILER_LTO and SET_COMPILER_OPTIMIZATION; an unset
    # property means instrumentation is allowed.
    idf_build_get_property(set_compiler_kasan SET_COMPILER_KASAN)
    if(NOT DEFINED set_compiler_kasan OR set_compiler_kasan STREQUAL "")
        set(set_compiler_kasan YES)
    endif()
    if(CONFIG_COMPILER_KASAN AND set_compiler_kasan)
        list(APPEND c_compile_options "-fsanitize=kernel-address")
        list(APPEND cxx_compile_options "-fsanitize=kernel-address")
        if(NOT CONFIG_KASAN_STACK)
            list(APPEND c_compile_options "--param" "asan-stack=0")
            list(APPEND cxx_compile_options "--param" "asan-stack=0")
        endif()
        list(APPEND link_options "-fsanitize=kernel-address")
    endif()

    if(CONFIG_COMPILER_DUMP_RTL_FILES)
        list(APPEND compile_options "-fdump-rtl-expand")
    endif()

    if(CMAKE_C_COMPILER_ID MATCHES "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER 15.0)
        list(APPEND c_compile_options "-fzero-init-padding-bits=all" "-fno-malloc-dce")
    endif()

    if(CONFIG_COMPILER_CXX_GLIBCXX_CONSTEXPR_COLD_CONSTEXPR)
        list(APPEND cxx_compile_options "-D_GLIBCXX20_CONSTEXPR=__attribute__((cold)) constexpr")
        list(APPEND cxx_compile_options "-D_GLIBCXX23_CONSTEXPR=__attribute__((cold)) constexpr")
    elseif(CONFIG_COMPILER_CXX_GLIBCXX_CONSTEXPR_COLD)
        list(APPEND cxx_compile_options "-D_GLIBCXX20_CONSTEXPR=__attribute__((cold))")
        list(APPEND cxx_compile_options "-D_GLIBCXX23_CONSTEXPR=__attribute__((cold))")
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC12_WARNINGS)
        list(APPEND compile_options "-Wno-address"
                                    "-Wno-use-after-free")
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC13_WARNINGS)
        list(APPEND compile_options "-Wno-xor-used-as-pow")
        list(APPEND c_compile_options "-Wno-enum-int-mismatch")
        list(APPEND cxx_compile_options "-Wno-self-move"
                                        "-Wno-dangling-reference")
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC14_WARNINGS)
        list(APPEND compile_options "-Wno-calloc-transposed-args")
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC15_WARNINGS)
        list(APPEND c_compile_options "-Wno-unterminated-string-initialization")
        list(APPEND c_compile_options "-Wno-header-guard")
        list(APPEND cxx_compile_options "-Wno-self-move")
        list(APPEND cxx_compile_options "-Wno-template-body")
        list(APPEND cxx_compile_options "-Wno-dangling-reference")
        list(APPEND cxx_compile_options "-Wno-defaulted-function-deleted")
    endif()

    # GCC-specific options
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        list(APPEND compile_options "-fstrict-volatile-bitfields")
        if(CONFIG_COMPILER_STATIC_ANALYZER)
            list(APPEND compile_options "-fanalyzer")
        endif()
    endif()

    # A subproject that must not use LTO (for example the bootloader) opts out by
    # setting the SET_COMPILER_LTO build property to NO, the same way it uses
    # SET_COMPILER_OPTIMIZATION; an unset property means LTO is allowed.
    idf_build_get_property(set_compiler_lto SET_COMPILER_LTO)
    if(NOT DEFINED set_compiler_lto OR set_compiler_lto STREQUAL "")
        set(set_compiler_lto YES)
    endif()
    if(CONFIG_COMPILER_LTO_LINKTIME AND set_compiler_lto)
        list(APPEND link_options "-flto=auto")
        # LTO generates code at link time, so the -ffunction-sections/-fdata-sections
        # applied to compile_options doesn't reach it: the LTRANS recompilation takes
        # its code generation options from the link command line. Without them the
        # LTO partition is emitted as a single .text/.data, which defeats
        # -Wl,--gc-sections (it can only drop whole sections) and keeps unreferenced
        # functions in the image.
        list(APPEND link_options "-ffunction-sections"
                                 "-fdata-sections")
    else()
        list(APPEND compile_options "-fno-lto")
    endif()

    list(APPEND link_options "-Wl,--gc-sections" "-Wl,--warn-common")

    # Placing jump tables in flash would cause issues with code that required
    # to be placed in IRAM
    list(APPEND compile_options "-fno-jump-tables")
    if(CMAKE_C_COMPILER_ID MATCHES "GNU")
        # This flag is GCC-specific.
        # Not clear yet if some other flag should be used for Clang.
        list(APPEND compile_options "-fno-tree-switch-conversion")
    endif()

    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        list(APPEND compile_options "-fno-use-cxa-atexit")  # TODO IDF-10934
    else()
        list(APPEND cxx_compile_options "-fuse-cxa-atexit")
    endif()

    if(COMPILER_RT_LIB_NAME)
        list(APPEND link_options "-rtlib=${CONFIG_COMPILER_RT_LIB_NAME}")
    endif()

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

    # Prepares the list of compiler flags for remapping various paths to fixed
    # names. This is used when reproducible builds are required.  This function
    # also creates a gdbinit file for the debugger to remap the substituted
    # paths back to the real paths in the filesystem.
    set(gdbinit_dir ${build_dir}/gdbinit)
    set(gdbinit_path "${gdbinit_dir}/prefix_map")
    set(prefix_map_compile_options)

    if(CONFIG_COMPILER_HIDE_PATHS_MACROS)
        list(APPEND prefix_map_compile_options "-fmacro-prefix-map=${CMAKE_SOURCE_DIR}=.")
        list(APPEND prefix_map_compile_options "-fmacro-prefix-map=${idf_path}=/IDF")
    endif()

    if(CONFIG_APP_REPRODUCIBLE_BUILD)
        list(APPEND prefix_map_compile_options "-fdebug-prefix-map=${idf_path}=/IDF")
        list(APPEND prefix_map_compile_options "-fdebug-prefix-map=${project_dir}=/IDF_PROJECT")
        list(APPEND prefix_map_compile_options "-fdebug-prefix-map=${build_dir}=/IDF_BUILD")

        # Generate mapping for component paths
        set(gdbinit_file_lines)
        foreach(component_interface ${component_interfaces})
            __idf_component_get_property_unchecked(component_name ${component_interface} COMPONENT_NAME)
            __idf_component_get_property_unchecked(component_dir ${component_interface} COMPONENT_DIR)

            string(TOUPPER ${component_name} component_name_uppercase)
            set(substituted_path "/COMPONENT_${component_name_uppercase}_DIR")
            list(APPEND prefix_map_compile_options "-fdebug-prefix-map=${component_dir}=${substituted_path}")
            string(APPEND gdbinit_file_lines "set substitute-path ${substituted_path} ${component_dir}\n")
        endforeach()

        # Mapping for toolchain path
        execute_process(
            COMMAND ${CMAKE_C_COMPILER} -print-sysroot
            OUTPUT_VARIABLE compiler_sysroot
        )
        if(compiler_sysroot STREQUAL "")
            idf_die("Failed to determine toolchain sysroot")
        endif()
        string(STRIP "${compiler_sysroot}" compiler_sysroot)
        get_filename_component(compiler_sysroot "${compiler_sysroot}/.." REALPATH)
        list(APPEND prefix_map_compile_options "-fdebug-prefix-map=${compiler_sysroot}=/TOOLCHAIN")
        string(APPEND gdbinit_file_lines "set substitute-path /TOOLCHAIN ${compiler_sysroot}\n")
    else()
        set(gdbinit_file_lines "# There is no prefix map defined for the project.\n")
    endif()
    list(APPEND compile_options ${prefix_map_compile_options})
    # Write the prefix_map file even if it is empty.
    file(MAKE_DIRECTORY ${gdbinit_dir})
    file(WRITE "${gdbinit_path}" "${gdbinit_file_lines}")

    if(CONFIG_APP_REPRODUCIBLE_BUILD AND CONFIG_COMPILER_LTO_LINKTIME AND set_compiler_lto)
        # LTO generates code at link time, where the path remapping applied to
        # compile_options doesn't take effect, so pass it to the linker as well.
        # -save-temps keeps LTRANS objects out of $TMPDIR, and a pinned random
        # seed makes LTO bytecode byte-identical. See the commit message of
        # "feat(build): add options to enable link-time optimization (LTO)"
        # for details.
        list(APPEND link_options ${prefix_map_compile_options})
        list(APPEND link_options "-save-temps")
        list(APPEND compile_options "-frandom-seed=1")
    endif()

    idf_build_set_property(GDBINIT_FILES_PREFIX_MAP "${gdbinit_path}")
    idf_build_set_property(COMPILE_OPTIONS "${compile_options}" APPEND)
    idf_build_set_property(C_COMPILE_OPTIONS "${c_compile_options}" APPEND)
    idf_build_set_property(CXX_COMPILE_OPTIONS "${cxx_compile_options}" APPEND)
    idf_build_set_property(ASM_COMPILE_OPTIONS "${asm_compile_options}" APPEND)
    idf_build_set_property(COMPILE_DEFINITIONS "${compile_definitions}" APPEND)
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
