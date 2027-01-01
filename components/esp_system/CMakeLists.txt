idf_build_get_property(target IDF_TARGET)
idf_build_get_property(esp_tee_build ESP_TEE_BUILD)
idf_build_get_property(idf_ver_def IDF_VER)

# On Linux, we only support a few features, hence this simple component registration
if(${target} STREQUAL "linux")
    set(linux_srcs "esp_system.c"
                   "esp_err.c"
                   "esp_check.c"
                   "esp_sys_event.c"
                   "port/soc/linux/reset_reason.c"
                   "port/soc/linux/system_internal.c"
                   "port/soc/linux/wdt_simulator.c"
                   "port/esp_system_linux.c"
                   "freertos_hooks.c"
                   "startup.c")
    set(linux_priv_requires spi_flash esp_timer esp_mspi)

    if(CONFIG_ESP_TASK_WDT_EN)
        list(APPEND linux_srcs "task_wdt/task_wdt.c"
                               "task_wdt/task_wdt_impl_esp_timer.c")
    endif()

    idf_component_register(SRCS ${linux_srcs}
                        INCLUDE_DIRS "include"
                        PRIV_REQUIRES ${linux_priv_requires})

    if(CONFIG_ESP_INT_WDT)
        # Force-link wdt_simulator.o so its PRE_SCHEDULER registration is pulled
        # in from the component archive (mirrors the non-Linux branch).
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_int_wdt_init")
    endif()

    if(CONFIG_ESP_TASK_WDT_INIT)
        # Force-link task_wdt.o so its PRE_APP_MAIN registration (init_task_wdt)
        # is pulled in from the component archive. This also transitively links
        # the esp_timer backend that the task WDT relies on.
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_task_wdt_init")
    endif()

    # Add custom ld file (used to place system init functions).
    # Mach-O (Apple) does not support linker scripts; section bounds are resolved
    # at runtime via getsectiondata() so no -T flag is needed there.
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        target_link_options(${COMPONENT_TARGET} INTERFACE "-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/ld/linux/sections.ld")
    endif()

    set_source_files_properties(
        "port/esp_system_linux.c" PROPERTIES COMPILE_DEFINITIONS
        "IDF_VER_DEF=\"${idf_ver_def}\"")

    return()
endif()

set(srcs "esp_err.c" "esp_check.c")

if(CONFIG_IDF_ENV_FPGA OR CONFIG_ESP_BRINGUP_BYPASS_CPU_CLK_SETTING)
    list(APPEND srcs "fpga_overrides_clk.c")
endif()

if(CONFIG_IDF_ENV_FPGA OR CONFIG_ESP_BRINGUP_BYPASS_RANDOM_SETTING)
    list(APPEND srcs "fpga_overrides_rng.c")
endif()

if(BOOTLOADER_BUILD OR esp_tee_build)
    set(include_dirs "include")
    if(esp_tee_build)
        list(APPEND include_dirs "port/include/private")
    endif()
    # "_esp_error_check_failed()" requires esp_mspi module
    # Bootloader relies on some Kconfig options defined in esp_system.
    idf_component_register(SRCS "${srcs}" INCLUDE_DIRS "${include_dirs}"
                           PRIV_REQUIRES esp_mspi)
