# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0

# Use the MCU source rules with the caller's sdkconfig. Linux hosts can build
# the ESP port separately to keep their OS and hardware headers out of OT.
function(openthread_linux_device_sources core_sources port_sources)
    if(NOT CONFIG_IDF_TARGET_LINUX OR NOT CONFIG_OPENTHREAD_ENABLED)
        message(FATAL_ERROR "OpenThread Linux sources require a Linux OpenThread configuration")
    endif()
    set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    if(CONFIG_OPENTHREAD_RADIO)
        if(CONFIG_OPENTHREAD_LINUX_PORT AND (NOT CONFIG_OPENTHREAD_RCP_UART OR
           NOT CONFIG_OPENTHREAD_RADIO_NATIVE OR CONFIG_OPENTHREAD_MULTIPAN_RCP_ENABLE))
            message(FATAL_ERROR "Linux RCP requires a single native radio and UART")
        endif()
        include("${root}/srcs_radio.cmake")
        set(units ${rcp_srcs})
    elseif(CONFIG_OPENTHREAD_FTD OR CONFIG_OPENTHREAD_MTD)
        if(CONFIG_OPENTHREAD_LINUX_PORT AND (CONFIG_OPENTHREAD_MULTIPAN_HOST_ENABLE OR NOT
           (CONFIG_OPENTHREAD_RADIO_NATIVE OR CONFIG_OPENTHREAD_RADIO_SPINEL_UART OR
            (CONFIG_OPENTHREAD_RADIO_154_NONE AND CONFIG_OPENTHREAD_FTD AND CONFIG_OPENTHREAD_RADIO_TREL))))
            message(FATAL_ERROR "Linux OpenThread supports native radio, Spinel UART or TREL-only (FTD)")
        endif()
        include("${root}/srcs_ftd_mtd.cmake")
        # Linux exports otRandomCryptoFillBuffer with the PSA backend too.
        list(REMOVE_ITEM exclude_srcs openthread/src/core/api/random_crypto_api.cpp)
        set(units)
        foreach(dir IN LISTS src_dirs)
            file(GLOB files CONFIGURE_DEPENDS RELATIVE "${root}"
                 "${root}/${dir}/*.c" "${root}/${dir}/*.cpp" "${root}/${dir}/*.S")
            list(APPEND units ${files})
        endforeach()
        list(REMOVE_ITEM units ${exclude_srcs})
        if(NOT CONFIG_OPENTHREAD_CLI)
            list(REMOVE_ITEM units src/esp_openthread_cli.c)
        endif()
        if(NOT CONFIG_OPENTHREAD_BORDER_ROUTER)
            list(REMOVE_ITEM units src/port/esp_openthread_udp.c)
        endif()
        if(NOT CONFIG_OPENTHREAD_CONSOLE_TYPE_UART)
            list(REMOVE_ITEM units src/port/esp_openthread_uart.c)
        endif()
        # MCU peripherals and RCP-only transports.
        list(REMOVE_ITEM units src/port/esp_openthread_debug.c src/port/esp_openthread_sleep.c
             src/port/esp_openthread_spi_slave.c src/port/esp_openthread_transport_rcp.c)
    else()
        message(FATAL_ERROR "Select an OpenThread device type")
    endif()

    # The host supplies the log sink and, optionally, the entire platform port.
    list(REMOVE_ITEM units src/port/esp_openthread_logging.c)
    set(core)
    set(port)
    foreach(unit IN LISTS units)
        if(unit MATCHES "^openthread/")
            list(APPEND core "${root}/${unit}")
        elseif(CONFIG_OPENTHREAD_LINUX_PORT)
            list(APPEND port "${root}/${unit}")
        endif()
    endforeach()
    set(${core_sources} ${core} PARENT_SCOPE)
    set(${port_sources} ${port} PARENT_SCOPE)
endfunction()

# Keep role, headers and dependency selection local to each device target.
function(openthread_linux_configure_target target config_dir)
    set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    include("${root}/config.cmake")
    list(TRANSFORM ot_private_include_dirs PREPEND "${root}/")
    target_include_directories(${target} BEFORE
        PUBLIC "${config_dir}" "${root}/openthread/include" "${root}/private_include"
        PRIVATE ${ot_private_include_dirs})
    if(CONFIG_OPENTHREAD_LINUX_PORT)
        # A separately compiled ESP port needs the same internal OT headers.
        target_include_directories(${target} INTERFACE ${ot_private_include_dirs})
    endif()
    if(CONFIG_OPENTHREAD_HEADER_CUSTOM)
        target_include_directories(${target} PUBLIC "${CMAKE_SOURCE_DIR}/${CONFIG_OPENTHREAD_CUSTOM_HEADER_PATH}")
    endif()
    if(NOT OT_PACKAGE_VERSION)
        execute_process(COMMAND git describe --tags --dirty --always
                        WORKING_DIRECTORY "${root}/openthread"
                        OUTPUT_VARIABLE OT_PACKAGE_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    target_compile_definitions(${target} PUBLIC ${ot_config_definitions}
                               PRIVATE PACKAGE_VERSION="${OT_PACKAGE_VERSION}")
    set_property(TARGET ${target} PROPERTY OPENTHREAD_REQUIRES_BR "${ot_needs_br}")

    # A custom header can enable TCP on either role. Reuse upstream's TCPlp
    # sources without importing its standalone OT core and configuration.
    if(CONFIG_OPENTHREAD_FTD OR CONFIG_OPENTHREAD_MTD)
        if(NOT TARGET tcplp-${ot_role})
            set(OT_FTD "${CONFIG_OPENTHREAD_FTD}")
            set(OT_MTD "${CONFIG_OPENTHREAD_MTD}")
            set(OT_PUBLIC_INCLUDES "${root}/openthread/include")
            add_subdirectory("${root}/openthread/third_party/tcplp"
                             "${CMAKE_BINARY_DIR}/idf-tcplp-${ot_role}" EXCLUDE_FROM_ALL)
            set_target_properties(tcplp-${ot_role} PROPERTIES LINK_LIBRARIES ""
                                  INTERFACE_LINK_LIBRARIES "" POSITION_INDEPENDENT_CODE ON)
            target_compile_options(tcplp-${ot_role} PRIVATE -fvisibility=hidden -ffunction-sections -fdata-sections)
        endif()
        target_link_libraries(${target} PUBLIC tcplp-${ot_role})
    endif()
endfunction()
