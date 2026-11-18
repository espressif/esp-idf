idf_build_get_property(target IDF_TARGET)
idf_build_get_property(arch IDF_TARGET_ARCH)
idf_build_get_property(idf_ver_def IDF_VER)
idf_component_get_property(heap_dir heap COMPONENT_DIR)

set(srcs)
set(include)

# Common core implementation for TEE
set(srcs "core/esp_tee_init.c"
         "core/esp_tee_intr.c"
         "core/esp_secure_services.c"
         "core/esp_secure_services_iram.c"
         "core/esp_secure_dispatcher.c"
         "core/esp_secure_service_table.c")

if(CONFIG_SECURE_TEE_EXT_FLASH_MEMPROT_SPI1)
    list(APPEND srcs "core/esp_secure_services_spi1.c")
endif()

# Arch specific implementation for TEE
if(CONFIG_SOC_INT_PLIC_SUPPORTED)
    list(APPEND srcs "arch/${arch}/esp_tee_vectors_plic.S"
                     "arch/${arch}/esp_tee_vector_table_plic.S")
elseif(CONFIG_SOC_INT_CLIC_SUPPORTED)
    list(APPEND srcs "arch/${arch}/esp_tee_vectors_clic.S"
                     "arch/${arch}/esp_tee_vector_table_clic.S")
endif()

# SoC specific implementation for TEE
list(APPEND srcs "soc/${target}/esp_tee_secure_sys_cfg.c"
                 "soc/${target}/esp_tee_pmp_pma_prot_cfg.c"
                 "soc/${target}/esp_tee_apm_prot_cfg.c")

list(APPEND srcs "soc/common/esp_tee_apm_intr.c"
                 "soc/common/esp_tee_reset.c")

if(CONFIG_SOC_AES_SUPPORTED)
    list(APPEND srcs "soc/common/esp_tee_aes_intr.c")
endif()

# Common module implementation for TEE

# Panic handler implementation for TEE
list(APPEND srcs "common/panic/esp_tee_panic.c"
                 "common/panic/panic_helper_riscv.c")

# Brownout detector
list(APPEND srcs "common/brownout.c")

list(APPEND include "include"
                    "common"
                    "soc/common/include"
                    "soc/${target}/include")

if(CONFIG_SOC_INT_PLIC_SUPPORTED)
    list(APPEND include "include/plic")
elseif(CONFIG_SOC_INT_CLIC_SUPPORTED)
    list(APPEND include "include/clic")
endif()

# Heap
list(APPEND srcs "common/multi_heap.c")

# TLSF implementation for heap
list(APPEND include "${heap_dir}/tlsf")
list(APPEND include "${heap_dir}/rom_patches/include")

# esp_app_desc_t configuration structure for TEE
list(APPEND srcs "common/esp_app_desc_tee.c")

# Newlib syscalls stub implementation
list(APPEND srcs "common/syscall_stubs.c")

# Keep the ROM function-pointer globals shared with the REE under TEE control
list(APPEND srcs "common/esp_tee_rom_guard.c")

# cmakev2 links only the declared dependencies. cmakev1 appends every component
# of the build to a main component that declares none (tools/cmake/project.cmake,
# "Special treatment for 'main' component"). Keep that behaviour in cmakev1 so
# that custom secure service components depending on main keep building.
set(deps)
if(IDF_BUILD_V2)
    set(deps REQUIRES esp_tee
             PRIV_REQUIRES bootloader_support efuse esp_app_format
                           esp_hal_mspi esp_hal_pmu esp_hal_uart esp_hal_wdt
                           esp_hal_security esp_security esp_system mbedtls nvs_flash
                           esp_stdio attestation tee_flash_mgr tee_ota_ops tee_sec_storage
                           ${CUSTOM_SECURE_SERVICE_COMPONENT})
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS ${include}
                       ${deps})

# NOTE: The ESP32-H2 and C61 ROM does not have sprintf/snprintf implementation,
# thus newlib-nano implementation from the toolchain has been used.
if(CONFIG_LIBC_NEWLIB AND (CONFIG_IDF_TARGET_ESP32H2 OR CONFIG_IDF_TARGET_ESP32C61))
    target_link_libraries(${COMPONENT_LIB} INTERFACE "--specs=nano.specs")
endif()

# TODO: Currently only -Og optimization level works correctly at runtime
set_source_files_properties("core/esp_secure_dispatcher.c" PROPERTIES COMPILE_FLAGS "-Og")

include(${CMAKE_CURRENT_LIST_DIR}/ld/esp_tee_ld.cmake)

# esp_app_desc_t configuration structure for TEE: Linking symbol and trimming project version and name
target_link_libraries(${COMPONENT_LIB} PRIVATE "-u esp_app_desc_tee_include_impl")

# Newlib syscalls stub implementation: Linking symbol
target_link_libraries(${COMPONENT_LIB} PRIVATE "-u esp_tee_include_syscalls_impl")

target_link_libraries(${COMPONENT_LIB} PRIVATE "-u esp_tee_include_heap_impl")

# cut PROJECT_VER and PROJECT_NAME to required 32 characters.
idf_build_get_property(project_ver PROJECT_VER)
idf_build_get_property(project_name PROJECT_NAME)
string(SUBSTRING "${project_ver}" 0 31 PROJECT_VER_CUT)
string(SUBSTRING "${project_name}" 0 31 PROJECT_NAME_CUT)
message(STATUS "App \"${PROJECT_NAME_CUT}\" version: ${PROJECT_VER_CUT}")

set_source_files_properties(
    SOURCE "common/esp_app_desc_tee.c"
    PROPERTIES COMPILE_DEFINITIONS
    "PROJECT_VER=\"${PROJECT_VER_CUT}\"; PROJECT_NAME=\"${PROJECT_NAME_CUT}\"; IDF_VER_DEF=\"${idf_ver_def}\"")
