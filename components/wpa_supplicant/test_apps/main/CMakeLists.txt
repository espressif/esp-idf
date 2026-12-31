idf_component_register(SRCS
                        "test_crypto.c"
                        "test_dpp.c"
                        "test_eloop.c"
                        "test_fast_pbkdf2.c"
                        "test_offchannel.c"
                        "test_rom_md5.c"
                        "test_sae.c"
                        "test_sae_h2e.c"
                        "test_softap_crypto.c"
                        "test_wpa_supplicant_main.c"
                        "test_wifi_external_bss.c"
                    PRIV_INCLUDE_DIRS "."
                    PRIV_REQUIRES wpa_supplicant mbedtls esp_wifi esp_event unity esp_psram esp_timer
                    WHOLE_ARCHIVE)

idf_component_get_property(esp_supplicant_dir wpa_supplicant COMPONENT_DIR)

if(CONFIG_ESP_WIFI_TESTING_OPTIONS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_TESTING_OPTIONS)
endif()

if(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        CONFIG_OWE_STA
        IEEE8021X_EAPOL
        CONFIG_IEEE80211W
    )
    if(CONFIG_ESP_WIFI_WPA3_COMPATIBLE_SUPPORT)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_WPA3_COMPAT)
    endif()
    if(CONFIG_ESP_WIFI_11R_SUPPORT)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_IEEE80211R)
    endif()
endif()

# Calculate MD5 value of header file esp_wifi_driver.h
file(MD5 ${esp_supplicant_dir}/esp_supplicant/src/esp_wifi_driver.h WIFI_SUPPLICANT_MD5)
string(SUBSTRING "${WIFI_SUPPLICANT_MD5}" 0 7 WIFI_SUPPLICANT_MD5)

# Steal some private include directories from wpa_supplicant
target_include_directories(${COMPONENT_LIB} PRIVATE ${esp_supplicant_dir}/esp_supplicant/src)
target_include_directories(${COMPONENT_LIB} PRIVATE ${esp_supplicant_dir}/src)

add_definitions(-DWIFI_SUPPLICANT_MD5=\"${WIFI_SUPPLICANT_MD5}\")
add_definitions(-DCONFIG_WPA3_SAE)
add_definitions(-DCONFIG_DPP)

# The callback tests inspect private structures; inherit the component's
# actual feature definitions rather than maintaining a second layout list.
idf_component_get_property(esp_supplicant_lib wpa_supplicant COMPONENT_LIB)
get_target_property(softap_crypto_defs ${esp_supplicant_lib} COMPILE_DEFINITIONS)
set_source_files_properties(test_softap_crypto.c PROPERTIES
    COMPILE_DEFINITIONS "${softap_crypto_defs}")
if(CONFIG_ESP_WIFI_SOFTAP_SUPPORT AND
   (CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT OR CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP))
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=esp_wifi_send_mgmt_frm_internal"
        "-Wl,--wrap=esp_wifi_ap_notify_node_sae_auth_done"
        "-Wl,--wrap=esp_wifi_set_appie_internal"
        "-Wl,--wrap=wpa_auth_sta_associated")
    if(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP)
        target_link_libraries(${COMPONENT_LIB} INTERFACE
            "-Wl,--wrap=crypto_ecdh_set_peerkey"
            "-Wl,--wrap=crypto_ecdh_deinit")
    endif()
    if(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT AND CONFIG_ESP_WIFI_ENABLE_SAE_H2E)
        target_link_libraries(${COMPONENT_LIB} INTERFACE
            "-Wl,--wrap=sae_prepare_commit_pt"
            "-Wl,--wrap=sae_deinit_pt"
            "-Wl,--wrap=sae_clear_data"
            "-Wl,--wrap=esp_wifi_ipc_internal")
    endif()
endif()
