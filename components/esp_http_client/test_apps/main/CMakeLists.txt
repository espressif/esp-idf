set(mock_transport_dir ${CMAKE_CURRENT_SOURCE_DIR}/../mock_transport)

idf_component_register(SRC_DIRS "." ${mock_transport_dir}
                    PRIV_INCLUDE_DIRS "."
                                      "../../lib/include"
                                      ${mock_transport_dir}
                    PRIV_REQUIRES esp_http_client tcp_transport test_utils unity
                    WHOLE_ARCHIVE)

# test_http_client_event_post.c counts the events the client posts to the
# default event loop; no test creates that loop.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_event_post")

if(CONFIG_ESP_HTTP_CLIENT_ENABLE_HTTPS)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_transport_list_get_transport")
endif()
