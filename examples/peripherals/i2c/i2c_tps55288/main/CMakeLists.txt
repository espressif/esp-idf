idf_component_register(SRCS "i2c_tps55288_main.c" "cmd_tps55288.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES console esp_driver_gpio esp_driver_i2c)
