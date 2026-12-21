idf_component_register(SRCS "multi_class_main.c"
                            "class_driver.c"
                            "class_hid.c"
                            "class_msc.c"
                            "class_cdc.c"
                            "app_commands.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES fatfs esp_driver_gpio console)
