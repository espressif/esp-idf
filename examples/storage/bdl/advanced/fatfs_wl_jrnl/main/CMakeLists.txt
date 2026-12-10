idf_component_register(SRCS "fatfs_wl_jrnl_bdl_main.c"
                    PRIV_REQUIRES fatfs esp_blockdev esp_partition wear_levelling esp_jrnl
                    INCLUDE_DIRS ".")
