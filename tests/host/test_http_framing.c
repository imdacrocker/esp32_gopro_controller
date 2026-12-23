/*
 * test_http_framing.c — rc_http_body_offset(), the HTTP head/body split.
 *
 * This file exists because the obvious one-line implementations shipped and
 * were wrong twice against the same Hero 4: first `strstr("\r\n\r\n")`, then
 * the same with `\n\n` and `\r\r` accepted too. The camera's head is CRLF
 * throughout and simply has no empty line before the body, so no separator of
 * any spelling is there to find. The cases below pin the line-walking model
 * that answers both, and the real captured shape is test_hero4_* .
 */
#include <string.h>
#include "unity.h"
#include "http_framing.h"

void setUp(void) {}
void tearDown(void) {}

static int off(const char *s)
{
    return rc_http_body_offset(s, strlen(s));
}

/* ---- The captured Hero 4 responses -------------------------------------- */

/*
 * The real thing: CRLF line endings, and the body following the last header
 * with NO empty line between them. Recovered because `{` cannot begin a field
 * name, so that line is not a header and the head has ended.
 */
static void test_hero4_no_empty_line_before_body(void)
{
    const char *r = "HTTP/1.0 200 OK\r\n"
                    "Connection: close\r\n"
                    "Date: Mon, 14 Dec 2026 18:48:34 GMT\r\n"
                    "Server: GoPro Webserver/1.0\r\n"
                    "Content-Type: application/json\r\n"
                    "{\"status\":{\"1\":1,\"2\":3},\"settings\":{}}";
    TEST_ASSERT_EQUAL_STRING("{\"status\":{\"1\":1,\"2\":3},\"settings\":{}}",
                             r + off(r));
}

/* The same shape with the empty line present, which must still work. */
static void test_hero4_with_empty_line_before_body(void)
{
    const char *r = "HTTP/1.0 200 OK\r\n"
                    "Connection: close\r\n"
                    "Content-Type: application/json\r\n"
                    "\r\n"
                    "{\"status\":{\"1\":1}}";
    TEST_ASSERT_EQUAL_STRING("{\"status\":{\"1\":1}}", r + off(r));
}

/* A JSON array body announces itself the same way. */
static void test_array_body_without_empty_line(void)
{
    const char *r = "HTTP/1.0 200 OK\r\nX: 1\r\n[1,2,3]";
    TEST_ASSERT_EQUAL_STRING("[1,2,3]", r + off(r));
}

/*
 * A body whose first line carries a colon must NOT be mistaken for a header.
 * `{"status":` contains one, so the colon test alone is not enough and the
 * field-name-start test is what carries this case.
 */
static void test_body_containing_a_colon_is_not_a_header(void)
{
    const char *r = "HTTP/1.0 200 OK\r\nX: 1\r\n{\"a\":1}\r\n";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}\r\n", r + off(r));
}

/* A header-shaped line with no colon ends the head too. */
static void test_header_line_without_colon_ends_the_head(void)
{
    const char *r = "HTTP/1.0 200 OK\r\nX: 1\r\nplain text body\r\n";
    TEST_ASSERT_EQUAL_STRING("plain text body\r\n", r + off(r));
}

/* ---- Line terminators: CRLF, bare LF, bare CR, mixed -------------------- */

static void test_crlf_framing(void)
{
    const char *r = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"a\":1}";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + off(r));
}

static void test_lf_only_framing(void)
{
    const char *r = "HTTP/1.1 200 OK\nContent-Type: application/json\n\n{\"a\":1}";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + off(r));
}

static void test_cr_only_framing(void)
{
    const char *r = "HTTP/1.0 200 OK\rContent-Length: 7\r\r{\"a\":1}";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + off(r));
}

static void test_crlf_headers_terminated_by_lf_lf(void)
{
    const char *r = "HTTP/1.1 200 OK\r\nX: 1\n\n{\"a\":1}";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + off(r));
}

/*
 * LF CR LF: the terminator that defeated the second implementation as surely
 * as a missing empty line would have. Walking lines does not care.
 */
static void test_lf_cr_lf_terminator(void)
{
    const char *r = "HTTP/1.1 200 OK\nX: 1\n\r\n{\"a\":1}";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + off(r));
}

static void test_lf_headers_no_empty_line(void)
{
    const char *r = "HTTP/1.0 200 OK\nX: 1\n{\"a\":1}";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + off(r));
}

/* ---- The status line is never judged as a header ------------------------ */

/*
 * "HTTP/1.0 200 OK" carries no colon, so every header test would reject it
 * and report the head as ending at byte 0. It is skipped unconditionally.
 */
static void test_status_line_is_skipped_despite_no_colon(void)
{
    const char *r = "HTTP/1.0 200 OK\r\nX: 1\r\n\r\nBODY";
    TEST_ASSERT_EQUAL_STRING("BODY", r + off(r));
    TEST_ASSERT_TRUE(off(r) > 0);
}

/* ---- obs-fold continuation lines are still head -------------------------- */

static void test_obs_fold_continuation_is_not_body(void)
{
    const char *r = "HTTP/1.1 200 OK\r\nX: one\r\n  two\r\n\r\nBODY";
    TEST_ASSERT_EQUAL_STRING("BODY", r + off(r));
}

static void test_obs_fold_with_tab(void)
{
    const char *r = "HTTP/1.1 200 OK\r\nX: one\r\n\ttwo\r\n\r\nBODY";
    TEST_ASSERT_EQUAL_STRING("BODY", r + off(r));
}

/* ---- The head ends at the FIRST line that is not a header ---------------- */

