idf_component_register(SRCS "fatfs_ext_flash_jrnl_bdl_main.c" "example_ext_flash.c"
                    PRIV_REQUIRES fatfs esp_blockdev esp_blockdev_util spi_flash esp_driver_spi wear_levelling esp_jrnl
                    INCLUDE_DIRS ".")
