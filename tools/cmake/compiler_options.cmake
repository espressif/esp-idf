# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0

# Functions that set the compiler and linker options of the build.

include_guard(GLOBAL)

#[[
    __get_allowed_compiler_features(<optimization_var> <kasan_var> <lto_var>)

    *optimization_var[out]*

        A true value when the build uses the compiler optimization flags of sdkconfig.

    *kasan_var[out]*

        A true value when the build may use Kernel Address Sanitizer (KASAN)
        instrumentation.

    *lto_var[out]*

        A true value when the build may use link-time optimization (LTO).

    Get the compiler features that the build allows, so that one function
    decides which builds turn off the compiler optimization flags, KASAN
    instrumentation or LTO.
    A subproject that __init_project_configuration() configures turns a feature
    off with the SET_COMPILER_OPTIMIZATION, SET_COMPILER_KASAN or
    SET_COMPILER_LTO build property set to NO. An unset property allows the
    feature. In the root CMakeLists.txt build, the bootloader and the ESP-TEE
    build without KASAN and LTO. The bootloader and the ESP-TEE run before
    kasan_init_shadow() and have no KASAN runtime.
#]]
function(__get_allowed_compiler_features optimization_var kasan_var lto_var)
    if(IDF_BUILD_V2)
        idf_build_get_property(set_compiler_optimization SET_COMPILER_OPTIMIZATION)
        if(NOT DEFINED set_compiler_optimization OR set_compiler_optimization STREQUAL "")
            set(set_compiler_optimization YES)
        endif()
        idf_build_get_property(set_compiler_kasan SET_COMPILER_KASAN)
        if(NOT DEFINED set_compiler_kasan OR set_compiler_kasan STREQUAL "")
            set(set_compiler_kasan YES)
        endif()
        idf_build_get_property(set_compiler_lto SET_COMPILER_LTO)
        if(NOT DEFINED set_compiler_lto OR set_compiler_lto STREQUAL "")
            set(set_compiler_lto YES)
        endif()
    else()
        set(set_compiler_optimization YES)
        set(set_compiler_kasan YES)
        set(set_compiler_lto YES)
        if(BOOTLOADER_BUILD OR ESP_TEE_BUILD)
            set(set_compiler_kasan NO)
            set(set_compiler_lto NO)
        endif()
    endif()
    set(${optimization_var} "${set_compiler_optimization}" PARENT_SCOPE)
    set(${kasan_var} "${set_compiler_kasan}" PARENT_SCOPE)
    set(${lto_var} "${set_compiler_lto}" PARENT_SCOPE)
endfunction()

#[[
    __set_default_compiler_options()

    Add the default compile options and definitions, which are independent of
    sdkconfig, to the build properties.
