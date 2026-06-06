/*
 * gpcontrol_http_query.h — legacy gpControl read-only / info path builders.
 *
 * Each builder formats a request path into the caller-provided buffer and
 * returns the number of bytes written (excluding the NUL terminator), or -1 if
 * the buffer is too small.  These are static legacy probe paths; drivers own
 * the JSON parsing of the responses.  See gpcontrol_http_api.h for the
 * component contract.
 */
#ifndef GPCONTROL_HTTP_QUERY_H
#define GPCONTROL_HTTP_QUERY_H

#include <stddef.h>

/* gpControl root — full info + status + settings JSON. */
int gpcontrol_http_query_root(char *buf, size_t n);

/* Static hardware/firmware info. */
int gpcontrol_http_query_info(char *buf, size_t n);

/* Live status + settings map. */
int gpcontrol_http_query_status(char *buf, size_t n);

/* SD-card media listing. */
int gpcontrol_http_query_media_list(char *buf, size_t n);

#endif /* GPCONTROL_HTTP_QUERY_H */
