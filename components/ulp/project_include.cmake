if(IDF_BUILD_V2 AND __ULP_BUILDV2)
    return()
endif()

# ulp_embed_binary
#
# Create ULP binary and embed into the application.

function(__setup_ulp_project app_name project_path prefix prefix_append_bin_name type binary_names
                             s_sources exp_dep_srcs linker_script)
    # ulp_subproject_add() gives more arguments. The first is TRUE to give
    # the ULP program a configuration of its own, or FALSE to build it with the
    # application's configuration. The second is the path given to SDKCONFIG, and
    # the others are the config options given to CONFIG_OPTIONS. The arguments are
    # positional, so that a path equal to a keyword is kept as a path.
    set(ARG_OWN_CONFIG FALSE)
    set(ARG_SDKCONFIG "")
    set(ARG_CONFIG_OPTIONS "")
    if(ARGC GREATER 9)
        set(ARG_OWN_CONFIG "${ARGV9}")
        set(ARG_SDKCONFIG "${ARGV10}")
        set(ARG_CONFIG_OPTIONS "${ARGN}")
        list(REMOVE_AT ARG_CONFIG_OPTIONS 0 1)
    endif()

    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        set(ulp_subproject_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/subproject")
        set(sources "")
        spaces2list(s_sources)
        foreach(source ${s_sources})
            get_filename_component(source ${source} ABSOLUTE BASE_DIR ${CMAKE_CURRENT_LIST_DIR})
            list(APPEND sources ${source})
        endforeach()

        # In cmakev2, anchor the ULP sub-project's binary dir to the parent's
        # BUILD_DIR so it is not nested under the component that happened to
        # register it, and so that wiping the parent build dir removes the ULP
        # artifacts.
        if(IDF_BUILD_V2)
            idf_build_get_property(build_dir BUILD_DIR)
            set(ulp_binary_dir "${build_dir}/subprojects/${app_name}")
        else()
            set(ulp_binary_dir "${CMAKE_CURRENT_BINARY_DIR}/${app_name}")
        endif()

        # Full ULP subprojects may emit multiple binaries. Embed each declared
        # output in the main app so runtime code can choose which ULP program
        # to load.
        foreach(binary_name IN LISTS binary_names)
            set(ulp_artifacts_prefix ${ulp_binary_dir}/${binary_name})

            list(APPEND ulp_artifacts
                ${ulp_artifacts_prefix}.bin
                ${ulp_artifacts_prefix}.ld
                ${ulp_artifacts_prefix}.h)

            list(APPEND ulp_artifacts_extras
                ${ulp_artifacts_prefix}.map
                ${ulp_artifacts_prefix}.sym
                ${ulp_binary_dir}/${binary_name}.elf)
        endforeach()

        idf_build_get_property(idf_path IDF_PATH)
        idf_build_get_property(idf_target IDF_TARGET)
        idf_build_get_property(python PYTHON)
        idf_build_get_property(extra_cmake_args EXTRA_CMAKE_ARGS)

        if((CONFIG_ULP_COPROC_TYPE_RISCV STREQUAL "y") AND (CONFIG_ULP_COPROC_TYPE_FSM STREQUAL "y"))
            message(STATUS "Both RISCV and FSM are enabled, using '${type}' toolchain for ${app_name} ULP project.")
        endif()

        __ulp_resolve_toolchain_type(toolchain_type "${type}")
        if(NOT type OR NOT type STREQUAL toolchain_type)
            if(type)
                set(problem "TYPE ${type} of the ULP project '${app_name}' is not enabled in the configuration.")
            else()
                set(problem "No ULP type is enabled in the configuration for the ULP project '${app_name}'.")
            endif()
            # Print a warning and continue, so that menuconfig can be opened to enable the type.
            message(WARNING "${problem} Enable CONFIG_ULP_COPROC_ENABLED and the type of the ULP project in "
                            "menuconfig. If TYPE is given in your CMakeLists.txt file, check that TYPE is correct.")
        endif()

        if(toolchain_type STREQUAL "riscv")
            set(TOOLCHAIN_FLAG ${ulp_subproject_dir}/components/ulp_riscv/toolchain-ulp-riscv.cmake)
        elseif(toolchain_type STREQUAL "fsm")
            set(TOOLCHAIN_FLAG ${ulp_subproject_dir}/components/ulp_fsm/toolchain-${idf_target}-ulp.cmake)
        elseif(toolchain_type STREQUAL "lp_core")
            set(TOOLCHAIN_FLAG ${ulp_subproject_dir}/components/lp_core/toolchain-lp-core-riscv.cmake)
        endif()

        set(ulp_project_args)
        if(IDF_BUILD_V2)
            set(ulp_project_args
                -DIDF_DEFAULT_PROJECT_NAME=${app_name}
                -DULP_APP_NAME=${app_name}
                -DCMAKE_MODULE_PATH=${ulp_subproject_dir}
                # Internal marker for ULP child component graphs. Only the
                # IDF_BUILD_V2 path sets it for now.
                -D__ULP_BUILDV2=1
                -DULP_PREFIX_APPEND_BIN_NAME=${prefix_append_bin_name}
                # All ULP child builds use ULP-specific toolchain files today.
                # LP core and ULP RISC-V are GCC-based and could eventually
                # share more of the normal IDF app toolchain response-file
                # setup, but keep them under IDF_CUSTOM_TOOLCHAIN for now.
                -DIDF_CUSTOM_TOOLCHAIN=1
                -DIDF_PARENT_BUILD_DIR=${build_dir}
                -DDEPENDENCIES_LOCK=${ulp_binary_dir}/dependencies.lock)
            if(s_sources)
                list(APPEND ulp_project_args
                    -DULP_S_SOURCES=$<TARGET_PROPERTY:${app_name},ULP_SOURCES>)
            endif()
            if(DEFINED COMPONENT_TARGET AND TARGET ${COMPONENT_TARGET})
                # Backward compatibility for existing ULP subprojects that
                # include headers from the parent component. New full
                # subprojects should declare their own component include
                # directories and dependencies instead.
                list(APPEND ulp_project_args
                    -DCOMPONENT_INCLUDES=$<TARGET_PROPERTY:${COMPONENT_TARGET},INTERFACE_INCLUDE_DIRECTORIES>)
            endif()
            if(COMPONENT_DIR)
                list(APPEND ulp_project_args
                    -DCOMPONENT_DIR=${COMPONENT_DIR})
            endif()
        else()
            list(APPEND ulp_project_args
                -DULP_S_SOURCES=$<TARGET_PROPERTY:${app_name},ULP_SOURCES>
                -DULP_APP_NAME=${app_name}
                -DCOMPONENT_DIR=${COMPONENT_DIR}
                -DCOMPONENT_INCLUDES=$<TARGET_PROPERTY:${COMPONENT_TARGET},INTERFACE_INCLUDE_DIRECTORIES>
                -DSDKCONFIG_HEADER=${SDKCONFIG_HEADER}
                -DSDKCONFIG_CMAKE=${SDKCONFIG_CMAKE}
                # The v1 ULP child resolves include(IDFULPProject) via the module path.
                -DCMAKE_MODULE_PATH=${ulp_subproject_dir})
        endif()

        # Only components/ulp/subproject reads CCACHE_ENABLE.
        if(project_path STREQUAL ulp_subproject_dir)
            list(APPEND extra_cmake_args -DCCACHE_ENABLE=${CCACHE_ENABLE})
        endif()

        # A ULP program with a configuration of its own imports the
        # application's value of the config options below. The ULP program
        # compiles sources that the application also compiles, lays out memory
        # that the application reserves or shares with the ULP program, and
        # uses the clock source, console UART and C library of the application.
        # A config option that kconfgen derives from others cannot be imported, so the
        # ones it is derived from are listed, with every config option of a
        # choice. A program built with the application's configuration reads
        # them from it.
        if(ARG_OWN_CONFIG)
            set(ulp_main_app_options CONFIG_ULP_COPROC_ENABLED
                                     CONFIG_ULP_COPROC_TYPE_FSM
                                     CONFIG_ULP_COPROC_TYPE_RISCV
                                     CONFIG_ULP_COPROC_TYPE_LP_CORE
                                     CONFIG_ULP_COPROC_RESERVE_MEM
                                     CONFIG_ULP_COPROC_RUN_FROM_HP_MEM
                                     CONFIG_ULP_COPROC_RESERVE_HP_MEM_BYTES
                                     # The application and the ULP RISC-V program use
                                     # the same I2C timeout.
                                     CONFIG_ULP_RISCV_I2C_RW_TIMEOUT
                                     # The RTC memory the bootloader reserves.
                                     CONFIG_BOOTLOADER_FACTORY_RESET
                                     CONFIG_BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP
                                     CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC
                                     CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC_SIZE
                                     # CONFIG_BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP
                                     # depends on these.
                                     CONFIG_SECURE_BOOT
                                     CONFIG_SECURE_BOOT_INSECURE
                                     # The spinlock shared in RTC memory is laid out
                                     # for the number of cores.
                                     CONFIG_FREERTOS_UNICORE
                                     # ESP-TEE hides
                                     # CONFIG_ULP_COPROC_RUN_FROM_HP_MEM.
                                     CONFIG_SECURE_ENABLE_TEE
                                     # The ESP32-P4 revision decides where HP memory
                                     # ends and how much RTC memory is reserved.
                                     CONFIG_ESP32P4_SELECTS_REV_LESS_V3
                                     CONFIG_ESP32P4_REV_MIN_0
                                     CONFIG_ESP32P4_REV_MIN_1
                                     CONFIG_ESP32P4_REV_MIN_100
                                     CONFIG_ESP32P4_REV_MIN_300
                                     CONFIG_ESP32P4_REV_MIN_301
                                     # The LP core delays are computed from this clock
                                     # source.
                                     CONFIG_RTC_FAST_CLK_SRC_RC_FAST
                                     CONFIG_RTC_FAST_CLK_SRC_XTAL
                                     # With CONFIG_ULP_HP_UART_CONSOLE_PRINT, the LP
                                     # core print functions write to the console UART.
                                     CONFIG_ESP_CONSOLE_UART_DEFAULT
                                     CONFIG_ESP_CONSOLE_USB_CDC
                                     CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
                                     CONFIG_ESP_CONSOLE_UART_CUSTOM
                                     CONFIG_ESP_CONSOLE_NONE
                                     CONFIG_ESP_CONSOLE_UART_CUSTOM_NUM_0
                                     CONFIG_ESP_CONSOLE_UART_CUSTOM_NUM_1
                                     # ADD_PICOLIBC_SPECS below selects the C library
                                     # that the application uses.
                                     CONFIG_LIBC_NEWLIB
                                     CONFIG_LIBC_PICOLIBC)
            # The RTC memory the ROM keeps for a secure boot fast wake up.
            if(CONFIG_ESP_ROM_SUPPORT_SECURE_BOOT_FAST_WAKEUP)
                list(APPEND ulp_main_app_options CONFIG_SECURE_BOOT_V1_ENABLED
                                                 CONFIG_SECURE_BOOT_V2_ENABLED
                                                 CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT
                                                 CONFIG_SECURE_SIGNED_APPS_ECDSA_SCHEME
                                                 CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME
                                                 CONFIG_SECURE_SIGNED_APPS_ECDSA_V2_SCHEME
                                                 CONFIG_SECURE_BOOT_ECDSA_KEY_LEN_256_BITS
                                                 CONFIG_SECURE_BOOT_ECDSA_KEY_LEN_384_BITS
                                                 CONFIG_SECURE_BOOT_V2_FORCE_ENABLE_ECDSA)
            endif()
            # These config options are declared by the ULP components in
            # subproject/components. They are kept in the application's
            # configuration and imported, so that existing projects keep working.
            list(APPEND ulp_main_app_options CONFIG_ULP_ROM_PRINT_ENABLE
                                             CONFIG_ULP_LP_CORE_MEMPROT
                                             CONFIG_ULP_PANIC_OUTPUT_ENABLE
                                             CONFIG_ULP_HP_UART_CONSOLE_PRINT
                                             CONFIG_ULP_RISCV_INTERRUPT_ENABLE
                                             CONFIG_ULP_RISCV_UART_BAUDRATE)
            # The derived config options the ULP program reads. They are not
            # imported but checked, so the build stops if the ULP program
            # derives another value, for example because an option they depend
            # on is missing above.
            list(APPEND ulp_main_app_options CONFIG_ULP_SHARED_MEM
                                             CONFIG_BOOTLOADER_RESERVE_RTC_MEM
                                             CONFIG_BOOTLOADER_RESERVE_RTC_SIZE
                                             CONFIG_SECURE_BOOT_ROM_FAST_WAKE_RESERVE_SIZE
                                             CONFIG_FREERTOS_NUMBER_OF_CORES
                                             CONFIG_P4_REV3_MSPI_CRASH_AFTER_POWER_UP_WORKAROUND
                                             CONFIG_P4_REV3_MSPI_WORKAROUND_SIZE
                                             CONFIG_ESP_CONSOLE_UART_NUM)
            # The list covers every target. A config option the application
            # does not have is left out.
            set(ulp_imported_options)
            foreach(option IN LISTS ulp_main_app_options)
                if(DEFINED ${option})
                    list(APPEND ulp_imported_options ${option})
                endif()
            endforeach()
            # The application's own config options that the ULP program uses,
            # given to ulp_subproject_add().
            list(APPEND ulp_imported_options ${ARG_CONFIG_OPTIONS})
            list(REMOVE_DUPLICATES ulp_imported_options)
            set(add_project idf_subproject_add)
            set(add_project_options CONFIG_OPTIONS ${ulp_imported_options})
            if(NOT "${ARG_SDKCONFIG}" STREQUAL "")
                list(APPEND add_project_options SDKCONFIG "${ARG_SDKCONFIG}")
            endif()
            list(APPEND add_project_options EXTERNALPROJECT_OPTIONS)
        elseif(IDF_BUILD_V2)
            # Build the ULP program with the application's configuration. A ULP
            # project that includes IDFULPProject reads SDKCONFIG_HEADER and
            # SDKCONFIG_CMAKE given here. The ULP program of ulp_embed_binary
            # reads ULP_PARENT_SDKCONFIG_HEADER.
            set(add_project idf_subproject_add)
            set(add_project_options SHARED_CONFIG EXTERNALPROJECT_OPTIONS)
            list(APPEND ulp_project_args -DSDKCONFIG_HEADER=${SDKCONFIG_HEADER}
                                         -DSDKCONFIG_CMAKE=${SDKCONFIG_CMAKE}
                                         -DULP_PARENT_SDKCONFIG_HEADER=${SDKCONFIG_HEADER})
        else()
            set(add_project externalproject_add)
            set(add_project_options)
            list(APPEND ulp_project_args -DIDF_TARGET=${idf_target} -DIDF_PATH=${idf_path} -DPYTHON=${python})
        endif()

        # idf_subproject_add() gives the subproject its configuration, and lists
        # a ULP program with a configuration of its own in the application's
        # project_description.json, so that 'idf.py <name>-menuconfig' opens it.
        # idf_subproject_add() sets BINARY_DIR, INSTALL_COMMAND and BUILD_ALWAYS
        # to these values by default. They are given for externalproject_add.
        # LP_CORE_LINKER_SCRIPT is read by the LP-core child to swap in a custom
        # layout, and ignored when empty.
        cmake_language(CALL ${add_project} ${app_name} ${add_project_options}
            SOURCE_DIR ${project_path}
            BINARY_DIR ${ulp_binary_dir}
            INSTALL_COMMAND ""
            # <INSTALL_DIR> is the prefix ExternalProject reserves. The install step is empty.
            CMAKE_ARGS -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
                       -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
                       -DADD_PICOLIBC_SPECS=${CONFIG_LIBC_PICOLIBC}
                       -DULP_VAR_PREFIX=${prefix}
                       -DULP_TYPE=${type}
                       -DLP_CORE_LINKER_SCRIPT=${linker_script}
                       ${ulp_project_args}
                       -DCMAKE_GENERATOR=${CMAKE_GENERATOR}
                       -DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN_FLAG}
                       ${extra_cmake_args}
            BUILD_COMMAND ${CMAKE_COMMAND} --build ${ulp_binary_dir} --target build
            BUILD_BYPRODUCTS ${ulp_artifacts} ${ulp_artifacts_extras} ${ulp_binary_dir}/${app_name}
            BUILD_ALWAYS 1
            )

        if(IDF_BUILD_V2)
            foreach(binary_name IN LISTS binary_names)
                set(ulp_compat_dir "${CMAKE_CURRENT_BINARY_DIR}/${binary_name}")
                foreach(extension IN ITEMS bin ld h map sym elf)
                    set(ulp_compat_artifact "${ulp_compat_dir}/${binary_name}.${extension}")
                    set(ulp_source_artifact "${ulp_binary_dir}/${binary_name}.${extension}")
                    add_custom_command(OUTPUT "${ulp_compat_artifact}"
                        COMMAND ${CMAKE_COMMAND} -E make_directory "${ulp_compat_dir}"
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                                "${ulp_source_artifact}" "${ulp_compat_artifact}"
                        DEPENDS "${ulp_source_artifact}"
                        VERBATIM)
                endforeach()
            endforeach()
        endif()

        # Both build system versions pass ULP_S_SOURCES to the child project
        # through this property; see the generator expression above.
        set_property(TARGET ${app_name} PROPERTY ULP_SOURCES "${sources}")

        spaces2list(exp_dep_srcs)
        if(exp_dep_srcs)
            set_source_files_properties(${exp_dep_srcs} PROPERTIES OBJECT_DEPENDS ${ulp_artifacts})
        endif()

        include_directories(${ulp_binary_dir})

        add_custom_target(${app_name}_artifacts DEPENDS ${app_name})

        add_dependencies(${COMPONENT_LIB} ${app_name}_artifacts)

        foreach(binary_name IN LISTS binary_names)
            target_linker_script(${COMPONENT_LIB} INTERFACE ${ulp_binary_dir}/${binary_name}.ld)
            target_add_binary_data(${COMPONENT_LIB} ${ulp_binary_dir}/${binary_name}.bin BINARY)
        endforeach()
    endif()
