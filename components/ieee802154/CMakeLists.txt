idf_build_get_property(target IDF_TARGET)

if(${target} STREQUAL "linux")
    # The register-backed implementation is only available to the host test app.
    idf_build_get_property(ieee802154_host_test IEEE802154_HOST_TEST)
    if(NOT ieee802154_host_test)
        return() # This component is not supported by the POSIX/Linux simulator
    endif()
endif()

set(srcs "")
set(include "include")
set(private_include "")

if(CONFIG_IEEE802154_ENABLED OR ieee802154_host_test)
    list(APPEND srcs "esp_ieee802154.c"
        "driver/esp_ieee802154_ack.c"
        "driver/esp_ieee802154_dev.c"
        "driver/esp_ieee802154_event.c"
        "driver/esp_ieee802154_frame.c"
        "driver/esp_ieee802154_pib.c"
        "driver/esp_ieee802154_util.c"
        "driver/esp_ieee802154_sec.c"
        "driver/esp_ieee802154_timer.c")
    list(APPEND private_include "private_include")

    if(CONFIG_IEEE802154_TEST)
        list(REMOVE_ITEM private_include "private_include")
        list(APPEND include "private_include")
    endif()

endif()

if(CONFIG_IEEE802154_DEBUG)
    list(APPEND srcs "driver/esp_ieee802154_debug.c")
endif()

if(CONFIG_IEEE802154_MULTI_PAN_ENABLE)
    list(APPEND srcs "esp_ieee802154_multipan.c")
endif()

if(${target} STREQUAL "linux")
    idf_component_register(
        SRCS ${srcs}
        INCLUDE_DIRS ${include}
        PRIV_INCLUDE_DIRS ${private_include}
        PRIV_REQUIRES esp_timer)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_IEEE802154_HOST_TEST=1)
else()
    idf_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "${include}"
        PRIV_INCLUDE_DIRS "${private_include}"
        LDFRAGMENTS linker.lf
        REQUIRES esp_coex
        PRIV_REQUIRES esp_phy esp_timer soc hal esp_pm esp_hal_ieee802154
    )
endif()