#]]
function(__set_default_compiler_options)
    unset(compile_definitions)
    unset(compile_options)
    unset(c_compile_options)
    unset(cxx_compile_options)

    list(APPEND compile_definitions "_GNU_SOURCE")

    # The root CMakeLists.txt build adds -Werror in this function.
    # __init_compiler_options() selects -Werror or -Werror=all for the builds that __init_project_configuration()
    # configures.
    list(APPEND compile_options     "-ffunction-sections"
                                    "-fdata-sections"
                                    # warning-related flags
                                    "-Wall")
    if(NOT IDF_BUILD_V2)
        list(APPEND compile_options "-Werror")
    endif()
    list(APPEND compile_options     "-Wno-error=unused-function"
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

    # __init_compiler_options() sets the language standard for the builds that __init_project_configuration()
    # configures.
    if(NOT IDF_BUILD_V2 AND NOT IDF_TARGET STREQUAL "linux")
        # Building for chip targets: we use a known version of the toolchain.
        # Use latest supported versions.
        # For Linux target -std settings, refer to the linux component's
        # CMakeLists.txt, which checks the host compiler support.
        # Please update docs/en/api-guides/c.rst, docs/en/api-guides/cplusplus.rst and
        # tools/test_apps/system/cxx_build_test/main/test_cxx_standard.cpp when changing this.
        list(APPEND c_compile_options   "-std=gnu23")
        list(APPEND cxx_compile_options "-std=gnu++26")
    endif()

    idf_build_set_property(COMPILE_DEFINITIONS "${compile_definitions}" APPEND)
    idf_build_set_property(COMPILE_OPTIONS "${compile_options}" APPEND)
    idf_build_set_property(C_COMPILE_OPTIONS "${c_compile_options}" APPEND)
    idf_build_set_property(CXX_COMPILE_OPTIONS "${cxx_compile_options}" APPEND)
endfunction()

#[[
    __init_compiler_options()

    Add the compiler and linker options that depend on sdkconfig to the build
    properties and to the toolchain flags. The option lists start from the
    variables of the same name in the scope of the caller, which a toolchain
    file can fill.
#]]
function(__init_compiler_options)
    get_property(enabled_languages GLOBAL PROPERTY ENABLED_LANGUAGES)

    set(c_enabled OFF)
    if(C IN_LIST enabled_languages)
        set(c_enabled ON)
    endif()

    set(cxx_enabled OFF)
    if(CXX IN_LIST enabled_languages)
        set(cxx_enabled ON)
    endif()

    __get_allowed_compiler_features(set_compiler_optimization set_compiler_kasan set_compiler_lto)

    # With CONFIG_COMPILER_DISABLE_DEFAULT_ERRORS set and a compiler other than Clang, the root CMakeLists.txt build
    # replaces -Werror in the COMPILE_OPTIONS build property with -Werror=all. The builds that
    # __init_project_configuration() configures append -Werror or -Werror=all.
    if(CONFIG_COMPILER_DISABLE_DEFAULT_ERRORS AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        if(IDF_BUILD_V2)
            list(APPEND compile_options "-Werror=all")
        else()
            idf_build_replace_option_from_property(COMPILE_OPTIONS "-Werror" "-Werror=all")
        endif()
    elseif(IDF_BUILD_V2)
        list(APPEND compile_options "-Werror")
    endif()

    if(set_compiler_optimization)
        if(BOOTLOADER_BUILD AND NOT IDF_BUILD_V2)
            if(CONFIG_BOOTLOADER_COMPILER_OPTIMIZATION_SIZE)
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
            elseif(CONFIG_BOOTLOADER_COMPILER_OPTIMIZATION_DEBUG)
                list(APPEND compile_options "-Og")
                if(CMAKE_C_COMPILER_ID MATCHES "GNU" AND NOT CONFIG_IDF_TARGET_LINUX)
                    list(APPEND compile_options "-fno-shrink-wrap")  # Disable shrink-wrapping to reduce binary size
                endif()
            elseif(CONFIG_BOOTLOADER_COMPILER_OPTIMIZATION_PERF)
                list(APPEND compile_options "-O2")
            endif()
        elseif(ESP_TEE_BUILD AND NOT IDF_BUILD_V2)
            if(CMAKE_C_COMPILER_ID MATCHES "Clang")
                list(APPEND compile_options "-Oz")
            else()
                list(APPEND compile_options "-Os")
                list(APPEND compile_options "-freorder-blocks")
            endif()
        else()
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
    endif()

    if(cxx_enabled)
        if(CONFIG_COMPILER_CXX_EXCEPTIONS)
            list(APPEND cxx_compile_options "-fexceptions")
        else()
            list(APPEND cxx_compile_options "-fno-exceptions")
        endif()
    endif()

    # With the GCC toolchain, the root CMakeLists.txt build sets the RTTI option only in the toolchain flags below. The
    # builds that __init_project_configuration() configures add the RTTI option to cxx_compile_options and
    # link_options as well, so that the build tool rebuilds the objects when CONFIG_COMPILER_CXX_RTTI changes. The
    # build tool does not track the content of the toolchain response files. With other toolchains, every build sets
    # the RTTI option only in cxx_compile_options and link_options.
    if(cxx_enabled AND (IDF_BUILD_V2 OR NOT CONFIG_IDF_TOOLCHAIN_GCC)) # TODO IDF-14338
        if(CONFIG_COMPILER_CXX_RTTI)
            list(APPEND cxx_compile_options "-frtti")
        else()
            list(APPEND cxx_compile_options "-fno-rtti")
            list(APPEND link_options "-fno-rtti")  # used to invoke correct multilib variant (no-rtti) during linking
        endif()
    endif()

    # The compiler ABI detection reads the toolchain flags to find the implicit link directories. With the GCC
    # toolchain, the root CMakeLists.txt reruns the compiler ABI detection after this function. For the builds that
    # __init_project_configuration() configures, components/esp_libc/project_include.cmake reruns the detection.
    # Subprojects that receive their toolchain from the parent build, with IDF_CUSTOM_TOOLCHAIN set, keep their
    # toolchain flags.
    if(CONFIG_IDF_TOOLCHAIN_GCC AND NOT (IDF_BUILD_V2 AND IDF_CUSTOM_TOOLCHAIN))
        if(CONFIG_COMPILER_CXX_RTTI)
            idf_toolchain_remove_flags(CXX_COMPILE_OPTIONS "-fno-rtti"
                                       LINK_OPTIONS "-fno-rtti")
        else()
            idf_toolchain_add_flags(CXX_COMPILE_OPTIONS "-fno-rtti"
                                    LINK_OPTIONS "-fno-rtti")
        endif()
    endif()

    if(CONFIG_COMPILER_SAVE_RESTORE_LIBCALLS)
        list(APPEND compile_options "-msave-restore")
    endif()

    if(CMAKE_C_COMPILER_ID MATCHES "GNU")
        list(APPEND c_compile_options "-Wno-old-style-declaration")
    endif()

    # The root CMakeLists.txt build sets the language standard in __set_default_compiler_options().
    # Building for chip targets: we use a known version of the toolchain.
    # Use latest supported versions by default. For Linux target -std settings,
    # refer to the linux component's CMakeLists.txt, which checks the host
    # compiler support.
    # Please update docs/en/api-guides/c.rst, docs/en/api-guides/cplusplus.rst and
    # tools/test_apps/system/cxx_build_test/main/test_cxx_standard.cpp when changing this.
    if(IDF_BUILD_V2)
        if(c_enabled)
            list(APPEND c_compile_options "-std=gnu23")
        endif()
        if(cxx_enabled)
            list(APPEND cxx_compile_options "-std=gnu++26")
        endif()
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
    if(compiler_cxx_trivial_auto_var_init AND cxx_enabled AND NOT (IDF_BUILD_V2 AND IDF_CUSTOM_TOOLCHAIN))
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

    # Kernel Address Sanitizer (CONFIG_COMPILER_KASAN) instruments every memory
    # load and store with a shadow-memory check. The C and C++ options hold
    # -fsanitize, because the assembler does not accept it. tools/cmake/kasan.cmake
    # lists the low-level components that are built without the instrumentation.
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

    # __init_project_configuration() adds the path remapping options after the linker options.
    if(NOT IDF_BUILD_V2)
        __generate_prefix_map(prefix_map_compile_options lto_compile_options lto_link_options)
        list(APPEND compile_options ${prefix_map_compile_options})
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC12_WARNINGS)
        list(APPEND compile_options "-Wno-address"
                                    "-Wno-use-after-free")
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC13_WARNINGS)
        list(APPEND compile_options "-Wno-xor-used-as-pow")
        list(APPEND c_compile_options "-Wno-enum-int-mismatch")
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC14_WARNINGS)
        list(APPEND compile_options "-Wno-calloc-transposed-args")
    endif()

    if(CONFIG_COMPILER_DISABLE_GCC15_WARNINGS)
        list(APPEND c_compile_options "-Wno-unterminated-string-initialization")
        list(APPEND c_compile_options "-Wno-header-guard")
    endif()

    # CONFIG_COMPILER_DISABLE_GCC13_WARNINGS and CONFIG_COMPILER_DISABLE_GCC15_WARNINGS both turn off the self-move
    # and dangling-reference warnings.
    if(CONFIG_COMPILER_DISABLE_GCC13_WARNINGS OR CONFIG_COMPILER_DISABLE_GCC15_WARNINGS)
        list(APPEND cxx_compile_options "-Wno-self-move")
        if(CONFIG_COMPILER_DISABLE_GCC15_WARNINGS)
            list(APPEND cxx_compile_options "-Wno-template-body")
        endif()
        list(APPEND cxx_compile_options "-Wno-dangling-reference")
        if(CONFIG_COMPILER_DISABLE_GCC15_WARNINGS)
            list(APPEND cxx_compile_options "-Wno-defaulted-function-deleted")
        endif()
    endif()

    # GCC-specific options
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        list(APPEND compile_options "-fstrict-volatile-bitfields")
        if(CONFIG_COMPILER_STATIC_ANALYZER)
            list(APPEND compile_options "-fanalyzer")
        endif()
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

        # __init_project_configuration() adds the reproducible build options for LTO after the linker options.
        if(NOT IDF_BUILD_V2)
            list(APPEND link_options ${lto_link_options})
            list(APPEND compile_options ${lto_compile_options})
        endif()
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

    idf_build_set_property(COMPILE_OPTIONS "${compile_options}" APPEND)
    idf_build_set_property(C_COMPILE_OPTIONS "${c_compile_options}" APPEND)
    idf_build_set_property(CXX_COMPILE_OPTIONS "${cxx_compile_options}" APPEND)
    idf_build_set_property(ASM_COMPILE_OPTIONS "${asm_compile_options}" APPEND)
    idf_build_set_property(COMPILE_DEFINITIONS "${compile_definitions}" APPEND)
    idf_build_set_property(LINK_OPTIONS "${link_options}" APPEND)

    # The components that the root CMakeLists.txt adds with add_subdirectory() inherit the variables of the root
    # CMakeLists.txt. Return the lists to the scope of the caller.
    if(NOT IDF_BUILD_V2)
        foreach(var compile_options c_compile_options cxx_compile_options compile_definitions link_options
                prefix_map_compile_options compiler_cxx_trivial_auto_var_init)
            if(DEFINED ${var})
                set(${var} "${${var}}" PARENT_SCOPE)
            endif()
        endforeach()
    endif()