endfunction()

function(validate_ulp_type ULP_TYPE)
    if(CONFIG_ULP_COPROC_ENABLED)
        if(NOT CONFIG_ULP_COPROC_TYPE_FSM AND NOT CONFIG_ULP_COPROC_TYPE_RISCV AND NOT CONFIG_ULP_COPROC_TYPE_LP_CORE)
            message(FATAL_ERROR "ULP co-processor is enabled (CONFIG_ULP_COPROC_ENABLED=y), but no ULP type "
                                "is selected. Please enable at least one of: CONFIG_ULP_COPROC_TYPE_FSM, "
                                "CONFIG_ULP_COPROC_TYPE_RISCV, or CONFIG_ULP_COPROC_TYPE_LP_CORE in menuconfig.")
        endif()
    endif()

    if(NOT ULP_TYPE)
        # If the user didn't pass TYPE here and both ULP types are enabled in sdkconfig,
        # require an explicit TYPE to decide which toolchain to use.
        if((CONFIG_ULP_COPROC_TYPE_RISCV STREQUAL "y") AND (CONFIG_ULP_COPROC_TYPE_FSM STREQUAL "y"))
            message(FATAL_ERROR "Both CONFIG_ULP_COPROC_TYPE_FSM and CONFIG_ULP_COPROC_TYPE_RISCV are enabled "
                                "in menuconfig, but TYPE is not given, so the toolchain to use is ambiguous. Add "
                                "TYPE fsm or TYPE riscv to the ulp_embed_binary(), ulp_add_project() or "
                                "ulp_subproject_add() call in your CMakeLists.txt file to select the ULP type.")
        endif()
    endif()
