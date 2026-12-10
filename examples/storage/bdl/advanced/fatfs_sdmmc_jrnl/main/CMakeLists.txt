idf_component_register(SRCS "fatfs_sdmmc_jrnl_bdl_main.c" "example_sdmmc.c"
                    PRIV_REQUIRES fatfs esp_blockdev sdmmc esp_driver_sdmmc esp_jrnl
                    INCLUDE_DIRS ".")
