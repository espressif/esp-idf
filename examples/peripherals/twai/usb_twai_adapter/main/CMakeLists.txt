idf_component_register(
    SRCS "usb_twai_main.c"
         "usb_twai_node.c"
         "gs_usb.c"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_twai esp_timer
)