endfunction()

# Resolve the ULP type passed to the ULP project as ULP_TYPE. It is TYPE in lower
# case, or the type that the application's configuration enables if TYPE is not
# given.
function(__ulp_resolve_type out_var type)
    string(TOLOWER "${type}" resolved_type)
    if(NOT resolved_type)
        if(CONFIG_ULP_COPROC_TYPE_RISCV)
            set(resolved_type riscv)
        elseif(CONFIG_ULP_COPROC_TYPE_LP_CORE)
            set(resolved_type lp_core)
        elseif(CONFIG_ULP_COPROC_TYPE_FSM)
            set(resolved_type fsm)
        endif()
    endif()

    set(${out_var} "${resolved_type}" PARENT_SCOPE)
endfunction()

# Resolve the ULP type that the toolchain is selected for. The type argument
# selects the toolchain if both FSM and RISC-V are enabled in the application's
# configuration. In all other cases, the target and the application's
# configuration select the toolchain.
function(__ulp_resolve_toolchain_type out_var type)
    set(toolchain_type "")
    if(IDF_TARGET STREQUAL "esp32")
        if(type STREQUAL "riscv")
            message(FATAL_ERROR "TYPE=riscv is not supported on ${IDF_TARGET}. "
                                "Only FSM type is available for ULP on this target.")
        endif()
        set(toolchain_type fsm)
    elseif(IDF_TARGET STREQUAL "esp32s2" OR IDF_TARGET STREQUAL "esp32s3")
        if((CONFIG_ULP_COPROC_TYPE_RISCV STREQUAL "y") AND (CONFIG_ULP_COPROC_TYPE_FSM STREQUAL "y"))
            if(NOT type STREQUAL "riscv" AND NOT type STREQUAL "fsm")
                message(FATAL_ERROR "Invalid TYPE '${type}'. Use TYPE fsm or TYPE riscv.")
            endif()
            set(toolchain_type ${type})
        elseif(CONFIG_ULP_COPROC_TYPE_RISCV STREQUAL "y")
            set(toolchain_type riscv)
        else()
            set(toolchain_type fsm)
        endif()
    elseif(CONFIG_ULP_COPROC_TYPE_LP_CORE)
        set(toolchain_type lp_core)
    endif()

    set(${out_var} "${toolchain_type}" PARENT_SCOPE)
