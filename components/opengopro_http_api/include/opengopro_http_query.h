/*
 * opengopro_http_query.h — Open GoPro HTTP "Query" category path builders.
 *
 * Each builder formats a request path into the caller-provided buffer and
 * returns the number of bytes written (excluding the NUL terminator), or -1 if
 * the buffer is too small.  See opengopro_http_api.h for the component contract.
 */
#ifndef OPENGOPRO_HTTP_QUERY_H
#define OPENGOPRO_HTTP_QUERY_H

#include <stddef.h>

/* Full camera state (settings + status maps). */
int opengopro_http_query_state(char *buf, size_t n);

/* Camera hardware/firmware info (model_number, model_name, ...). */
int opengopro_http_query_info(char *buf, size_t n);

/* Open GoPro API version supported by the camera. */
int opengopro_http_query_version(char *buf, size_t n);

#endif /* OPENGOPRO_HTTP_QUERY_H */
