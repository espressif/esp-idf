set(priv_requires unity console)
set(srcs "test_app_main.c" "test_console.c")

if(NOT CONFIG_IDF_TARGET_LINUX)
    list(APPEND priv_requires esp_driver_uart)
else()
    list(APPEND srcs "test_linenoise_linux.c")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES ${priv_requires}
                       WHOLE_ARCHIVE)