else()
    list(APPEND srcs "crosscore_int.c"
            "esp_ipc.c"
            "esp_err.c"
            "esp_sys_event.c"
            "freertos_hooks.c"
            "panic.c"
            "esp_reset_reason.c"
            "esp_system.c"
            "startup.c"
            "startup_funcs.c"
            "system_time.c"
            "stack_check.c"
            "ubsan.c")

    if(CONFIG_COMPILER_KASAN)
        list(APPEND srcs "kasan.c")
    endif()
    if(CONFIG_SOC_WDT_SUPPORTED)
        list(APPEND srcs "int_wdt.c")
        if(CONFIG_SOC_PAU_SUPPORTED)
            list(APPEND srcs "port/soc/${target}/mwdt_retention.c")
        endif()
    endif()
    if(CONFIG_SOC_XT_WDT_SUPPORTED)
        list(APPEND srcs "xt_wdt.c")
    endif()

    if(CONFIG_ESP_TASK_WDT_EN)
        list(APPEND srcs "task_wdt/task_wdt.c")

        if(CONFIG_ESP_TASK_WDT_USE_ESP_TIMER)
            list(APPEND srcs "task_wdt/task_wdt_impl_esp_timer.c")
        else()
            list(APPEND srcs "task_wdt/task_wdt_impl_timergroup.c")
        endif()
    endif()

    if(CONFIG_ESP_SYSTEM_USE_EH_FRAME)
        list(APPEND srcs "eh_frame_parser.c")
    endif()

    if(CONFIG_ESP_SYSTEM_USE_FRAME_POINTER)
        list(APPEND srcs "fp_unwind.c")
    endif()

    if(CONFIG_SOC_SYSTIMER_SUPPORT_ETM)
        list(APPEND srcs "systick_etm.c")
    endif()

    set(priv_requires esp_mspi esp_timer esp_mm
                      esp_hal_clock esp_hal_mspi esp_hal_wdt esp_hal_debug_assist
                      esp_hal_uart esp_hal_dma esp_hal_security esp_hal_sd
                      # [refactor-todo] requirements due to init code,
                      # should be removable once using component init functions
                      # link-time registration is used.
                      bootloader_support)

    if(NOT IDF_BUILD_V2)
        # panic.c only calls into the ROM CDC console under CONFIG_ESP_CONSOLE_USB_CDC,
        # but requirements are resolved before Kconfig here, so the dependency has to
        # be unconditional. Under v2 it is added below based on the config value.
        list(APPEND priv_requires esp_usb_cdc_rom_console)

        # [refactor-todo] IDF-16183: esp_system no longer uses esp_pm, but the
        # components that do can only link it if it is already in the build, so a
        # central component has to keep it there. The dependency is unconditional
        # because requirements are resolved before Kconfig here. Under v2 it is
        # added below based on the config value.
        list(APPEND priv_requires esp_pm)
    endif()


    idf_component_register(SRCS "${srcs}"
                        INCLUDE_DIRS include
                        PRIV_REQUIRES ${priv_requires}
                        LDFRAGMENTS "linker.lf" "app.lf")

    if(IDF_BUILD_V2 AND CONFIG_ESP_CONSOLE_USB_CDC)
        idf_component_include(esp_usb_cdc_rom_console)
        target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_usb_cdc_rom_console)
    endif()

    if(IDF_BUILD_V2 AND CONFIG_PM_ENABLE)
        # [refactor-todo] IDF-16183: esp_system links esp_pm because the interrupt vectors and FreeRTOS call
        # esp_pm functions.
        idf_component_include(esp_pm)
        target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_pm)
    endif()

    add_subdirectory(port)

    # After system initialization, `start_app` (and its other cores variant) is called.
    # This is provided by the user or from another component. Since we can't establish
    # dependency on what we don't know, force linker to not drop the symbol regardless
    # of link line order.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u start_app")

    if(NOT CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-u start_app_other_cores")
    endif()

    if(CONFIG_ESP_SYSTEM_HW_STACK_GUARD OR CONFIG_ESP_SYSTEM_HW_PC_RECORD OR
       CONFIG_SOC_CPU_LOCKUP_DEBUG_SUPPORTED OR CONFIG_CACHE_ARBITER_LIVELOCK_FIX)
        target_sources(${COMPONENT_LIB} PRIVATE "debug_assist.c")
        # Force the linker to pull debug_assist.c (and its ESP_SYSTEM_INIT_FN registration)
        # from the archive even when HW_STACK_GUARD is disabled.
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_hw_debug_assist_include")
    endif()

    set_source_files_properties(
        SOURCE "port/esp_system_chip.c" PROPERTIES COMPILE_DEFINITIONS
        "IDF_VER_DEF=\"${idf_ver_def}\"")

    if(CONFIG_COMPILER_KASAN)
        # Files involved in stack-protector initialisation: disable stack protector.
        # Also exclude from KASAN: cpu_start.c runs before kasan_init_shadow() and
        # panic.c / startup.c must not recurse into KASAN during crash handling.
        set_source_files_properties(
            "startup.c" "stack_check.c" "port/cpu_start.c"
            PROPERTIES COMPILE_FLAGS
            "-fno-stack-protector -fno-sanitize=kernel-address")

        # kasan.c and ubsan.c implement sanitizer runtime stubs – must never be
        # instrumented themselves (infinite recursion).
        # panic.c / port/panic_handler.c must not be instrumented to avoid
        # recursion in the error path.
        set_source_files_properties(
            "kasan.c" "ubsan.c" "panic.c" "port/panic_handler.c"
            PROPERTIES COMPILE_FLAGS
            "-fno-sanitize=kernel-address")
    else()
        # Disable stack protection in files which are involved in initialization of that feature
        set_source_files_properties(
            "startup.c" "stack_check.c" "port/cpu_start.c"
            PROPERTIES COMPILE_FLAGS
            -fno-stack-protector)
    endif()

    target_linker_script(${COMPONENT_LIB} INTERFACE "ld/${target}/memory.ld.in")

    # Generate sections.ld.in and pass it through linker script generator
    target_linker_script(${COMPONENT_LIB} INTERFACE "ld/${target}/sections.ld.in"
                        PROCESS "${CMAKE_CURRENT_BINARY_DIR}/ld/sections.ld")
endif()

if(CONFIG_ESP_SYSTEM_USE_EH_FRAME)
    idf_build_set_property(COMPILE_OPTIONS "-fasynchronous-unwind-tables" APPEND)
endif()

# The bootloader has no panic handler that could use the frame pointer, and its size is limited
if(CONFIG_ESP_SYSTEM_USE_FRAME_POINTER AND NOT BOOTLOADER_BUILD)
    idf_build_set_property(COMPILE_OPTIONS "-fno-omit-frame-pointer" APPEND)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU")
        idf_build_set_property(COMPILE_OPTIONS "-mno-omit-leaf-frame-pointer" APPEND)
    endif()
endif()

if(CONFIG_IDF_ENV_FPGA OR CONFIG_ESP_BRINGUP_BYPASS_CPU_CLK_SETTING)
    # Forces the linker to include fpga stubs from this component
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_common_include_fpga_overrides_clk")
endif()

if(CONFIG_IDF_ENV_FPGA OR CONFIG_ESP_BRINGUP_BYPASS_RANDOM_SETTING)
    # Forces the linker to include fpga stubs from this component
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_common_include_fpga_overrides_rng")
endif()

# Force linking UBSAN hooks. If UBSAN is not enabled, the hooks will ultimately be removed
# due to -ffunction-sections -Wl,--gc-sections options.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u __ubsan_include")

# Force-link the __asan_*_noabort stubs: GCC-instrumented code calls them but
# the linker cannot see the call sites at GC time, so without explicit -u flags
# they would be silently dropped (and any -u flag against the file is enough
# to pull kasan.c in as well).
if(CONFIG_COMPILER_KASAN)
    foreach(__kasan_stub
            __asan_load1_noabort __asan_load2_noabort
            __asan_load4_noabort __asan_load8_noabort
            __asan_load16_noabort __asan_loadN_noabort
            __asan_store1_noabort __asan_store2_noabort
            __asan_store4_noabort __asan_store8_noabort
            __asan_store16_noabort __asan_storeN_noabort
            __asan_handle_no_return)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ${__kasan_stub}")
    endforeach()
endif()

target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_system_include_startup_funcs")

if(CONFIG_ESP_INT_WDT)
    # Pull in the PRE_SCHEDULER registrations from int_wdt.c.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_int_wdt_init")
endif()

# [refactor-todo] requirements due to init code, should be removable
# once link-time registration of component init functions is used.
if(NOT CONFIG_ESP_SYSTEM_PANIC_SILENT_REBOOT)
    idf_component_optional_requires(PRIVATE esp_app_format)
endif()

if(NOT BOOTLOADER_BUILD)
    if(CONFIG_SPIRAM)
        if(IDF_BUILD_V2)
            # esp_psram is not required by any component unconditionally, so nothing else
            # brings it into the build. Include it here, so that PSRAM support (and its
            # startup hook) is part of any build which enables CONFIG_SPIRAM.
            idf_component_include(esp_psram)
            target_link_libraries(${COMPONENT_TARGET} PRIVATE idf::esp_psram)
        else()
            idf_component_optional_requires(PRIVATE esp_psram)
        endif()
    endif()
endif()

# For P4, since P4 REV2, the SRAM is contiguous
if(CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--enable-non-contiguous-regions")
endif()

if(CONFIG_ESP_SYSTEM_USE_EH_FRAME OR (CONFIG_COMPILER_CXX_EXCEPTIONS AND NOT CONFIG_IDF_TARGET_LINUX))
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--eh-frame-hdr")
endif()

if(CONFIG_ESP_DEBUG_INCLUDE_OCD_STUB_BINS)
    add_subdirectory(openocd_stub_bins)
endif()
