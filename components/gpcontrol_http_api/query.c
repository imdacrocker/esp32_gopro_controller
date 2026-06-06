/* query.c — legacy gpControl read-only / info path builders. */
#include "gpcontrol_http_query.h"
#include "gpcontrol_http_internal.h"

int gpcontrol_http_query_root(char *buf, size_t n)
{
    return gpcontrol_http_emit(buf, n, "/gp/gpControl");
}

int gpcontrol_http_query_info(char *buf, size_t n)
{
    return gpcontrol_http_emit(buf, n, "/gp/gpControl/info");
}

int gpcontrol_http_query_status(char *buf, size_t n)
{
    return gpcontrol_http_emit(buf, n, "/gp/gpControl/status");
}

int gpcontrol_http_query_media_list(char *buf, size_t n)
{
    return gpcontrol_http_emit(buf, n, "/gp/gpMediaList");
}