static void test_blank_line_in_body_does_not_move_the_split(void)
{
    const char *r = "HTTP/1.1 200 OK\r\n\r\nline1\r\n\r\nline2";
    TEST_ASSERT_EQUAL_STRING("line1\r\n\r\nline2", r + off(r));
}

/* ---- Empty bodies are a legitimate answer, not an error ------------------ */

static void test_headers_only_crlf_gives_offset_at_end(void)
{
    const char *r = "HTTP/1.1 204 No Content\r\nX: 1\r\n\r\n";
    TEST_ASSERT_EQUAL_INT((int)strlen(r), off(r));
    TEST_ASSERT_EQUAL_STRING("", r + off(r));
}

static void test_headers_only_lf_gives_offset_at_end(void)
{
    const char *r = "HTTP/1.1 204 No Content\nX: 1\n\n";
    TEST_ASSERT_EQUAL_INT((int)strlen(r), off(r));
}

/* ---- No end of head in view --------------------------------------------- */

/*
 * Every line is a well-formed header and the bytes run out: there may be more
 * head coming, so the answer is "don't know", not "empty body".
 */
static void test_all_headers_and_no_more_bytes(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("HTTP/1.1 200 OK\r\nX: 1\r\n"));
}

static void test_status_line_only(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("HTTP/1.1 200 OK\r\n"));
}

/* An unterminated final line is not a line yet. */
static void test_unterminated_line_after_status(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("A\r\nB"));
}

static void test_status_line_without_terminator(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("HTTP/1.1 200 OK"));
}

/* ---- Length-awareness, not NUL-awareness -------------------------------- */

/*
 * A NUL inside a header value does not stop the walk. Anything built on
 * strstr() would stop there and lose a body that is present — the same class
 * of silent failure as the two bugs this file documents, by a third route.
 */
static void test_walk_continues_past_embedded_nul(void)
{
    const char buf[] = "HTTP/1.1 200 OK\r\nX: \0zero\r\n\r\nBODY";
    size_t     len   = sizeof(buf) - 1u;   /* keep the NUL, drop the terminator */
    int        o     = rc_http_body_offset(buf, len);

    TEST_ASSERT_TRUE(o > 0);
    TEST_ASSERT_EQUAL_INT(0, memcmp(buf + o, "BODY", 4));
}

/* `len` bounds the walk: bytes past it are not consulted. */
static void test_len_bounds_the_walk(void)
{
    const char *r = "HTTP/1.1 200 OK\r\nX: 1\r\n\r\nBODY";
    /* Cut inside the second header: no end of head in the bytes given. */
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset(r, 20));
}

/*
 * A lone CR is a complete line terminator, so an empty line ended by one ends
 * the head even with nothing after it — the body is simply empty.
 */
static void test_empty_line_ended_by_lone_cr(void)
{
    TEST_ASSERT_EQUAL_INT(4, rc_http_body_offset("A\r\n\r\nB", 4));
}

static void test_empty_line_ended_by_crlf_exactly_at_len(void)
{
    TEST_ASSERT_EQUAL_INT(5, rc_http_body_offset("A\r\n\r\nB", 5));
}

/* ---- Degenerate inputs --------------------------------------------------- */

static void test_null_buffer(void)
{
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset(NULL, 10));
}

static void test_zero_length(void)
{
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset("", 0));
}

static void test_single_terminator_is_only_the_status_line(void)
{
    /* One empty line, consumed as the status line: nothing else in view. */
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset("\n", 1));
}

static void test_two_empty_lines(void)
{
    /* First is the status line, second ends the head: empty body. */
    TEST_ASSERT_EQUAL_INT(2, rc_http_body_offset("\n\n", 2));
    TEST_ASSERT_EQUAL_INT(4, rc_http_body_offset("\r\n\r\n", 4));
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_hero4_no_empty_line_before_body);
    RUN_TEST(test_hero4_with_empty_line_before_body);
    RUN_TEST(test_array_body_without_empty_line);
    RUN_TEST(test_body_containing_a_colon_is_not_a_header);
    RUN_TEST(test_header_line_without_colon_ends_the_head);

    RUN_TEST(test_crlf_framing);
    RUN_TEST(test_lf_only_framing);
    RUN_TEST(test_cr_only_framing);
    RUN_TEST(test_crlf_headers_terminated_by_lf_lf);
    RUN_TEST(test_lf_cr_lf_terminator);
    RUN_TEST(test_lf_headers_no_empty_line);

    RUN_TEST(test_status_line_is_skipped_despite_no_colon);

    RUN_TEST(test_obs_fold_continuation_is_not_body);
    RUN_TEST(test_obs_fold_with_tab);

    RUN_TEST(test_blank_line_in_body_does_not_move_the_split);

    RUN_TEST(test_headers_only_crlf_gives_offset_at_end);
    RUN_TEST(test_headers_only_lf_gives_offset_at_end);

    RUN_TEST(test_all_headers_and_no_more_bytes);
    RUN_TEST(test_status_line_only);
    RUN_TEST(test_unterminated_line_after_status);
    RUN_TEST(test_status_line_without_terminator);

    RUN_TEST(test_walk_continues_past_embedded_nul);
    RUN_TEST(test_len_bounds_the_walk);
    RUN_TEST(test_empty_line_ended_by_lone_cr);
    RUN_TEST(test_empty_line_ended_by_crlf_exactly_at_len);

    RUN_TEST(test_null_buffer);
    RUN_TEST(test_zero_length);
    RUN_TEST(test_single_terminator_is_only_the_status_line);
    RUN_TEST(test_two_empty_lines);

    return UNITY_END();
}
