idf_build_get_property(target IDF_TARGET)
idf_build_get_property(non_os_build NON_OS_BUILD)

if(${target} STREQUAL "linux")
    idf_component_register(SRCS "linux/spi_flash_linux.c"
                          "linux/flash_mmap.c"
                          "spi_flash_blockdev.c"
                           INCLUDE_DIRS include
                           REQUIRES esp_hal_mspi esp_mspi esp_blockdev)
    return()
endif()

if(non_os_build OR CONFIG_APP_BUILD_TYPE_PURE_RAM_APP)
    set(srcs "")
    set(priv_requires bootloader_support soc esp_hal_gpio esp_hal_cache)
else()
    set(srcs "")

    # New implementation after IDF v4.0
    list(APPEND srcs
        "spi_flash_chip_drivers.c"
        "spi_flash_chip_generic.c"
        "spi_flash_chip_issi.c"
        "spi_flash_chip_mxic.c"
        "spi_flash_chip_gd.c"
        "spi_flash_chip_winbond.c"
        "spi_flash_chip_puya.c"
        "spi_flash_chip_boya.c"
        "spi_flash_chip_mxic_opi.c"
        "spi_flash_chip_th.c"
        "memspi_host_driver.c"
        "spi_flash_blockdev.c")

    set(cache_srcs
        "flash_mmap.c"
        "esp_flash_api.c"
        "esp_flash_spi_init.c"
        "spi_flash_os_func_app.c"
        "spi_flash_os_func_noos.c")

    list(APPEND srcs ${cache_srcs})
    set(priv_requires bootloader_support soc esp_hal_gpio esp_driver_gpio esp_mm)

    if(${target} STREQUAL "esp32s2")
        list(APPEND priv_requires esp_security)
    endif()
endif()

idf_component_register(SRCS "${srcs}"
                    REQUIRES hal esp_hal_mspi esp_mspi esp_blockdev
                    PRIV_REQUIRES "${priv_requires}"
                    INCLUDE_DIRS include
                    LDFRAGMENTS linker.lf)

idf_define_esp_err_codes(HEADERS include/spi_flash_mmap.h include/esp_flash_err.h)

# Avoid cache miss by unexpected inlineing when built by -Os
set_source_files_properties(${cache_srcs} PROPERTIES COMPILE_FLAGS "-fno-inline-functions")
if(CMAKE_C_COMPILER_ID MATCHES "GNU")
    # These flags are GCC specific
    set_property(SOURCE ${cache_srcs} APPEND_STRING PROPERTY COMPILE_FLAGS
        " -fno-inline-small-functions -fno-inline-functions-called-once")
endif()

if(NOT non_os_build AND NOT CONFIG_APP_BUILD_TYPE_PURE_RAM_APP)
    if(CONFIG_SPIRAM)
        # [refactor-todo]: requires "esp_psram" for few MMU usages in `flash_mmap.c`
        # will be replaced with MMU requirements
        idf_component_optional_requires(PRIVATE esp_psram)
    endif()
    if(IDF_BUILD_V2 AND CONFIG_SPI_FLASH_FREQ_LIMIT_C5_240MHZ)
        # esp_pm implements the callbacks that limit the CPU frequency during
        # encrypted flash writes, whether or not PM is enabled.
        idf_component_include(esp_pm)
        target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_pm)
    endif()
    if(IDF_BUILD_V2)
        # esp_partition registers the partition protection callbacks that the
        # main flash write and erase paths require.
        idf_component_include(esp_partition)
        target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_partition)
    endif()
    # Force linking init_flash ESP_SYSTEM_INIT_FN to ensure it's not discarded by linker
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_flash_spi_init_include_func")
endif()
