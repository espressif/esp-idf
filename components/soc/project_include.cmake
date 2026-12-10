if(IDF_CUSTOM_TOOLCHAIN)
    return()
endif()

# __soc_append_zc_march(<march_var>)
#
# @brief Append _zcb_zcmt to <march_var>, plus _zcmp when required.
function(__soc_append_zc_march march_var)
    if(NOT CONFIG_SOC_CPU_HAS_ZC_EXTENSIONS)
        return()
    endif()

    if(CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
        return()
    endif()

    set(_march "${${march_var}}_zcb_zcmt")

    if(NOT CONFIG_SOC_CPU_ZCMP_WORKAROUND OR CONFIG_COMPILER_ENABLE_RISCV_ZCMP)
        set(_march "${_march}_zcmp")

        if(CONFIG_SOC_CPU_ZCMP_PUSH_REVERSED)
            idf_toolchain_add_flags(COMPILE_OPTIONS "-mno-cm-push-reverse")
        endif()
        if(CONFIG_SOC_CPU_ZCMP_POPRET_ISSUE)
            idf_toolchain_add_flags(COMPILE_OPTIONS "-mno-cm-popret")
        endif()
    endif()

    set(${march_var} "${_march}" PARENT_SCOPE)
endfunction()

if(CONFIG_IDF_TOOLCHAIN_GCC)
    # Common flags
    idf_toolchain_add_flags(LINK_OPTIONS "-nostartfiles")

    # Target-specific flags
    if(CONFIG_IDF_TARGET_ESP32)
        idf_toolchain_add_flags(COMPILE_OPTIONS "-Wno-frame-address")
    elseif(CONFIG_IDF_TARGET_ESP32C2 OR
           CONFIG_IDF_TARGET_ESP32C3)
        set(_march "rv32imc")
    elseif(CONFIG_IDF_TARGET_ESP32C5 OR
           CONFIG_IDF_TARGET_ESP32C6 OR
           CONFIG_IDF_TARGET_ESP32C61 OR
           CONFIG_IDF_TARGET_ESP32H2 OR
           CONFIG_IDF_TARGET_ESP32H21)
        set(_march "rv32imac")
    elseif(CONFIG_IDF_TARGET_ESP32P4 AND CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
        set(_march "rv32imafc")
    elseif(CONFIG_IDF_TARGET_ESP32H4 OR
           CONFIG_IDF_TARGET_ESP32P4 OR
           CONFIG_IDF_TARGET_ESP32S31)
        set(_march "rv32imafcb")
    elseif(NOT(CONFIG_IDF_TARGET_ESP32S2 OR CONFIG_IDF_TARGET_ESP32S3))
        message(FATAL_ERROR "Unknown Espressif target: ${CONFIG_IDF_TARGET}")
    endif()

    # Architecture-specific flags
    if(CONFIG_IDF_TARGET_ARCH_XTENSA)
        idf_toolchain_add_flags(COMPILE_OPTIONS "-mlongcalls"
                                                "-fno-builtin-memcpy"
                                                "-fno-builtin-memset"
                                                "-fno-builtin-bzero")
    elseif(CONFIG_IDF_TARGET_ARCH_RISCV)
        if(NOT DEFINED _march)
            message(FATAL_ERROR "-march option is not defined for target ${CONFIG_IDF_TARGET}!")
        endif()

        # Clean compile options that were added by previous configurations and may be outdated
        idf_toolchain_remove_flags(COMPILE_OPTIONS "-march="
                                                   "-mtune="
                                                   "-mno-cm-push-reverse"
                                                   "-mno-cm-popret")

        set(_march "${_march}_zicsr_zifencei")
        __soc_append_zc_march(_march)

        if(CONFIG_SOC_CPU_HAS_HWLOOP)
            set(_march "${_march}_xesploop")
        endif()

        if(CONFIG_SOC_CPU_HAS_PIE)
            if(CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
                set(_march "${_march}_xespv2p1")
            else()
                set(_march "${_march}_xespv2p2")
            endif()
        endif()

        if(CONFIG_SOC_CPU_HAS_DSP)
            set(_march "${_march}_xespdsp2p1")
        endif()

        # Set ABI and ARCH options
        if(CONFIG_SOC_CPU_HAS_FPU)
            idf_toolchain_add_flags(COMPILE_OPTIONS "-mabi=ilp32f")
        endif()
        idf_toolchain_add_flags(COMPILE_OPTIONS "-march=${_march}")

        if(NOT CONFIG_SOC_CPU_MISALIGNED_ACCESS_ON_PMP_MISMATCH_ISSUE)
            check_c_compiler_flag("-mtune=${CONFIG_IDF_TARGET}" COMPILER_SUPPORTS_MTUNE_${CONFIG_IDF_TARGET})
            if(COMPILER_SUPPORTS_MTUNE_${CONFIG_IDF_TARGET})
                idf_toolchain_add_flags(COMPILE_OPTIONS "-mtune=${CONFIG_IDF_TARGET}")
            else()
                idf_toolchain_add_flags(COMPILE_OPTIONS "-mtune=esp-base")
            endif()
        endif()
    else()
        message(FATAL_ERROR "Unknown Espressif architecture: ${CONFIG_IDF_TARGET_ARCH}")
    endif()
elseif(CONFIG_IDF_TOOLCHAIN_CLANG)
    idf_toolchain_add_flags(LINK_OPTIONS "-nostartfiles --ld-path=${CMAKE_LINKER} -z noexecstack")
    # Clean compile options that were added by previous configurations and may be outdated
    idf_toolchain_remove_flags(COMPILE_OPTIONS "-mcpu=")
    if(CONFIG_IDF_TARGET_ARCH_XTENSA)
        idf_toolchain_add_flags(COMPILE_OPTIONS "--target=xtensa-esp-elf")
        idf_toolchain_add_flags(ASM_COMPILE_OPTIONS "-Xassembler --longcalls")
        idf_toolchain_add_flags(COMPILE_OPTIONS "-mcpu=${CONFIG_IDF_TARGET}")
    elseif(CONFIG_IDF_TARGET_ARCH_RISCV)
        idf_toolchain_add_flags(COMPILE_OPTIONS "--target=riscv32-esp-elf")
        if(CONFIG_IDF_TARGET_ESP32P4 AND CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
            idf_toolchain_add_flags(COMPILE_OPTIONS "-mcpu=esp32p4eco4")
        else()
            idf_toolchain_add_flags(COMPILE_OPTIONS "-mcpu=${CONFIG_IDF_TARGET}")
        endif()
    else()
        message(FATAL_ERROR "Unknown Espressif architecture: ${CONFIG_IDF_TARGET_ARCH}")
    endif()
endif()
