idf_build_get_property(target IDF_TARGET)

if(${target} STREQUAL "linux")
    return() # This component is not supported by the POSIX/Linux simulator
else()
    set(linker_fragments linker.lf)
endif()

set(wifi_enabled FALSE)
if(CONFIG_ESP_WIFI_ENABLED OR CONFIG_ESP_HOST_WIFI_ENABLED)
    set(wifi_enabled TRUE)
endif()

set(eth_security_enabled FALSE)
if(CONFIG_ETH_802_1X_ENABLE OR CONFIG_ETH_MACSEC_MKA_ENABLE)
    set(eth_security_enabled TRUE)
endif()

if(NOT wifi_enabled AND NOT eth_security_enabled AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    # This component provides only "esp_supplicant" headers if WiFi and Ethernet security are not enabled
    # (implementation supported optionally in a managed component esp_wifi_remote)
    idf_component_register(INCLUDE_DIRS esp_supplicant/include)
    return()
endif()

if(wifi_enabled)
    set(srcs "port/os_xtensa.c"
    "port/eloop.c"
    "src/ap/ap_config.c"
    "src/ap/ieee802_1x.c"
    "src/ap/wpa_auth.c"
    "src/ap/wpa_auth_ie.c"
    "src/ap/pmksa_cache_auth.c"
    "src/ap/sta_info.c"
    "src/ap/ieee802_11.c"
    "src/ap/comeback_token.c"
    "src/common/sae.c"
    "src/common/dragonfly.c"
    "src/common/wpa_common.c"
    "src/utils/bitfield.c"
    "src/crypto/aes-siv.c"
    "src/crypto/sha256-kdf.c"
    "src/crypto/ccmp.c"
    "src/crypto/aes-gcm.c"
    "src/crypto/crypto_ops.c"
    "src/crypto/dh_group5.c"
    "src/crypto/dh_groups.c"
    "src/crypto/ms_funcs.c"
    "src/crypto/sha1-tlsprf.c"
    "src/crypto/sha256-tlsprf.c"
    "src/crypto/sha384-tlsprf.c"
    "src/crypto/sha256-prf.c"
    "src/crypto/sha1-prf.c"
    "src/crypto/sha384-prf.c"
    "src/crypto/md4-internal.c"
    "src/crypto/sha1-tprf.c"
    "src/eap_common/eap_wsc_common.c"
    "src/common/ieee802_11_common.c"
    "src/eap_peer/chap.c"
    "src/eap_peer/eap.c"
    "src/eap_peer/eap_common.c"
    "src/eap_peer/eap_mschapv2.c"
    "src/eap_peer/eap_peap.c"
    "src/eap_peer/eap_peap_common.c"
    "src/eap_peer/eap_gtc.c"
    "src/eap_peer/eap_tls.c"
    "src/eap_peer/eap_tls_common.c"
    "src/eap_peer/eap_ttls.c"
    "src/eap_peer/mschapv2.c"
    "src/eap_peer/eap_fast.c"
    "src/eap_peer/eap_fast_common.c"
    "src/eap_peer/eap_fast_pac.c"
    "src/rsn_supp/pmksa_cache.c"
    "src/rsn_supp/wpa.c"
    "src/rsn_supp/wpa_ie.c"
    "src/utils/base64.c"
    "src/utils/common.c"
    "src/utils/ext_password.c"
    "src/utils/uuid.c"
    "src/utils/wpabuf.c"
    "src/utils/wpa_debug.c"
    "src/utils/json.c"
    "src/wps/wps.c"
    "src/wps/wps_attr_build.c"
    "src/wps/wps_attr_parse.c"
    "src/wps/wps_attr_process.c"
    "src/wps/wps_common.c"
    "src/wps/wps_dev_attr.c"
    "src/wps/wps_enrollee.c")

else()
    # Ethernet-only 802.1X/MKA: compile only transport-neutral supplicant
    # pieces. AP/RSN/SAE/WPS sources contain direct esp_wifi dependencies and
    # are deliberately excluded.
    set(srcs
        "port/os_xtensa.c"
        "port/eloop.c"
        "src/utils/common.c"
        "src/utils/wpabuf.c"
        "src/utils/wpa_debug.c")

    if(CONFIG_ETH_802_1X_ENABLE)
        list(APPEND srcs
            "src/utils/bitfield.c"
            "src/utils/base64.c"
            "src/utils/ext_password.c"
            "src/crypto/sha256-kdf.c"
            "src/crypto/dh_group5.c"
            "src/crypto/dh_groups.c"
            "src/crypto/ms_funcs.c"
            "src/crypto/sha1-tlsprf.c"
            "src/crypto/sha256-tlsprf.c"
            "src/crypto/sha384-tlsprf.c"
            "src/crypto/sha256-prf.c"
            "src/crypto/sha1-prf.c"
            "src/crypto/sha384-prf.c"
            "src/crypto/md4-internal.c"
            "src/crypto/sha1-tprf.c"
            "src/eap_peer/chap.c"
            "src/eap_peer/eap.c"
            "src/eap_peer/eap_common.c"
            "src/eap_peer/eap_mschapv2.c"
            "src/eap_peer/eap_peap.c"
            "src/eap_peer/eap_peap_common.c"
            "src/eap_peer/eap_tls.c"
            "src/eap_peer/eap_tls_common.c"
            "src/eap_peer/eap_ttls.c"
            "src/eap_peer/mschapv2.c")
    endif()
endif()

set(esp_srcs "")
if(wifi_enabled)
    set(esp_srcs "esp_supplicant/src/esp_eap_client.c"
        "esp_supplicant/src/esp_wpa_main.c"
        "esp_supplicant/src/esp_wpas_glue.c"
        "esp_supplicant/src/esp_common.c"
        "esp_supplicant/src/esp_wps.c"
        "esp_supplicant/src/esp_wpa3.c"
        "esp_supplicant/src/esp_wpa3_offload.c"
        "esp_supplicant/src/esp_owe.c"
        "esp_supplicant/src/esp_nan_supplicant.c")
    if(CONFIG_ESP_WIFI_SOFTAP_SUPPORT)
        list(APPEND esp_srcs "esp_supplicant/src/esp_hostap.c")
    endif()
endif()

if(CONFIG_ESP_SUPPLICANT_SHARED_ELOOP AND (wifi_enabled OR CONFIG_ETH_802_1X_ENABLE))
    list(APPEND esp_srcs "esp_supplicant/src/esp_eap_methods.c")
endif()

# Ethernet IEEE 802.1X supplicant support
if(CONFIG_ETH_802_1X_ENABLE)
    list(APPEND esp_srcs "esp_supplicant/src/esp_eth_eap_client.c")
endif()

# IEEE 802.1X MKA / MACsec key agreement support
if(CONFIG_ETH_MACSEC_MKA_ENABLE)
    list(APPEND esp_srcs
        "src/pae/ieee802_1x_kay.c"
        "src/pae/ieee802_1x_cp.c"
        "src/pae/ieee802_1x_key.c"
        "src/pae/ieee802_1x_secy_ops.c"
        "esp_supplicant/src/l2_packet_esp.c"
        "esp_supplicant/src/esp_eth_mka.c")
endif()

if(CONFIG_ETH_802_1X_ENABLE OR CONFIG_ETH_MACSEC_MKA_ENABLE)
    list(APPEND esp_srcs "esp_supplicant/src/esp_eth_security_handler.c")
endif()

set(use_mbedtls_tls FALSE)
if(CONFIG_ESP_WIFI_MBEDTLS_TLS_CLIENT OR CONFIG_ETH_802_1X_ENABLE)
    set(use_mbedtls_tls TRUE)
endif()

if(use_mbedtls_tls)
    set(tls_src "esp_supplicant/src/crypto/tls_mbedtls.c")
elseif(wifi_enabled)
    # Preserve the existing Wi-Fi internal TLS option.
    set(tls_src
    "src/tls/asn1.c"
    "src/tls/bignum.c"
    "src/tls/pkcs1.c"
    "src/tls/pkcs5.c"
    "src/tls/pkcs8.c"
    "src/tls/bignum.c"
    "src/tls/rsa.c"
    "src/crypto/tls_internal.c"
    "src/tls/tlsv1_client.c"
    "src/tls/tlsv1_client_read.c"
    "src/tls/tlsv1_client_write.c"
    "src/tls/tlsv1_common.c"
    "src/tls/tlsv1_cred.c"
    "src/tls/tlsv1_record.c"
    "src/tls/tlsv1_client_ocsp.c"
    "src/tls/x509v3.c")
else()
    # MKA-only Ethernet security does not need a TLS implementation.
    set(tls_src "")
endif()

set(use_mbedtls_crypto FALSE)
if(CONFIG_ESP_WIFI_MBEDTLS_CRYPTO OR eth_security_enabled)
    set(use_mbedtls_crypto TRUE)
endif()

if(use_mbedtls_crypto)
    set(crypto_src
    "esp_supplicant/src/crypto/crypto_mbedtls.c"
    "esp_supplicant/src/crypto/crypto_mbedtls-bignum.c"
    "esp_supplicant/src/crypto/crypto_mbedtls-rsa.c"
    "esp_supplicant/src/crypto/crypto_mbedtls-ec.c")
    if(CONFIG_MBEDTLS_HARDWARE_SHA)
        if(NOT CONFIG_SOC_SHA_SUPPORT_PARALLEL_ENG)
            list(APPEND crypto_src "esp_supplicant/src/crypto/fastpsk.c")
        else()
            list(APPEND crypto_src "esp_supplicant/src/crypto/fastpbkdf2.c")
        endif()
    endif()
    # Add internal RC4 as RC4 has been removed from mbedtls
    set(crypto_src ${crypto_src} "src/crypto/rc4.c")
    if(NOT CONFIG_MBEDTLS_DES_C)
        set(crypto_src ${crypto_src} "src/crypto/des-internal.c")
    endif()
    if(NOT CONFIG_MBEDTLS_SHA1_C AND NOT CONFIG_MBEDTLS_HARDWARE_SHA)
        set(crypto_src ${crypto_src} "src/crypto/sha1-pbkdf2.c"
                       ${crypto_src} "src/crypto/sha1.c"
                       ${crypto_src} "src/crypto/sha1-internal.c")
    endif()
    if(NOT CONFIG_MBEDTLS_SHA1_C AND CONFIG_MBEDTLS_HARDWARE_SHA)
        set(crypto_src ${crypto_src} "src/crypto/sha1.c")
    endif()
    # Enabling this only for WiFi is probably not a good idea since MbedTLS
    # uses generic crypto init/update functions for this. That causes
    # binary size increment since all the other enabled module
    # functions will also linked in. Even after not using direct MbedTLS APIs
    # for these, these API are still faster since these all will be using
    # AES APIs which is using hardware AES blocks.
    if(NOT CONFIG_MBEDTLS_CMAC_C)
        set(crypto_src ${crypto_src} "src/crypto/aes-omac1.c")
    endif()
    if(NOT CONFIG_MBEDTLS_NIST_KW_C)
        set(crypto_src ${crypto_src}
        "src/crypto/aes-wrap.c"
        "src/crypto/aes-unwrap.c")
    endif()
    if(NOT CONFIG_MBEDTLS_NIST_KW_C OR NOT CONFIG_MBEDTLS_CMAC_C OR NOT CONFIG_MBEDTLS_CCM_C)
        set(crypto_src ${crypto_src} "src/crypto/aes-ccm.c")
    endif()
else()
    set(crypto_src
    "src/crypto/rc4.c"
    "src/crypto/aes-ctr.c"
    "src/crypto/aes-cbc.c"
    "src/crypto/aes-ccm.c"
    "src/crypto/aes-internal-dec.c"
    "src/crypto/aes-internal-enc.c"
    "src/crypto/aes-internal.c"
    "src/crypto/aes-omac1.c"
    "src/crypto/aes-unwrap.c"
    "src/crypto/aes-wrap.c"
    "src/crypto/crypto_internal-cipher.c"
    "src/crypto/crypto_internal-modexp.c"
    "src/crypto/crypto_internal-rsa.c"
    "src/crypto/crypto_internal.c"
    "src/crypto/des-internal.c"
    "src/crypto/md4-internal.c"
    "src/crypto/md5-internal.c"
    "src/crypto/md5.c"
    "src/crypto/sha1-internal.c"
    "src/crypto/sha1-pbkdf2.c"
    "src/crypto/sha1.c"
    "src/crypto/sha256-internal.c"
    "src/crypto/sha256.c"
    "src/crypto/sha384-internal.c"
    "src/crypto/sha512-internal.c"
    "src/crypto/sha256.c")
endif()

if(CONFIG_ESP_WIFI_11KV_SUPPORT OR CONFIG_ESP_WIFI_11R_SUPPORT)
    set(roaming_src
    "src/common/ieee802_11_common.c")
    if(CONFIG_ESP_WIFI_RRM_SUPPORT)
        set(roaming_src ${roaming_src} "src/common/rrm.c")
    endif()
    if(CONFIG_ESP_WIFI_WNM_SUPPORT)
        set(roaming_src ${roaming_src} "src/common/wnm_sta.c")
    endif()
    if(CONFIG_ESP_WIFI_11R_SUPPORT)
        set(roaming_src ${roaming_src} "src/rsn_supp/wpa_ft.c")
    endif()
else()
    set(roaming_src "")
endif()

if(wifi_enabled AND CONFIG_ESP_WIFI_ENABLE_SAE_PK)
    # SAE-PK is Wi-Fi-only; Ethernet EAP builds must not compile Wi-Fi RSN code.
    set(srcs ${srcs}
    "src/common/sae_pk.c")
endif()

if(CONFIG_ESP_WIFI_11KV_SUPPORT OR CONFIG_ESP_WIFI_11R_SUPPORT)
    set(srcs ${srcs}
    "src/common/bss.c"
    "src/common/scan.c"
    "esp_supplicant/src/esp_scan.c")
endif()

if(CONFIG_ESP_WIFI_MBO_SUPPORT)
    set(mbo_src "src/common/mbo.c")
else()
    set(mbo_src "")
endif()

if(CONFIG_ESP_WIFI_DPP_SUPPORT)
    set(dpp_src "src/common/dpp.c"
    "src/common/dpp_crypto.c"
    "esp_supplicant/src/esp_dpp.c")
else()
    set(dpp_src "")
endif()

if(CONFIG_ESP_WIFI_WPS_SOFTAP_REGISTRAR)
    set(wps_registrar_src
    "src/ap/wps_hostapd.c"
    "src/eap_server/eap_server.c"
    "src/eap_server/eap_server_methods.c"
    "src/eap_server/eap_server_wsc.c"
    "src/ap/eap_user_db.c"
    "src/eapol_auth/eapol_auth_sm.c"
    "src/eap_server/eap_server_identity.c"
    "esp_supplicant/src/esp_hostpad_wps.c"
    "src/wps/wps_registrar.c")
else()
    set(wps_registrar_src "")
endif()

if(CONFIG_ESP_WIFI_NAN_USD_ENABLE)
    set(usd_src
    "src/common/nan_de.c"
    "esp_supplicant/src/esp_nan_usd.c")
else()
    set(usd_src "")
endif()

if(CONFIG_ESP_WIFI_PASN_SUPPORT)
    set(pasn_src
    "src/pasn/pasn_common.c"
    "src/pasn/pasn_initiator.c"
    "src/pasn/pasn_responder.c")
else()
    set(pasn_src "")
endif()

if(CONFIG_ESP_WIFI_NAN_PAIRING)
    set(nan_pair_src
    "esp_supplicant/src/esp_nan_supplicant.c")
else()
    set(nan_pair_src "")
endif()

# These are requirements in every configuration: requirements are collected
# before sdkconfig is loaded, so one that depends on a CONFIG_ value is dropped.
set(wpa_priv_requires mbedtls esp_timer esp_wifi esp_netif esp_event)
if(eth_security_enabled)
    # esp_eth_com.h publicly includes hal/eth_types.h from esp_hal_emac.
    # Declare both directly: the esp_eth <-> wpa_supplicant cycle can prevent
    # transitive PUBLIC requirements from propagating to this compilation.
    list(APPEND wpa_priv_requires esp_eth esp_hal_emac)
    if(CONFIG_ETH_USE_SPI_ETHERNET)
        # esp_eth_driver.h exposes the SPI MAC types for this legal Kconfig
        # combination, even though the security layer does not operate SPI.
        list(APPEND wpa_priv_requires esp_driver_spi esp_hal_gpspi)
    endif()
endif()

idf_component_register(SRCS "${srcs}" "${esp_srcs}" "${tls_src}" "${roaming_src}"
                            "${crypto_src}" "${mbo_src}" "${dpp_src}" "${wps_registrar_src}"
                            "${usd_src}" "${pasn_src}" "${nan_pair_src}"
                    INCLUDE_DIRS include port/include esp_supplicant/include
                    PRIV_INCLUDE_DIRS src src/utils src/common esp_supplicant/src src/crypto
                                      esp_supplicant/include/esp_private
                    LDFRAGMENTS   ${linker_fragments}
                    PRIV_REQUIRES ${wpa_priv_requires})

if(wifi_enabled)
    idf_component_get_property(esp_wifi_dir esp_wifi COMPONENT_DIR)
    idf_component_get_property(esp_netif_dir esp_netif COMPONENT_DIR)
    idf_component_get_property(esp_event_dir esp_event COMPONENT_DIR)
    # Wi-Fi and supplicant depend on one another; the cycle does not reliably
    # propagate Wi-Fi headers or their esp_netif/esp_event dependencies to
    # supplicant. Add the direct include roots required by esp_wifi.h.
    target_include_directories(${COMPONENT_LIB} BEFORE PRIVATE
        "${esp_wifi_dir}/include"
        "${esp_wifi_dir}/wifi_apps/roaming_app/include"
        "${esp_netif_dir}/include"
        "${esp_event_dir}/include")
endif()

if(eth_security_enabled)
    # esp_eth and wpa_supplicant can form a build-graph cycle through the
    # security-session owner. Require the Ethernet API headers explicitly,
    # including in simultaneous Wi-Fi + Ethernet configurations.
    idf_component_get_property(esp_eth_dir esp_eth COMPONENT_DIR)
    idf_component_get_property(esp_hal_emac_dir esp_hal_emac COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} BEFORE PRIVATE
        "${esp_eth_dir}/include"
        # esp_eth_com.h includes hal/eth_types.h. Because the Ethernet
        # session depends on the supplicant, ESP-IDF's cyclic component
        # graph does not propagate this PUBLIC include from esp_eth.
        "${esp_hal_emac_dir}/include")
    if(CONFIG_ETH_USE_SPI_ETHERNET)
        # esp_eth_driver.h also includes driver/spi_master.h, which includes
        # hal/spi_types.h. The cyclical security/supplicant dependency needs
        # both public include roots directly for this configuration.
        idf_component_get_property(esp_driver_spi_dir esp_driver_spi COMPONENT_DIR)
        idf_component_get_property(esp_hal_gpspi_dir esp_hal_gpspi COMPONENT_DIR)
        target_include_directories(${COMPONENT_LIB} BEFORE PRIVATE
            "${esp_driver_spi_dir}/include"
            "${esp_hal_gpspi_dir}/include")
    endif()
