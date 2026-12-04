idf_component_register(SRCS "filtered_host_main.c" "lwip_hooks.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES nvs_flash esp_netif lwip)
