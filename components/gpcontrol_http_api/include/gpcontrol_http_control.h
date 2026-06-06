/*
 * gpcontrol_http_control.h — legacy gpControl "command" path builders.
 *
 * Each builder formats a request path into the caller-provided buffer and
 * returns the number of bytes written (excluding the NUL terminator), or -1 if
 * the buffer is too small or an argument is invalid.  On error the buffer
 * contents are unspecified.  See gpcontrol_http_api.h for the component
 * contract.
 */
#ifndef GPCONTROL_HTTP_CONTROL_H
#define GPCONTROL_HTTP_CONTROL_H

#include <stdbool.h>
#include <stddef.h>

/* Start (start=true) or stop (start=false) the shutter / recording.
 * NOTE (per-model, gated in gopro_model.h by the caller): Hero9 over WiFi
 * accepts start but silently ignores stop. */
int gpcontrol_http_control_shutter(char *buf, size_t n, bool start);

/* Select the primary capture mode (0=video, 1=photo, 2=multishot). */
int gpcontrol_http_control_mode(char *buf, size_t n, int mode);

/* Select a secondary (sub) mode within a primary mode. */
int gpcontrol_http_control_sub_mode(char *buf, size_t n, int mode, int sub_mode);

/* Put the camera to sleep / power off (disables WiFi). */
int gpcontrol_http_control_sleep(char *buf, size_t n);

/* Legacy first-pair "register this controller" handshake.  device_name must be
 * ALREADY percent-encoded by the caller — this builder does no encoding. */
int gpcontrol_http_control_pair_complete(char *buf, size_t n, bool success,
                                         const char *device_name);

#endif /* GPCONTROL_HTTP_CONTROL_H */
