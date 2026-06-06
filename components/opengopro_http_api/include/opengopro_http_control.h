/*
 * opengopro_http_control.h — Open GoPro HTTP "Control" category path builders.
 *
 * Each builder formats a request path into the caller-provided buffer and
 * returns the number of bytes written (excluding the NUL terminator), or -1 if
 * the buffer is too small or an argument is invalid.  On error the buffer
 * contents are unspecified.  See opengopro_http_api.h for the component
 * contract.
 */
#ifndef OPENGOPRO_HTTP_CONTROL_H
#define OPENGOPRO_HTTP_CONTROL_H

#include <stdbool.h>
#include <stddef.h>

/* Start (start=true) or stop (start=false) the shutter / recording. */
int opengopro_http_control_shutter(char *buf, size_t n, bool start);

/* Enable (enable=true) or release wired-USB control of the camera. */
int opengopro_http_control_wired_usb(char *buf, size_t n, bool enable);

/* Keep the control session alive. */
int opengopro_http_control_keep_alive(char *buf, size_t n);

#endif /* OPENGOPRO_HTTP_CONTROL_H */
