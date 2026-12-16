idf_component_register(SRCS "linux_freertos.c"
                            "test_linux_native_thread_yield.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES "unity" "kernel_tests"
                    WHOLE_ARCHIVE)
