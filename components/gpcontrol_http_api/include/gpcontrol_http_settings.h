/*
 * gpcontrol_http_settings.h — legacy gpControl settings path builders.
 *
 * Each builder formats a request path into the caller-provided buffer and
 * returns the number of bytes written (excluding the NUL terminator), or -1 if
 * the buffer is too small or an argument is invalid.  See gpcontrol_http_api.h
 * for the component contract.
 */
#ifndef GPCONTROL_HTTP_SETTINGS_H
#define GPCONTROL_HTTP_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

/* Set setting <setting_id> to <value>.
 *
 * The path segment differs by camera generation: singular "setting" on
 * Hero4/5/9, plural "settings" on Hero11.  The caller selects via plural_path,
 * feeding it from a gopro_model.h predicate (this component stays
 * model-agnostic).  value may be an option index or a raw value (e.g. bitrate);
 * negative setting_id/value is rejected. */
int gpcontrol_http_settings_set(char *buf, size_t n, bool plural_path,
                                int setting_id, int value);

/* Set the camera clock.  Encodes year%100, month, day, hour, minute, second as
 * %XX hex bytes.  *t is interpreted as LOCAL time — the caller must apply the
 * tz offset before calling.  Returns -1 if t is NULL. */
int gpcontrol_http_settings_date_time(char *buf, size_t n, const struct tm *t);

#endif /* GPCONTROL_HTTP_SETTINGS_H */
