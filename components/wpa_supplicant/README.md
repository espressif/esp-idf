## 'wpa_supplicant' ##

This component contains the upstream wpa_supplicant ported for ESP family of platforms.
The Wi-Fi code is tightly coupled with esp_wifi component which has ESP WiFi libraries and header files that are used in ported supplicant. The Ethernet 802.1X/MKA code also works with Wi-Fi disabled.

ESP uses MbedTLS as crypto library therefore MbedTLS component is also required for some features to work (see ESP_WIFI_MBEDTLS_CRYPTO).

To port it for different OS, esp_wifi and wpa_supplicant should be picked up a whole system (preferably with MbedTLS if we want all features to work).

### Ethernet MKA sources

The IEEE 802.1X MKA sources in `src/pae/` come from hostap tag `hostap_2_12`, commit `831364bf02710ad09c2f27d3efa92abeeb5634c0`. They were first imported unmodified, so the git history of `src/pae/` shows the ESP-IDF changes. The ESP-specific Ethernet code is in `esp_supplicant/src` and `esp_supplicant/include/esp_private`.
