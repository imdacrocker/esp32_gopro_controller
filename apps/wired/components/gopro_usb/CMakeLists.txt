idf_component_register(
    SRCS
        "gopro_usb.c"
        # Per-model command -> HTTP API family table (workflow §5.2).
        "gopro_usb_cmdmap.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        # camera_driver_t / camera_types appear in the public header.
        cam_core
    PRIV_REQUIRES
        # Open GoPro (modern) HTTP endpoint path builders + spec constants.
        opengopro_http_api
        # gpControl (legacy) path builders — the GP_API_GP cells in the cmd map.
        gpcontrol_http_api
        can_manager
        esp_http_client
        espressif__cjson
        esp_timer
        freertos
)
