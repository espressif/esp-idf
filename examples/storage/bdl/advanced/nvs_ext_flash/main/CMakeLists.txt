idf_component_register(SRCS "nvs_ext_flash_bdl_main.c" "example_ext_flash.c"
                    PRIV_REQUIRES nvs_flash esp_blockdev esp_blockdev_util spi_flash esp_driver_spi
                    INCLUDE_DIRS ".")
