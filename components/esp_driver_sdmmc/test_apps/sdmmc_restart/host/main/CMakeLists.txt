idf_component_register(SRCS "host_main.c"
                       PRIV_REQUIRES driver esp_driver_sdmmc hal esp_hw_support
                                     esp_psram esp_timer esp_serial_slave_link)
