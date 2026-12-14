/*
 * http_framing.c — see http_framing.h.
 *
 * Pure byte-scanning: no ESP-IDF, no sockets, no logging, so the host-side
 * tests can link it directly (tests/host/test_http_framing.c).
 */
#include "http_framing.h"

int rc_http_body_offset(const char *buf, size_t len)
{
    if (buf == NULL || len < 2u) {
        return -1;
    }

    /*
     * Scan left to right and take the first separator of any accepted
     * framing.  The four-byte form is tested first at each position, but the
     * three forms cannot collide anyway: in "\r\n\r\n" the byte after the
     * leading CR is LF, so the CR CR test fails there, and the byte after
     * that LF is CR, so the LF LF test fails too.  The first position that
     * matches anything is therefore the real end of the headers.
     */
    for (size_t i = 0; i + 1u < len; i++) {
        if (buf[i] == '\r' && i + 3u < len &&
            buf[i + 1u] == '\n' && buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
            return (int)(i + 4u);
        }
        if (buf[i] == '\n' && buf[i + 1u] == '\n') {
            return (int)(i + 2u);
        }
        if (buf[i] == '\r' && buf[i + 1u] == '\r') {
            return (int)(i + 2u);
        }
    }

    return -1;
}
