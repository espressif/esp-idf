idf_component_register(SRCS "test_main.c"
                            "test_sublayer_common.c"
                            "test_sublayer_events.c"
                            "test_sublayer_hooks.c"
                            "test_sublayer_switch.c"
                            "test_sublayer_mtu.c"
                       INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS "../../../src/sublayer"
                       PRIV_REQUIRES unity esp_eth esp_netif esp_event lwip
                       WHOLE_ARCHIVE)
