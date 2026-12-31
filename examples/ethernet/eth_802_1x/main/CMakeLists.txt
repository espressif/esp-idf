# Component dependencies are resolved before Kconfig values are available, so
# keep the public security-session component in the build graph unconditionally.
idf_component_register(SRCS "eth_802_1x_main.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_eth esp_eth_security esp_netif esp_event)

# EAP modes require a trusted CA at runtime. The file is intentionally not
# shipped by the example so each deployment supplies its own trust anchor.
if(CONFIG_ETH_SECURITY_EXAMPLE_MODE_EAP_ONLY OR CONFIG_ETH_SECURITY_EXAMPLE_MODE_EAP_MKA)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/certs/ca.pem")
        target_add_binary_data(${COMPONENT_LIB} "certs/ca.pem" TEXT)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ETH_EAP_EXAMPLE_EMBED_CA=1)
    endif()

    # Embed client credentials for EAP-TLS, or when PEAP/TTLS is explicitly
    # configured to use TLS client authentication.
    if(CONFIG_ETH_EAP_METHOD_TLS OR CONFIG_ETH_EAP_USE_CLIENT_CERT)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/certs/client.pem" AND
           EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/certs/client.key")
            target_add_binary_data(${COMPONENT_LIB} "certs/client.pem" TEXT)
            target_add_binary_data(${COMPONENT_LIB} "certs/client.key" TEXT)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE ETH_EAP_EXAMPLE_EMBED_CLIENT=1)
        endif()
    endif()
endif()
