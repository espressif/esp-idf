idf_component_register(SRCS "test_app_main.c"
                            "test_cache_arbiter_livelock.c"
                    PRIV_INCLUDE_DIRS .
                    PRIV_REQUIRES "unity" "esp_system" "esp_psram"
                    WHOLE_ARCHIVE)
