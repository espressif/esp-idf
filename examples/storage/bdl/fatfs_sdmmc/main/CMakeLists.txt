idf_component_register(SRCS "fatfs_sdmmc_bdl_main.c" "example_sdmmc.c"
                    PRIV_REQUIRES fatfs esp_blockdev sdmmc esp_driver_sdmmc
                    INCLUDE_DIRS ".")
