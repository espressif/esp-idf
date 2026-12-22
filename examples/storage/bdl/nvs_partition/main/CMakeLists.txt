idf_component_register(SRCS "nvs_partition_bdl_main.c"
                    PRIV_REQUIRES nvs_flash esp_blockdev esp_partition
                    INCLUDE_DIRS ".")
