/*
 * http_framing.h — Where an HTTP response's body starts.
 *
 * Deliberately free of ESP-IDF headers (and of sockets): the implementation
 * is pure byte-scanning, so it compiles for the host-side unit tests
 * (docs/design/camera-manager.md §23.2).  rc_http_get() in command.c is the
 * only caller; everything about the transport stays there.
 *
 * This exists as its own compilation unit because getting it wrong is both
 * easy and silent — see the comment on rc_http_body_offset().
 */
#pragma once

#include <stddef.h>

/*
 * Find the start of the body in `len` bytes of HTTP response at `buf`.
 *
 * Returns the offset of the first body byte, or -1 if `buf` holds no
 * header/body separator at all.  An offset equal to `len` is a legitimate
 * answer: headers terminated with nothing after them, i.e. an empty body.
 *
 * Length-aware rather than strstr()-based, and tolerant of three framings:
 *
 *   CR LF CR LF   what RFC 9112 §2.1 requires
 *   LF LF         bare-LF framing
 *   CR CR         bare-CR framing
 *
 * Both of the loose forms are real.  A Hero 4 Silver (HD4.01.03.00.00) in
 * Smart-Remote mode answers GET /gp/gpControl/status with a status line and
 * headers this project's original CRLF-only strstr() could not find the end
 * of, so a perfectly good ~1.1 kB payload was discarded on every single poll
 * and every Hero 4 reported "telemetry unknown" — with the response logged as
 * "200 OK, 0 bytes", which reads like an empty reply from the camera rather
 * than like a parsing failure on our side.  RFC 9112 §2.2 explicitly asks
 * recipients to accept bare LF as a line terminator, which is the behaviour
 * this restores.
 *
 * Being length-aware matters separately: a truncated or binary body may
 * contain a NUL, and strstr() stops there.
 */
int rc_http_body_offset(const char *buf, size_t len);