endif()

if(wifi_enabled AND eth_security_enabled)
    # Ethernet security can pull supplicant objects after the Wi-Fi archives
    # have already been scanned. Seed these Wi-Fi symbols before archive
    # resolution so the cyclic esp_wifi <-> wpa_supplicant dependency links
    # even when the application does not otherwise call a Wi-Fi API.
    target_link_options(${COMPONENT_LIB} INTERFACE
        "LINKER:--undefined=esp_wifi_ipc_internal"
        "LINKER:--undefined=g_wifi_osi_funcs")
endif()

# ESP-DPP and ESP-WPS are Wi-Fi-only APIs.  Generating their error-code
# table in an Ethernet-only build compiles esp_wps.h without the Wi-Fi crypto
# include dependency and fails on esp_wifi_crypto_types.h.
if(wifi_enabled)
    idf_define_esp_err_codes(HEADERS esp_supplicant/include/esp_dpp.h esp_supplicant/include/esp_wps.h)
endif()

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    __ets__
    ESP_SUPPLICANT
    IEEE8021X_EAPOL
    USE_WPA2_TASK
    CONFIG_WPS
    ESPRESSIF_USE
    CONFIG_ECC
    CONFIG_IEEE80211W
    CONFIG_SHA256
    CONFIG_NO_RADIUS
    )

