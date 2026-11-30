set(srcs "test_app_main.c"
         "dac_test_utils.c"
         "test_dac.c")

if(CONFIG_DAC_ISR_IRAM_SAFE)
    list(APPEND srcs "test_dac_iram.c")
endif()

set(priv_requires unity esp_driver_dac esp_timer)

if(IDF_TARGET STREQUAL "esp32")
    list(APPEND srcs "dac_test_adc_oneshot.c")
    list(APPEND priv_requires esp_adc esp_driver_i2s)
elseif(IDF_TARGET STREQUAL "esp32s2")
    list(APPEND srcs "dac_test_adc_oneshot.c")
    list(APPEND priv_requires esp_adc esp_driver_spi)
elseif(IDF_TARGET STREQUAL "esp32s31")
    list(APPEND srcs "dac_test_adc_phy_sar2.c")
    list(APPEND priv_requires esp_phy nvs_flash)
endif()

# In order for the cases defined by `TEST_CASE` to be linked into the final elf,
# the component can be registered as WHOLE_ARCHIVE
idf_component_register(SRCS ${srcs}
                       PRIV_REQUIRES ${priv_requires}
                       WHOLE_ARCHIVE)
