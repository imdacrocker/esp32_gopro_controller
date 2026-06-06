/*
 * opengopro_http_settings.h — Open GoPro HTTP "Settings" category path builders.
 *
 * Each builder formats a request path into the caller-provided buffer and
 * returns the number of bytes written (excluding the NUL terminator), or -1 if
 * the buffer is too small or an argument is invalid.  See opengopro_http_api.h
 * for the component contract.
 */
#ifndef OPENGOPRO_HTTP_SETTINGS_H
#define OPENGOPRO_HTTP_SETTINGS_H

#include <stddef.h>
#include <time.h>

/* Generic setting change: setting=<setting_id>&option=<option_id>.
 * Both IDs must be >= 0. */
int opengopro_http_settings_set(char *buf, size_t n, int setting_id, int option_id);

/* Set the camera's date/time from a broken-down local time.  Only the
 * year/month/day and hour/min/sec fields of *t are used; t must be non-NULL. */
int opengopro_http_settings_date_time(char *buf, size_t n, const struct tm *t);

#endif /* OPENGOPRO_HTTP_SETTINGS_H */
