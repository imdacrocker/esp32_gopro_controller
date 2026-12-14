/*
 * http_framing.h — Where an HTTP response's body starts.
 *
 * Deliberately free of ESP-IDF headers (and of sockets): the implementation
 * is pure byte-scanning, so it compiles for the host-side unit tests
 * (docs/design/camera-manager.md §23.2).  rc_http_get() in command.c is the
 * only caller; everything about the transport stays there.
 *
 * This exists as its own compilation unit because getting it wrong is both
 * easy and silent, which a Hero 4 demonstrated twice — see below.
 */
#pragma once

#include <stddef.h>

/*
 * Find the start of the body in `len` bytes of HTTP response at `buf`.
 *
 * Returns the offset of the first body byte, or -1 if no end of head can be
 * found in the bytes given.  An offset equal to `len` is a legitimate answer:
 * headers terminated with nothing after them, i.e. an empty body.
 *
 * WALKS THE HEAD AS LINES rather than hunting for a byte pattern.  The first
 * line is the status line and is skipped; after that a line is a header if it
 * starts with a field-name character and carries a colon, and the head ends at
 * the first line that is either empty or not a header.  Lines may be
 * terminated by CRLF, by a lone LF or by a lone CR, in any mixture.
 *
 * WHY, because the obvious implementation is a one-liner and was wrong twice
 * against the same camera:
 *
 *   1. `strstr(buf, "\r\n\r\n")` — a Hero 4 Silver (HD4.01.03.00.00) answering
 *      GET /gp/gpControl/status returns ~1122 bytes in which that pattern does
 *      not occur, so the entire payload was discarded on every poll and every
 *      Hero 4 reported "telemetry unknown".  The status line still parsed, so
 *      the reply was logged as "200 OK, 0 bytes" — which reads like a camera
 *      with nothing to say rather than a parsing failure on our side.
 *
 *   2. Accepting `\n\n` and `\r\r` as well.  A reasonable guess, and still
 *      wrong: the camera's captured head is `HTTP/1.0 200 OK\r\nConnection:
 *      close\r\nDate: Mon, 1...`, which is CRLF throughout.  It simply never
 *      sends the empty line that should end the head, so there is no
 *      separator of any spelling to find.
 *
 * Walking lines answers both, and does not depend on settling which bytes the
 * camera uses to end a line — a question two captures failed to settle and
 * this function no longer has to ask.  A head whose body follows the last
 * header directly is recovered because `{"status":{...` cannot be a header: a
 * field name is a token (RFC 9110 §5.1) and `{` is not a token character.
 *
 * Being length-aware matters separately: a truncated or binary body may
 * contain a NUL, and anything built on strstr() stops there.
 */
int rc_http_body_offset(const char *buf, size_t len);
