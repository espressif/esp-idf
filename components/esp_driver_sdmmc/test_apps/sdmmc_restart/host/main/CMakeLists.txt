idf_component_register(SRCS "host_main.c"
                       PRIV_REQUIRES esp_driver_dma esp_driver_sdmmc esp_hal_sd esp_hw_support
                                     esp_psram esp_timer esp_serial_slave_link)