endfunction()

# Resolve a user-supplied LINKER_LAYOUT for a ULP of the given (already resolved)
# type: reject it for non-LP-core types, since only the LP-core linker script has
# a swappable layout part, then resolve the layout to an absolute path and verify
# it exists. The result is written back to the variable named by out_var. A
# relative path is resolved against CMAKE_CURRENT_LIST_DIR, the same base used for
# relative ULP source files in __setup_ulp_project, so that sources and the linker
# layout in one call are resolved consistently. Enforcing this here, at the public
# API, gives a single check that covers every ULP child build style.
function(__resolve_lp_core_linker linker type out_var)
    if(linker)
        if(NOT type STREQUAL "lp_core")
            message(FATAL_ERROR "A custom LINKER_LAYOUT script is only supported for the LP-core ULP type.")
        endif()
        get_filename_component(linker "${linker}" ABSOLUTE BASE_DIR ${CMAKE_CURRENT_LIST_DIR})
        if(NOT EXISTS "${linker}")
            message(FATAL_ERROR "LINKER_LAYOUT linker script not found: ${linker}")
        endif()
    endif()
    set(${out_var} "${linker}" PARENT_SCOPE)
endfunction()

# Resolve the arguments that ulp_embed_binary, ulp_add_project and
# ulp_subproject_add share. The macro sets ULP_PREFIX, ULP_TYPE and
# LP_CORE_LINKER in the calling function.
macro(__ulp_resolve_common_arguments)
    if(NOT ULP_PREFIX)
        set(ULP_PREFIX "ulp_")
    endif()

    validate_ulp_type("${ULP_TYPE}")
    __ulp_resolve_type(ULP_TYPE "${ULP_TYPE}")
    __resolve_lp_core_linker("${ULP_LINKER_LAYOUT}" "${ULP_TYPE}" LP_CORE_LINKER)
