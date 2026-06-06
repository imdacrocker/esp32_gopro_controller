/* settings.c — Open GoPro HTTP "Settings" category path builders. */
#include "opengopro_http_settings.h"
#include "opengopro_http_internal.h"

int opengopro_http_settings_set(char *buf, size_t n, int setting_id, int option_id)
{
    if (setting_id < 0 || option_id < 0) {
        return -1;
    }
    return opengopro_http_emit(buf, n, "/gopro/camera/setting?setting=%d&option=%d",
                               setting_id, option_id);
}

int opengopro_http_settings_date_time(char *buf, size_t n, const struct tm *t)
{
    if (!t) {
        return -1;
    }
    return opengopro_http_emit(
        buf, n,
        "/gopro/camera/set_date_time?date=%04d_%02d_%02d&time=%02d_%02d_%02d",
        t->tm_year + 1900, t->tm_mon + 1, t->tm_mday,
        t->tm_hour, t->tm_min, t->tm_sec);
}
