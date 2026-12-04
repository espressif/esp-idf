idf_component_register(SRCS "fatfs_wl_bdl_main.c"
                    PRIV_REQUIRES fatfs esp_blockdev esp_partition wear_levelling
                    INCLUDE_DIRS ".")
