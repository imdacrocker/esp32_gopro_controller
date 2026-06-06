/* settings.c — legacy gpControl settings path builders. */
#include "gpcontrol_http_settings.h"
#include "gpcontrol_http_internal.h"

int gpcontrol_http_settings_set(char *buf, size_t n, bool plural_path,
                                int setting_id, int value)
{
    if (setting_id < 0 || value < 0) {
        return -1;
    }
    return gpcontrol_http_emit(buf, n, "/gp/gpControl/%s/%d/%d",
                               plural_path ? "settings" : "setting",
                               setting_id, value);
}

int gpcontrol_http_settings_date_time(char *buf, size_t n, const struct tm *t)
{
    if (!t) {
        return -1;
    }
    /* %%%02x emits a literal '%' followed by two lowercase hex digits.  Order:
     * year%100, month, day, hour, minute, second (all local time). */
    return gpcontrol_http_emit(
        buf, n,
        "/gp/gpControl/command/setup/date_time?p=%%%02x%%%02x%%%02x%%%02x%%%02x%%%02x",
        (t->tm_year + 1900) % 100, t->tm_mon + 1, t->tm_mday,
        t->tm_hour, t->tm_min, t->tm_sec);
}
