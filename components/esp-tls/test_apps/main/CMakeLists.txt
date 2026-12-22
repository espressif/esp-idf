idf_component_register(SRC_DIRS "."
                        PRIV_REQUIRES test_utils esp-tls esp_netif lwip unity
                        WHOLE_ARCHIVE)

# Expose esp-tls private headers for internal component tests
idf_component_get_property(esp_tls_dir esp-tls COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${esp_tls_dir}/private_include")

# Lets the address fallback tests make a host name resolve to several addresses
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=lwip_getaddrinfo")
