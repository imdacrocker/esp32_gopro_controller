# opengopro_http_api — shared, ESP-IDF-free reference for the modern Open GoPro
# HTTP API (path builders + spec constants).  See docs/design/opengopro-http-api.md.
#
# Intentionally depends on NOTHING (no ESP-IDF, no transport), so the category
# sources are also compiled directly by the host unit tests
# (tests/host/test_opengopro_http_api.c).
idf_component_register(
    SRCS
        "control.c"
        "query.c"
        "settings.c"
    INCLUDE_DIRS
        "include"
)