endfunction()

#[[
    __generate_prefix_map(<compile_options_var> <lto_compile_options_var> <lto_link_options_var>)

    *compile_options_var[out]*

        Compile options that remap the paths to fixed names.

    *lto_compile_options_var[out]*

        Compile options for a reproducible build with link-time optimization.

    *lto_link_options_var[out]*

        Link options for a reproducible build with link-time optimization.

    Generate the options that remap the paths of the build to fixed names, so
    that the binaries and the path macros stay the same for every location of
    the project, ESP-IDF and the toolchain. The options are generated when
    CONFIG_COMPILER_HIDE_PATHS_MACROS or CONFIG_APP_REPRODUCIBLE_BUILD is set.
    Write the gdbinit prefix_map file, which maps the fixed names back to the
    real paths for the debugger, and set the GDBINIT_FILES_PREFIX_MAP build
    property.

    The root CMakeLists.txt build converts the paths to the CMake format. The
    same build maps only the components outside IDF_PATH and adds /IDF,
    /IDF_PROJECT and /IDF_BUILD to the gdbinit file.
    __init_project_configuration() maps every discovered component.
#]]
function(__generate_prefix_map compile_options_var lto_compile_options_var lto_link_options_var)
    set(compile_options)
    idf_build_get_property(idf_path IDF_PATH)
    if(IDF_BUILD_V2)
        idf_build_get_property(project_dir PROJECT_DIR)
        idf_build_get_property(build_dir BUILD_DIR)
        idf_build_get_property(components COMPONENT_INTERFACES)
    else()
        set(project_dir "${PROJECT_DIR}")
        set(build_dir "${BUILD_DIR}")
        idf_build_get_property(components BUILD_COMPONENTS)
    endif()
    set(gdbinit_dir ${build_dir}/gdbinit)
    set(gdbinit_path "${gdbinit_dir}/prefix_map")

    set(source_map_dir "${CMAKE_SOURCE_DIR}")
    set(idf_map_dir "${idf_path}")
    set(project_map_dir "${project_dir}")
    set(build_map_dir "${build_dir}")
    if(NOT IDF_BUILD_V2)
        file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}" source_map_dir)
        file(TO_CMAKE_PATH "${idf_path}" idf_map_dir)
        file(TO_CMAKE_PATH "${project_dir}" project_map_dir)
        file(TO_CMAKE_PATH "${build_dir}" build_map_dir)
    endif()

    if(CONFIG_COMPILER_HIDE_PATHS_MACROS)
        list(APPEND compile_options "-fmacro-prefix-map=${source_map_dir}=.")
        list(APPEND compile_options "-fmacro-prefix-map=${idf_map_dir}=/IDF")
    endif()

    if(CONFIG_APP_REPRODUCIBLE_BUILD)
        list(APPEND compile_options "-fdebug-prefix-map=${idf_map_dir}=/IDF")
        list(APPEND compile_options "-fdebug-prefix-map=${project_map_dir}=/IDF_PROJECT")
        list(APPEND compile_options "-fdebug-prefix-map=${build_map_dir}=/IDF_BUILD")

        set(gdbinit_file_lines)
        if(NOT IDF_BUILD_V2)
            string(APPEND gdbinit_file_lines "set substitute-path /IDF ${idf_path}\n")
            string(APPEND gdbinit_file_lines "set substitute-path /IDF_PROJECT ${project_dir}\n")
            string(APPEND gdbinit_file_lines "set substitute-path /IDF_BUILD ${build_dir}\n")
        endif()

        foreach(component ${components})
            if(IDF_BUILD_V2)
                __idf_component_get_property_unchecked(component_name ${component} COMPONENT_NAME)
                __idf_component_get_property_unchecked(component_dir ${component} COMPONENT_DIR)
                set(component_map_dir "${component_dir}")
            else()
                set(component_name ${component})
                idf_component_get_property(component_dir ${component_name} COMPONENT_DIR)
                file(TO_CMAKE_PATH "${component_dir}" component_map_dir)
                # The /IDF mapping covers the components inside IDF_PATH.
                file(RELATIVE_PATH component_rel_dir "${idf_map_dir}" "${component_map_dir}")
                if(NOT component_rel_dir MATCHES "^\\.\\.(/|$)")
                    continue()
                endif()
            endif()
            string(TOUPPER ${component_name} component_name_uppercase)
            set(substituted_path "/COMPONENT_${component_name_uppercase}_DIR")
            list(APPEND compile_options "-fdebug-prefix-map=${component_map_dir}=${substituted_path}")
            string(APPEND gdbinit_file_lines "set substitute-path ${substituted_path} ${component_dir}\n")
        endforeach()

        execute_process(
            COMMAND ${CMAKE_C_COMPILER} -print-sysroot
            OUTPUT_VARIABLE compiler_sysroot
        )
        if(compiler_sysroot STREQUAL "")
            if(IDF_BUILD_V2)
                idf_die("Failed to determine toolchain sysroot")
            else()
                message(FATAL_ERROR "Failed to determine toolchain sysroot")
            endif()
        endif()
        string(STRIP "${compiler_sysroot}" compiler_sysroot)
        get_filename_component(compiler_sysroot "${compiler_sysroot}/.." REALPATH)
        set(compiler_sysroot_map_dir "${compiler_sysroot}")
        if(NOT IDF_BUILD_V2)
            file(TO_CMAKE_PATH "${compiler_sysroot}" compiler_sysroot_map_dir)
        endif()
        list(APPEND compile_options "-fdebug-prefix-map=${compiler_sysroot_map_dir}=/TOOLCHAIN")
        string(APPEND gdbinit_file_lines "set substitute-path /TOOLCHAIN ${compiler_sysroot}\n")
    else()
        set(gdbinit_file_lines "# There is no prefix map defined for the project.\n")
    endif()
    # Write the prefix_map file even if it is empty.
    file(MAKE_DIRECTORY ${gdbinit_dir})
    file(WRITE "${gdbinit_path}" "${gdbinit_file_lines}")
    idf_build_set_property(GDBINIT_FILES_PREFIX_MAP "${gdbinit_path}")

    set(lto_compile_options)
    set(lto_link_options)
    __get_allowed_compiler_features(optimization_allowed kasan_allowed lto_allowed)
    if(CONFIG_APP_REPRODUCIBLE_BUILD AND CONFIG_COMPILER_LTO_LINKTIME AND lto_allowed)
        # LTO generates code at link time, where the path remapping applied to
        # compile_options doesn't take effect, so pass it to the linker as well.
        # -save-temps keeps LTRANS objects out of $TMPDIR, and a pinned random
        # seed makes LTO bytecode byte-identical. See the commit message of
        # "feat(build): add options to enable link-time optimization (LTO)"
        # for details.
        set(lto_link_options ${compile_options} "-save-temps")
        set(lto_compile_options "-frandom-seed=1")
    endif()

    set(${compile_options_var} ${compile_options} PARENT_SCOPE)
    set(${lto_compile_options_var} ${lto_compile_options} PARENT_SCOPE)
    set(${lto_link_options_var} ${lto_link_options} PARENT_SCOPE)
endfunction()

#[[
    __get_compile_time_lto_option(<var>)

    *var[out]*

        The compile option, or an empty string.

    Get the compile option that compiles a component library with LTO, so that
    CONFIG_COMPILER_LTO_COMPILETIME and the LTO opt-out of the build have one
    definition.
#]]
function(__get_compile_time_lto_option var)
    __get_allowed_compiler_features(optimization_allowed kasan_allowed lto_allowed)
    set(lto_option "")
    if(CONFIG_COMPILER_LTO_COMPILETIME AND lto_allowed)
        set(lto_option "-flto=auto")
    endif()
    set(${var} "${lto_option}" PARENT_SCOPE)
endfunction()
