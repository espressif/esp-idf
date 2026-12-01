idf_component_register(SRCS "ulp_riscv_example_main.c"
                       REQUIRES ulp)

if(CONFIG_TEST_ULP_OWN_CONFIG)
    ulp_subproject_add("ulp_main" "${CMAKE_CURRENT_LIST_DIR}/ulp/" TYPE riscv
                       SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig.ulp")
else()
    ulp_add_project("ulp_main" "${CMAKE_CURRENT_LIST_DIR}/ulp/" TYPE riscv)
endif()
