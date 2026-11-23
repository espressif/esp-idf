idf_component_register(SRCS "test_main.c"
                            "test_sublayer_common.c"
                            "test_sublayer_events.c"
                            "test_sublayer_hooks.c"
                            "test_sublayer_switch.c"
                            "test_sublayer_mtu.c"
                            "test_sublayer_security.c"
                       INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS "../../../src/sublayer"
                                         "../../../src/macsec"
                                         "../../../../wpa_supplicant/src"
                       PRIV_REQUIRES unity esp_eth esp_eth_security esp_netif esp_event esp_timer lwip wpa_supplicant
                       WHOLE_ARCHIVE)
