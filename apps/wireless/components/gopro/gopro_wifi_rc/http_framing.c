/*
 * http_framing.c — see http_framing.h.
 *
 * Pure byte-scanning: no ESP-IDF, no sockets, no logging, so the host-side
 * tests can link it directly (tests/host/test_http_framing.c).
 */
#include "http_framing.h"

/*
 * Is this a byte an HTTP field-name can start with?
 *
 * RFC 9110 §5.1 makes a field name a token, so it begins with an alphanumeric
 * or one of the token punctuation marks.  What matters here is what it can
 * NOT begin with: `{` and `[`, which is how a JSON body announces itself, and
 * the quote that would start one keyed differently.
 */
static int is_field_name_start(unsigned char c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9')) {
        return 1;
    }
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '*': case '+': case '-': case '.': case '^': case '_':
    case '`': case '|': case '~':
        return 1;
    default:
        return 0;
    }
}

int rc_http_body_offset(const char *buf, size_t len)
{
    if (buf == NULL || len == 0u) {
        return -1;
    }

    size_t i          = 0u;
    int    first_line = 1;

    while (i < len) {
        size_t start = i;

        if (!first_line) {
            /*
             * Classify the line from its FIRST BYTE, before looking for its
             * terminator.  The body is usually the last thing in the buffer
             * and usually unterminated, so a walk that insisted on finding a
             * terminator first would run off the end and report "no end of
             * head" for the very response it is here to split.
             */
            if (buf[start] == '\r' || buf[start] == '\n') {
                /* The empty line: a well-formed head ends here.  Consume its
                 * terminator; CRLF counts as one, a lone CR or LF as one. */
                if (buf[start] == '\r' && start + 1u < len &&
                    buf[start + 1u] == '\n') {
                    return (int)(start + 2u);
                }
                return (int)(start + 1u);
            }

            /*
             * A line that cannot be a field name is the first line of the
             * body.  This is the case that recovers a response with no empty
             * line before its body: `{"status":{...` is not a header, because
             * a field name is a token and `{` is not a token character.
             * Decided without needing a terminator, which is the whole point.
             */
            if (buf[start] != ' ' && buf[start] != '\t' &&
                !is_field_name_start((unsigned char)buf[start])) {
                return (int)start;
            }
        }

        /* Find this line's terminator. */
        int has_colon = 0;
        while (i < len && buf[i] != '\r' && buf[i] != '\n') {
            if (buf[i] == ':') {
                has_colon = 1;
            }
            i++;
        }

        if (i >= len) {
            /*
             * The line never ended.  Either the head is longer than what we
             * were given, or this is a body that happens to start with
             * something field-name-shaped and carries no newline.  Both are
             * "don't know", and guessing a body here would hand the caller a
             * header block to parse.
             */
            return -1;
        }

        int is_continuation = (!first_line &&
                               (buf[start] == ' ' || buf[start] == '\t'));

        /* Consume the terminator. */
        if (buf[i] == '\r' && i + 1u < len && buf[i + 1u] == '\n') {
            i += 2u;
        } else {
            i += 1u;
        }

        if (first_line) {
            /*
             * The status line.  Skipped unconditionally: it is the one line of
             * the head that is not a field, so the colon test below would
             * misjudge it ("HTTP/1.0 200 OK" carries none).
             */
            first_line = 0;
            continue;
        }

        /* A line starting with SP or HTAB continues the one before it
         * (RFC 9112 §5.2 obs-fold).  Deprecated, but still head. */
        if (is_continuation) {
            continue;
        }

        /* Field-name-shaped but carrying no colon: not a header either, so
         * the head ended at this line. */
        if (!has_colon) {
            return (int)start;
        }
    }

    return -1;
}
