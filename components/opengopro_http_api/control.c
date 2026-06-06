/* control.c — Open GoPro HTTP "Control" category path builders. */
#include "opengopro_http_control.h"
#include "opengopro_http_internal.h"

int opengopro_http_control_shutter(char *buf, size_t n, bool start)
{
    return opengopro_http_emit(buf, n, "/gopro/camera/shutter/%s",
                               start ? "start" : "stop");
}

int opengopro_http_control_wired_usb(char *buf, size_t n, bool enable)
{
    return opengopro_http_emit(buf, n, "/gopro/camera/control/wired_usb?p=%d",
                               enable ? 1 : 0);
}

int opengopro_http_control_keep_alive(char *buf, size_t n)
{
    return opengopro_http_emit(buf, n, "/gopro/camera/keep_alive");
}