if(wifi_enabled OR CONFIG_ETH_802_1X_ENABLE)
    # Preserve the historical Wi-Fi compile definitions while allowing the
    # Ethernet-only EAP build to select the same peer methods.
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        EAP_PEER_METHOD
        EAP_MSCHAPv2
        EAP_TTLS
        EAP_TLS
        EAP_PEAP)
endif()

if(wifi_enabled)
    # GTC is a Wi-Fi tunneled EAP method; Ethernet's public method policy
    # intentionally remains TLS/PEAP/TTLS.
    target_compile_definitions(${COMPONENT_LIB} PRIVATE EAP_GTC)
endif()

if(CONFIG_MBEDTLS_HARDWARE_SHA)
    if(NOT CONFIG_SOC_SHA_SUPPORT_PARALLEL_ENG)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_FAST_PSK)
    else()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_FAST_PBKDF2)
    endif()
endif()

if(CONFIG_ESP_WIFI_ENABLE_WPA3_SAE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_WPA3_SAE)
endif()
if(CONFIG_ESP_WIFI_ENABLE_SAE_PK)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_SAE_PK)
endif()
if(CONFIG_ESP_WIFI_ENABLE_SAE_H2E)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_SAE_H2E)
endif()
# PASN reuses the SAE module (PWE/crypto + comeback-token mechanism), so
# CONFIG_SAE must be defined whenever SoftAP-SAE or PASN is enabled. AP-side SAE
# authentication paths are additionally gated on CONFIG_ESP_WIFI_SOFTAP_SUPPORT
# in the sources so they stay out of PASN-only (SoftAP-disabled) builds.
if(CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT OR CONFIG_ESP_WIFI_PASN_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_SAE)
endif()
if(CONFIG_ESP_WIFI_WPA3_COMPATIBLE_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_WPA3_COMPAT)
endif()
if(CONFIG_ESP_WIFI_WPS_STRICT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_WPS_STRICT)
endif()
if(CONFIG_ESP_WIFI_WPS_RECONNECT_ON_FAIL)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_WPS_RECONNECT_ON_FAIL)
endif()
if(CONFIG_ESP_WIFI_SUITE_B_192)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_SUITEB192)
endif()
if(CONFIG_WPA_SUITE_B)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_SUITEB)
endif()
if(CONFIG_ESP_WIFI_GCMP_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_GCMP)
endif()
if(CONFIG_ESP_WIFI_GMAC_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_GMAC)
endif()
if(CONFIG_ESP_WIFI_MBO_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_MBO)
endif()
if(CONFIG_ESP_WIFI_DPP_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_DPP)
endif()
if(CONFIG_ESP_WIFI_11KV_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_IEEE80211KV)
endif()
if(CONFIG_ESP_WIFI_RRM_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_RRM)
endif()
if(CONFIG_ESP_WIFI_WNM_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_WNM)
endif()
if(CONFIG_ESP_WIFI_11R_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_IEEE80211R)
endif()
if(CONFIG_ESP_WIFI_TESTING_OPTIONS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_TESTING_OPTIONS)
elseif(CONFIG_ETH_MACSEC_TEST_ENABLE)
    # Export fault hooks from eloop without enabling Wi-Fi DPP/WPS test APIs.
    set_source_files_properties(port/eloop.c PROPERTIES COMPILE_DEFINITIONS CONFIG_TESTING_OPTIONS)
