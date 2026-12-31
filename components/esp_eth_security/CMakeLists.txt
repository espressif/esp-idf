idf_build_get_property(target IDF_TARGET)

if(${target} STREQUAL "linux")
    return() # This component is not supported by the POSIX/Linux simulator
endif()

# Ethernet security-session public API and orchestration layer.
#
# Component requirements are resolved during CMake early expansion, before
# Kconfig values are available. Keep the private supplicant dependency
# unconditional so security-enabled minimal builds cannot omit it from the
# build graph; source selection remains configuration-dependent.
set(srcs "")
if(CONFIG_ETH_802_1X_ENABLE OR CONFIG_ETH_MACSEC_MKA_ENABLE)
    list(APPEND srcs "src/esp_eth_security_session.c")
endif()

idf_component_register(SRCS "${srcs}"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_eth esp_netif
                       PRIV_REQUIRES wpa_supplicant)
