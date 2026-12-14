idf_component_register(SRCS "test_app_main.c"
                            "test_attr.c"
                            "test_esp_check.c"
                            "test_esp_check_cpp.cpp"
                            "test_esp_err_to_name.c"
                            "test_esp_macro.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES unity log esp_mm esp_psram esp_hal_cache
                       WHOLE_ARCHIVE)
