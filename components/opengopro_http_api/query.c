/* query.c — Open GoPro HTTP "Query" category path builders. */
#include "opengopro_http_query.h"
#include "opengopro_http_internal.h"

int opengopro_http_query_state(char *buf, size_t n)
{
    return opengopro_http_emit(buf, n, "/gopro/camera/state");
}

int opengopro_http_query_info(char *buf, size_t n)
{
    return opengopro_http_emit(buf, n, "/gopro/camera/info");
}

int opengopro_http_query_version(char *buf, size_t n)
{
    return opengopro_http_emit(buf, n, "/gopro/version");
}
