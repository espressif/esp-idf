idf_build_get_property(idf_target IDF_TARGET)

if(${idf_target} STREQUAL "linux")
    if(CONFIG_OPENTHREAD_ENABLED)
        include(linux.cmake)
        openthread_linux_device_sources(core_sources port_sources)
    endif()
    idf_component_register(SRCS ${core_sources} ${port_sources}
                           INCLUDE_DIRS "openthread/include" REQUIRES mbedtls)
    if(CONFIG_OPENTHREAD_ENABLED)
        idf_build_get_property(config_dir CONFIG_DIR)
        openthread_linux_configure_target(${COMPONENT_LIB} "${config_dir}")
        if(CONFIG_OPENTHREAD_LINUX_PORT)
            target_include_directories(${COMPONENT_LIB} PUBLIC include)
        endif()
    endif()
    return()
endif()

if(CONFIG_OPENTHREAD_ENABLED OR CONFIG_IDF_DOC_BUILD OR CONFIG_OPENTHREAD_SPINEL_ONLY)
    set(public_include_dirs
        "include"
        "openthread/include")
endif()

if(CONFIG_OPENTHREAD_ENABLED OR CONFIG_OPENTHREAD_SPINEL_ONLY)
    include(config.cmake)
endif()

if(CONFIG_OPENTHREAD_ENABLED)
    set(private_include_dirs ${ot_private_include_dirs})

    if(CONFIG_OPENTHREAD_FTD OR CONFIG_OPENTHREAD_MTD)
        include(srcs_ftd_mtd.cmake)
    elseif(CONFIG_OPENTHREAD_RADIO)
        include(srcs_radio.cmake)
    endif()
elseif(CONFIG_OPENTHREAD_SPINEL_ONLY)
    include(srcs_spinel.cmake)
endif()

if(CONFIG_OPENTHREAD_HEADER_CUSTOM)
    idf_build_get_property(project_dir PROJECT_DIR)
    list(APPEND private_include_dirs
        "${project_dir}/${CONFIG_OPENTHREAD_CUSTOM_HEADER_PATH}")
endif()

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE IDF_VERSION_FOR_OPENTHREAD_PACKAGE OUTPUT_STRIP_TRAILING_WHITESPACE
)

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/openthread
    OUTPUT_VARIABLE OPENTHREAD_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE
)

string(TIMESTAMP OT_BUILD_TIMESTAMP " %Y-%m-%d %H:%M:%S UTC" UTC)
string(CONCAT OT_FULL_VERSION_STRING
       "${CONFIG_OPENTHREAD_PACKAGE_NAME}/"
       "${IDF_VERSION_FOR_OPENTHREAD_PACKAGE}-${OPENTHREAD_VERSION}\; "
       "${CONFIG_OPENTHREAD_PLATFORM_INFO}\; ${OT_BUILD_TIMESTAMP}")

# Register component based on mode
if(CONFIG_OPENTHREAD_FTD OR CONFIG_OPENTHREAD_MTD)
    # FTD/MTD modes use directory-based collection from srcs_ftd_mtd.cmake
    idf_component_register(SRC_DIRS "${src_dirs}"
                           EXCLUDE_SRCS "${exclude_srcs}"
                           INCLUDE_DIRS "${public_include_dirs}"
                           PRIV_INCLUDE_DIRS "${private_include_dirs}"
                           REQUIRES esp_netif lwip esp_driver_uart esp_driver_gpio esp_driver_spi
                                    esp_driver_usb_serial_jtag
                           LDFRAGMENTS linker.lf
                           PRIV_REQUIRES console esp_coex esp_event esp_partition esp_timer
                                         ieee802154 mbedtls nvs_flash esp_psram)
elseif(CONFIG_OPENTHREAD_RADIO)
    # RCP mode uses explicit source list from srcs_radio.cmake
    idf_component_register(SRCS ${rcp_srcs}
                           INCLUDE_DIRS "${public_include_dirs}"
                           PRIV_INCLUDE_DIRS "${private_include_dirs}"
                           REQUIRES esp_netif lwip esp_driver_uart esp_driver_gpio esp_driver_spi
                                    esp_driver_usb_serial_jtag
                           LDFRAGMENTS linker.lf
                           PRIV_REQUIRES console esp_coex esp_event esp_partition esp_timer
                                         ieee802154 mbedtls nvs_flash esp_psram)
