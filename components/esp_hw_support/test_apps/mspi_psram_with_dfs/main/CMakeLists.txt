set(srcs
    "test_app_main.c"
    "test_psram_with_dfs.c"
    "test_cache_sync_with_dfs.c"
)

# In order for the cases defined by `TEST_CASE` to be linked into the final elf,
# the component can be registered as WHOLE_ARCHIVE
idf_component_register(SRCS ${srcs}
                       PRIV_REQUIRES unity test_utils spi_flash esp_partition esp_pm esp_mm heap esp_driver_gptimer
                                     esp_sleep
                       WHOLE_ARCHIVE)
