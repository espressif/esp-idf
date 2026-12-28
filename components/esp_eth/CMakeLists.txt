idf_build_get_property(target IDF_TARGET)

if(${target} STREQUAL "linux")
    return() # This component is not supported by the POSIX/Linux simulator
endif()

set(srcs)
set(netif_srcs)
set(include)
set(priv_include_dirs)
set(ld_fragments linker.lf)
# Requirements are expanded before Kconfig is loaded, so declare them unconditionally.
set(priv_requires log esp_timer esp_driver_spi esp_driver_gpio esp_hal_clock mbedtls)

# If Ethernet disabled in Kconfig, this is a config-only component
if(CONFIG_ETH_ENABLED)
    set(srcs "src/esp_eth.c" "src/phy/esp_eth_phy_802_3.c")
    set(include "include")

    # Glue and sublayer sources are built only when esp_netif is in the build.
    set(netif_srcs "src/esp_eth_netif_glue.c")
    if(CONFIG_ETH_SUBLAYER_SUPPORT)
        list(APPEND netif_srcs "src/sublayer/esp_eth_sublayer.c"
                               "src/sublayer/esp_eth_sublayer_vlan_child.c")
        if(CONFIG_ETH_SUBLAYER_SWITCH_SUPPORT)
            list(APPEND netif_srcs "src/sublayer/esp_eth_sublayer_switch.c")
        endif()
        list(APPEND priv_include_dirs "src/sublayer")
    endif()

    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT IDF_BUILD_V2)
        idf_build_get_property(components_to_build BUILD_COMPONENTS)
        if(esp_netif IN_LIST components_to_build)
            list(APPEND srcs ${netif_srcs})
            if(CONFIG_ETH_SUBLAYER_SUPPORT)
                list(APPEND ld_fragments linker_sublayer.lf)
            endif()
        endif()
    endif()

    if(CONFIG_ETH_USE_ESP32_EMAC)
        list(APPEND srcs "src/mac/esp_eth_mac_esp.c"
                         "src/mac/esp_eth_mac_esp_dma.c"
                         "src/mac/esp_eth_mac_esp_gpio.c"
                         "src/phy/esp_eth_phy_generic.c")
        list(APPEND priv_include_dirs "src/mac")
        if(CONFIG_SOC_PAU_SUPPORTED)
            list(APPEND srcs "src/mac/${target}/emac_retention.c")
        endif()
    endif()

    if(CONFIG_SOC_EMAC_IEEE1588V2_SUPPORTED)
        list(APPEND srcs "src/eth_clock/esp_eth_clock.c")
    endif()

    if(CONFIG_ETH_USE_OPENETH)
        list(APPEND srcs "src/openeth/esp_eth_mac_openeth.c"
                         "src/phy/esp_eth_phy_generic.c")
    endif()

    # MACsec support
    if(CONFIG_ETH_MACSEC_ENABLE)
        list(APPEND srcs "src/macsec/esp_eth_macsec.c")
        if(CONFIG_ETH_MACSEC_CRYPTO_PSA)
            list(APPEND srcs "src/macsec/esp_eth_macsec_crypto_psa.c")
        else()
            list(APPEND srcs "src/macsec/esp_eth_macsec_crypto_mbedtls.c")
        endif()
    endif()

    # Security layer
    if(CONFIG_ETH_802_1X_ENABLE OR CONFIG_ETH_MACSEC_MKA_ENABLE)
        list(APPEND srcs "src/esp_eth_security.c")
    endif()
endif()

idf_component_register(SRCS "${srcs}"
                       INCLUDE_DIRS ${include}
                       PRIV_INCLUDE_DIRS ${priv_include_dirs}
                       LDFRAGMENTS ${ld_fragments}
                       REQUIRES esp_event # For using "ESP_EVENT_DECLARE_BASE" in header file
                                esp_hal_emac
                       PRIV_REQUIRES ${priv_requires})

if(CONFIG_ETH_ENABLED)
    if(IDF_BUILD_V2)
        # V2 may include esp_netif later, so evaluate its presence at generation time.
        foreach(netif_src IN LISTS netif_srcs)
            target_sources(${COMPONENT_TARGET} PRIVATE
                "$<$<TARGET_EXISTS:idf::esp_netif>:${netif_src}>")
        endforeach()
        if(CONFIG_ETH_SUBLAYER_SUPPORT)
            # ldgen cannot evaluate target expressions in fragment paths. Generate
            # an empty fragment when esp_netif is absent, matching the source condition.
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                         "${CMAKE_CURRENT_SOURCE_DIR}/linker_sublayer.lf")
            file(READ "${CMAKE_CURRENT_SOURCE_DIR}/linker_sublayer.lf" sublayer_mapping)
            set(sublayer_fragment "${CMAKE_CURRENT_BINARY_DIR}/linker_sublayer.lf")
            file(GENERATE OUTPUT "${sublayer_fragment}"
                 CONTENT "$<$<TARGET_EXISTS:idf::esp_netif>:${sublayer_mapping}>")
            idf_component_set_property(${COMPONENT_NAME} LDFRAGMENTS "${sublayer_fragment}" APPEND)
        endif()
    endif()
    if(CONFIG_ETH_USE_SPI_ETHERNET)
        idf_component_optional_requires(PUBLIC esp_driver_spi)
    endif()
    idf_component_optional_requires(PRIVATE esp_netif esp_pm esp_mm)
endif()
