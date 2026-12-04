idf_component_register(SRCS "app_main.c" "test_wifi_ps.c"
                       PRIV_REQUIRES cmock test_utils nvs_flash esp_wifi esp_event esp_pm
                       WHOLE_ARCHIVE)