endif()
if(wifi_enabled AND NOT use_mbedtls_tls)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_TLS_INTERNAL_CLIENT
                CONFIG_TLSV11 CONFIG_TLSV12 EAP_FAST)
endif()
if(use_mbedtls_crypto)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_CRYPTO_MBEDTLS)
endif()
if(NOT CONFIG_MBEDTLS_SHA1_C AND NOT CONFIG_MBEDTLS_HARDWARE_SHA)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_CRYPTO_INTERNAL)
endif()
if(CONFIG_ESP_WIFI_WPS_SOFTAP_REGISTRAR)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_WPS_REGISTRAR)
endif()
if(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_OWE_STA)
endif()
if(CONFIG_ESP_WIFI_EAP_TLS1_3)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_TLSV13)
endif()
if(CONFIG_ESP_WIFI_NAN_USD_ENABLE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_NAN_USD)
endif()
if(CONFIG_ESP_WIFI_PASN_SUPPORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_PASN)
endif()
if(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_OWE_SOFTAP)
endif()
set_property(TARGET ${COMPONENT_LIB} APPEND PROPERTY LINK_INTERFACE_MULTIPLICITY 3)

# TODO IDF-15784: remove
# variables can be unused, need to patch submodule
set_source_files_properties(
    esp_supplicant/src/esp_common.c
    PROPERTIES COMPILE_FLAGS
    -Wno-unused-but-set-variable
)

if(CONFIG_COMPILER_STATIC_ANALYZER AND CONFIG_IDF_TOOLCHAIN_GCC)
    set(eloop_analyzer_flags
        -Wno-analyzer-out-of-bounds
        -Wno-analyzer-null-dereference
        -Wno-analyzer-use-of-uninitialized-value
        -Wno-analyzer-free-of-non-heap
    )
    list(JOIN eloop_analyzer_flags " " eloop_analyzer_flags)

    set_source_files_properties(
        src/rsn_supp/wpa.c
        PROPERTIES COMPILE_FLAGS
        -Wno-analyzer-use-of-uninitialized-value
    )
    set_source_files_properties(
        port/eloop.c
        PROPERTIES COMPILE_FLAGS
        "${eloop_analyzer_flags}"
    )
endif()
