# gpcontrol_http_api — shared, ESP-IDF-free reference for the LEGACY GoPro
# gpControl HTTP API (path builders + spec constants).  Sibling of
# opengopro_http_api.  See docs/design/gpcontrol-http-api.md.
#
# Intentionally depends on NOTHING (no ESP-IDF, no transport, no camera_model_t),
# so the category sources are also compiled directly by the host unit tests
# (tests/host/test_gpcontrol_http_api.c).
idf_component_register(
    SRCS
        "control.c"
        "query.c"
        "settings.c"
    INCLUDE_DIRS
        "include"
)
