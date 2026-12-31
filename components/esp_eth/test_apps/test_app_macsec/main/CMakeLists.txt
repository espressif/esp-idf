idf_component_register(SRCS "test_main.c"
                            "test_macsec.c"
                       PRIV_INCLUDE_DIRS "../../../src/macsec"
                       PRIV_REQUIRES unity esp_eth mbedtls
                       WHOLE_ARCHIVE)
