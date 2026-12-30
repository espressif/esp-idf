idf_component_register(SRCS "ulp_multi_binary_example_main.c"
                       REQUIRES ulp)

if(CONFIG_TEST_ULP_OWN_CONFIG)
    ulp_subproject_add("ulp_multi_binary" "${CMAKE_CURRENT_LIST_DIR}/ulp/"
                       BINARIES add multiply
                       SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig.ulp")
else()
    ulp_add_project("ulp_multi_binary" "${CMAKE_CURRENT_LIST_DIR}/ulp/"
                    BINARIES add multiply)
endif()