elseif(CONFIG_OPENTHREAD_SPINEL_ONLY)
    # SPINEL_ONLY mode uses explicit source list from srcs_spinel.cmake
    idf_component_register(SRCS ${spinel_srcs}
                           INCLUDE_DIRS "${public_include_dirs}"
                           PRIV_INCLUDE_DIRS "${private_include_dirs}"
                           REQUIRES esp_netif lwip esp_driver_uart esp_driver_gpio esp_driver_spi
                                    esp_driver_usb_serial_jtag
                           LDFRAGMENTS linker.lf
                           PRIV_REQUIRES console esp_coex esp_event esp_partition esp_timer
                                         ieee802154 mbedtls nvs_flash esp_psram)
else()
    # This is not supposed to happen, but in older versions of IDF components couldn't be selectively
    # enabled based on KConfig options so some examples just included openthread for all configs.
    idf_component_register(INCLUDE_DIRS "${public_include_dirs}"
                           PRIV_INCLUDE_DIRS "${private_include_dirs}"
                           REQUIRES esp_netif lwip esp_driver_uart esp_driver_gpio esp_driver_spi
                                    esp_driver_usb_serial_jtag
                           LDFRAGMENTS linker.lf
                           PRIV_REQUIRES console esp_coex esp_event esp_partition esp_timer
                                         ieee802154 mbedtls nvs_flash esp_psram)
endif()

if(CONFIG_OPENTHREAD_ENABLED OR CONFIG_OPENTHREAD_SPINEL_ONLY)
    target_compile_definitions(
        ${COMPONENT_LIB}
        PUBLIC ${ot_config_definitions}
        PRIVATE
        "PACKAGE_VERSION=\"${IDF_VERSION_FOR_OPENTHREAD_PACKAGE}-${OPENTHREAD_VERSION}\""
        "OPENTHREAD_BUILD_DATETIME=\"${OT_BUILD_TIMESTAMP}\""
        )

    if(CONFIG_OPENTHREAD_RADIO)
        file(WRITE ${CMAKE_BINARY_DIR}/rcp_version ${OT_FULL_VERSION_STRING})
    endif()

    if(ot_needs_br)
        foreach(required_config
                CONFIG_MDNS_ENABLE_BROWSE
                CONFIG_LWIP_IPV4
                CONFIG_LWIP_IPV6)
            if(NOT ${required_config})
                message(FATAL_ERROR
                    "OpenThread BR/TREL prebuilt library requires ${required_config}=y")
            endif()
        endforeach()
        if($ENV{OPENTHREAD_ESP_BR_LIB_FROM_INTERNAL_SRC})
            idf_component_get_property(openthread_br_lib openthread_br COMPONENT_LIB)
            target_link_libraries(${COMPONENT_LIB} PUBLIC $<TARGET_FILE:${openthread_br_lib}>)
        else()
            # libopenthread_br.a calls the mDNS API, so mDNS must be linked after it.
            # Accept both the managed component name and a local "mdns" component.
            idf_build_get_property(build_components BUILD_COMPONENTS)
            set(br_mdns_req "")
            foreach(req espressif__mdns mdns)
                if(req IN_LIST build_components)
                    set(br_mdns_req ${req})
                    break()
                endif()
            endforeach()
            if(NOT br_mdns_req)
                message(FATAL_ERROR "CONFIG_OPENTHREAD_BORDER_ROUTER requires the mDNS component. "
                                    "Add 'espressif/mdns' to your project's idf_component.yml.")
            endif()
            add_prebuilt_library(openthread_br "${CMAKE_CURRENT_SOURCE_DIR}/lib/${idf_target}/libopenthread_br.a"
                                 REQUIRES openthread
                                 PRIV_REQUIRES ${br_mdns_req})
            target_link_libraries(${COMPONENT_LIB} INTERFACE openthread_br)
        endif()
    endif()

endif()
