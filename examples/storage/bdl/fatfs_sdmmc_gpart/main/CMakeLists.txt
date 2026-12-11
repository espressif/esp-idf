idf_component_register(SRCS "fatfs_sdmmc_gpart_bdl_main.c" "example_sdmmc.c"
                    PRIV_REQUIRES fatfs esp_blockdev esp_blockdev_util sdmmc esp_driver_sdmmc
                    INCLUDE_DIRS ".")
