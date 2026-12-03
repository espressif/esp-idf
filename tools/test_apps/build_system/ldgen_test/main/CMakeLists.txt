idf_component_register(SRCS "src1.c" "src2.c" "test_main.c" "consts.c"
                       INCLUDE_DIRS "."
                       # Build system v1 needs esp_psram in the build graph before Kconfig loads.
                       PRIV_REQUIRES prebuilt esp_psram
                       LDFRAGMENTS "linker.lf")
