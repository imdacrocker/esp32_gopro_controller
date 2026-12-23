idf_component_register(
    SRCS
        "driver.c"
        "connection.c"
        "command.c"
        "status.c"
        "http_status.c"
        "gpcontrol_status_parse.c"
        "http_framing.c"
        "udp.c"
        "settings.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "."
    REQUIRES
        gopro_model
        # camera_telemetry_t crosses this component's boundary via
        # rc_get_telemetry / the camera_driver_t vtable.
        cam_core
        # gpcontrol_status_parse.c parses the camera's status JSON.
        espressif__cjson
        camera_manager_wireless
        can_manager
        wifi_manager
        esp_timer
        freertos
        lwip
        esp_wifi
)
