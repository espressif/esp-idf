idf_component_register(SRCS "test_app_trace_main.c" "test_trace.c" "test_trace_lock.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES esp_trace unity esp_driver_gptimer
                    WHOLE_ARCHIVE)
