set(INCLUDE_FILES "include" . include PUBLIC soc)

if(CONFIG_IDF_TARGET_ARCH_RISCV)
    list(APPEND INCLUDE_FILES "include/riscv")
endif()

target_include_directories(${COMPONENT_LIB} PRIVATE ${INCLUDE_FILES} include/private)

if(CONFIG_ESP32P4_SELECTS_REV_LESS_V3 AND CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400)
    message(WARNING "400 MHz CPU frequency is not guaranteed to work on all chips with revision prior to rev 3!")
endif()

set(srcs "cpu_start.c" "panic_handler.c" "esp_system_chip.c")

if(CONFIG_CACHE_ARBITER_LIVELOCK_FIX OR
   (CONFIG_SOC_CACHE_HAS_ARBITER_LIVELOCK_BUG AND CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE))
    list(APPEND srcs "cache_arbiter_livelock_workaround.c")
    # Force the linker to pull the static PRE_APP_MAIN event registration from the archive.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_cache_arbiter_livelock_workaround_include")
endif()

if(NOT CONFIG_APP_BUILD_TYPE_PURE_RAM_APP)
    list(APPEND srcs "image_process.c")
endif()

if(CONFIG_ESP_IPC_ISR_ENABLE)
    list(APPEND srcs "esp_ipc_isr.c")
    if(CONFIG_IDF_TARGET_ARCH_XTENSA)
        list(APPEND srcs "arch/xtensa/esp_ipc_isr_port.c"
                         "arch/xtensa/esp_ipc_isr_handler.S"
                         "arch/xtensa/esp_ipc_isr_routines.S")
    elseif(CONFIG_IDF_TARGET_ARCH_RISCV)
        list(APPEND srcs "arch/riscv/esp_ipc_isr_port.c"
                         "arch/riscv/esp_ipc_isr_handler.S"
                         "arch/riscv/esp_ipc_isr_routines.c")
    endif()
endif()

if(CONFIG_IDF_TARGET_ARCH_XTENSA)
    list(APPEND srcs "arch/xtensa/panic_arch.c"
                     "arch/xtensa/panic_handler_asm.S"
                     "arch/xtensa/expression_with_stack.c"
                     "arch/xtensa/expression_with_stack_asm.S"
                     "arch/xtensa/debug_helpers.c"
                     "arch/xtensa/debug_helpers_asm.S"
                     "arch/xtensa/debug_stubs.c"
                     "arch/xtensa/trax.c")
elseif(CONFIG_IDF_TARGET_ARCH_RISCV)
    list(APPEND srcs "arch/riscv/expression_with_stack.c"
                     "arch/riscv/panic_arch.c"
                     "arch/riscv/debug_helpers.c"
                     "arch/riscv/debug_stubs.c")
endif()

if(CONFIG_ESP_SYSTEM_MEMPROT AND CONFIG_ESP_SYSTEM_MEMPROT_PMS AND NOT CONFIG_IDF_TARGET_ESP32S2)
    list(APPEND srcs "panic_memprot.c")
endif()

add_prefix(srcs "${CMAKE_CURRENT_LIST_DIR}/" ${srcs})

target_sources(${COMPONENT_LIB} PRIVATE ${srcs})

idf_build_get_property(target IDF_TARGET)
add_subdirectory(soc/${target})