endmacro()

# Resolve the BINARIES argument that ulp_add_project and ulp_subproject_add
# share. Without BINARIES, the ULP project builds one binary named after it.
# The macro sets ULP_BINARIES, ULP_BINARY_COUNT and ULP_PREFIX_APPEND_BIN_NAME
# in the calling function.
macro(__ulp_resolve_binaries ulp_app_name)
    if(NOT ULP_BINARIES)
        set(ULP_BINARIES "${ulp_app_name}")
    endif()

    list(LENGTH ULP_BINARIES ULP_BINARY_COUNT)
    set(ULP_PREFIX_APPEND_BIN_NAME FALSE)
    if(IDF_BUILD_V2 AND ULP_BINARY_COUNT GREATER 1)
        set(ULP_PREFIX_APPEND_BIN_NAME TRUE)
    endif()
endmacro()

function(ulp_embed_binary app_name s_sources exp_dep_srcs)
    cmake_parse_arguments(ULP "" "PREFIX;TYPE;LINKER_LAYOUT" "" ${ARGN})
    __ulp_resolve_common_arguments()
    set(ulp_subproject_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/subproject")

    __setup_ulp_project("${app_name}" "${ulp_subproject_dir}"
                        "${ULP_PREFIX}" FALSE "${ULP_TYPE}"
                        "${app_name}"
                        "${s_sources}" "${exp_dep_srcs}" "${LP_CORE_LINKER}")
endfunction()

function(ulp_add_project app_name project_path)
    cmake_parse_arguments(ULP "" "PREFIX;TYPE;LINKER_LAYOUT" "BINARIES" ${ARGN})
    __ulp_resolve_binaries("${app_name}")
    __ulp_resolve_common_arguments()

    __setup_ulp_project("${app_name}" "${project_path}" "${ULP_PREFIX}"
                        "${ULP_PREFIX_APPEND_BIN_NAME}" "${ULP_TYPE}" "${ULP_BINARIES}" "" "" "${LP_CORE_LINKER}")
endfunction()

# ulp_subproject_add
#
# Add a ULP project as a subproject of the application under build system v2.
# The ULP program has a configuration of its own, or the application's
# configuration if SHARED_CONFIG is given.
function(ulp_subproject_add app_name project_path)
    if(NOT IDF_BUILD_V2)
        message(FATAL_ERROR "ulp_subproject_add() adds the ULP project '${app_name}' as a subproject, which "
                            "requires build system v2. Build the application with build system v2, or add "
                            "the ULP project with ulp_add_project() to build it with the application's "
                            "configuration.")
    endif()

    cmake_parse_arguments(ULP "SHARED_CONFIG" "PREFIX;TYPE;LINKER_LAYOUT;SDKCONFIG" "BINARIES;CONFIG_OPTIONS" ${ARGN})
    if(ULP_UNPARSED_ARGUMENTS)
        list(JOIN ULP_UNPARSED_ARGUMENTS " " unknown)
        message(FATAL_ERROR "ulp_subproject_add() is given the unknown arguments '${unknown}' for the ULP project "
                            "'${app_name}'. Correct the spelling of the keywords, or remove the arguments.")
    endif()
    if("SDKCONFIG" IN_LIST ULP_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "ulp_subproject_add() is given SDKCONFIG without a path for the ULP project "
                            "'${app_name}'. Give the path of the ULP program's sdkconfig, or remove SDKCONFIG to "
                            "keep the sdkconfig in the ULP project's directory.")
    endif()
    if(ULP_SHARED_CONFIG AND (ULP_CONFIG_OPTIONS OR NOT "${ULP_SDKCONFIG}" STREQUAL ""))
        message(FATAL_ERROR "ulp_subproject_add() is given CONFIG_OPTIONS or SDKCONFIG with SHARED_CONFIG for "
                            "the ULP project '${app_name}'. CONFIG_OPTIONS and SDKCONFIG apply to a ULP project "
                            "with a configuration of its own. Remove them, or remove SHARED_CONFIG.")
    endif()

    __ulp_resolve_binaries("${app_name}")
    __ulp_resolve_common_arguments()

    set(own_config TRUE)
    if(ULP_SHARED_CONFIG)
        set(own_config FALSE)
    endif()

    __setup_ulp_project("${app_name}" "${project_path}" "${ULP_PREFIX}"
                        "${ULP_PREFIX_APPEND_BIN_NAME}" "${ULP_TYPE}" "${ULP_BINARIES}" "" ""
                        "${LP_CORE_LINKER}" ${own_config} "${ULP_SDKCONFIG}" ${ULP_CONFIG_OPTIONS})
endfunction()
