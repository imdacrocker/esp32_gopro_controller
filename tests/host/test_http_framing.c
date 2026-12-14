/*
 * test_http_framing.c — rc_http_body_offset(), the HTTP header/body split.
 *
 * This exists because the strict CRLF-only version of this logic shipped, and
 * a Hero 4 Silver then answered every telemetry poll with ~1.1 kB that was
 * silently discarded.  The camera was fine; the split was not.  Every framing
 * below is cheap to assert and would have caught it before a user did.
 */
#include <string.h>
#include "unity.h"
#include "http_framing.h"

void setUp(void) {}
void tearDown(void) {}

/* Helper: offset for a NUL-terminated literal. */
static int off(const char *s)
{
    return rc_http_body_offset(s, strlen(s));
}

/* ---- The three accepted framings ---------------------------------------- */

static void test_crlf_framing(void)
{
    const char *r = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"a\":1}";
    int o = off(r);
    TEST_ASSERT_EQUAL_INT((int)(strlen(r) - strlen("{\"a\":1}")), o);
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + o);
}

/* The regression: bare-LF headers, which is what cost a Hero 4 its telemetry. */
static void test_lf_only_framing(void)
{
    const char *r = "HTTP/1.1 200 OK\nContent-Type: application/json\n\n{\"a\":1}";
    int o = off(r);
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + o);
}

static void test_cr_only_framing(void)
{
    const char *r = "HTTP/1.0 200 OK\rContent-Length: 7\r\r{\"a\":1}";
    int o = off(r);
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + o);
}

/*
 * Mixed framing: CRLF between headers, bare LF to end them.  Worth pinning
 * because it is the shape a half-conforming server produces, and because the
 * scan must not be fooled by the CR immediately before the terminating LF LF.
 */
static void test_crlf_headers_terminated_by_lf_lf(void)
{
    const char *r = "HTTP/1.1 200 OK\r\nX: 1\n\n{\"a\":1}";
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", r + off(r));
}

/* ---- The split is taken at the FIRST separator --------------------------- */

static void test_first_separator_wins(void)
{
    /* A body containing a blank line of its own must not move the split. */
    const char *r = "HTTP/1.1 200 OK\r\n\r\nline1\r\n\r\nline2";
    TEST_ASSERT_EQUAL_STRING("line1\r\n\r\nline2", r + off(r));
}

static void test_crlf_preferred_over_trailing_bytes(void)
{
    /* "\r\n\r\n" must consume all four bytes, not stop two in. */
    const char *r = "H: v\r\n\r\nBODY";
    TEST_ASSERT_EQUAL_STRING("BODY", r + off(r));
}

/* ---- Empty bodies are a legitimate answer, not an error ------------------ */

static void test_headers_only_crlf_gives_offset_at_end(void)
{
    const char *r = "HTTP/1.1 204 No Content\r\nX: 1\r\n\r\n";
    int o = off(r);
    TEST_ASSERT_EQUAL_INT((int)strlen(r), o);
    TEST_ASSERT_EQUAL_STRING("", r + o);
}

static void test_headers_only_lf_gives_offset_at_end(void)
{
    const char *r = "HTTP/1.1 204 No Content\nX: 1\n\n";
    TEST_ASSERT_EQUAL_INT((int)strlen(r), off(r));
}

/* ---- No separator at all ------------------------------------------------- */

static void test_no_separator_returns_negative(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("HTTP/1.1 200 OK\r\nX: 1\r\n"));
}

static void test_single_crlf_is_not_a_separator(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("HTTP/1.1 200 OK\r\n"));
}

static void test_lone_lf_is_not_a_separator(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("A\nB\nC"));
}

/* A CR and an LF that are adjacent but not a pair of pairs. */
static void test_crlf_then_single_char_is_not_a_separator(void)
{
    TEST_ASSERT_EQUAL_INT(-1, off("A\r\nB"));
}

/* ---- Length-awareness, not NUL-awareness -------------------------------- */

/*
 * The separator is found past an embedded NUL.  strstr() would stop at the
 * NUL and report no separator at all, discarding a body that is present —
 * the same failure mode as the CRLF-only bug, reachable with a truncated or
 * binary payload rather than with odd framing.
 */
static void test_scan_continues_past_embedded_nul(void)
{
    const char buf[] = "HTTP/1.1 200 OK\r\nX: \0zero\r\n\r\nBODY";
    size_t     len   = sizeof(buf) - 1u;   /* keep the NUL, drop the terminator */
    int        o     = rc_http_body_offset(buf, len);

    TEST_ASSERT_TRUE(o > 0);
    TEST_ASSERT_EQUAL_INT(0, memcmp(buf + o, "BODY", 4));
}

/* A separator that runs off the end of `len` is not a separator. */
static void test_separator_truncated_by_len(void)
{
    const char *r = "A\r\n\r\nB";
    /* Only "A\r\n\r" is in view: three of the four bytes. */
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset(r, 4));
}

/*
 * ...but the same four bytes fully in view do split, which is what makes the
 * case above a bounds check rather than an accident.
 */
static void test_separator_exactly_at_len(void)
{
    const char *r = "A\r\n\r\nB";
    TEST_ASSERT_EQUAL_INT(5, rc_http_body_offset(r, 5));
}

/* ---- Degenerate inputs --------------------------------------------------- */

static void test_null_buffer(void)
{
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset(NULL, 10));
}

static void test_zero_and_one_byte(void)
{
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset("", 0));
    TEST_ASSERT_EQUAL_INT(-1, rc_http_body_offset("\n", 1));
}

/* A response that is nothing but a separator yields an empty body at 2. */
static void test_separator_only(void)
{
    TEST_ASSERT_EQUAL_INT(2, rc_http_body_offset("\n\n", 2));
    TEST_ASSERT_EQUAL_INT(4, rc_http_body_offset("\r\n\r\n", 4));
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_crlf_framing);
    RUN_TEST(test_lf_only_framing);
    RUN_TEST(test_cr_only_framing);
    RUN_TEST(test_crlf_headers_terminated_by_lf_lf);

    RUN_TEST(test_first_separator_wins);
    RUN_TEST(test_crlf_preferred_over_trailing_bytes);

    RUN_TEST(test_headers_only_crlf_gives_offset_at_end);
    RUN_TEST(test_headers_only_lf_gives_offset_at_end);

    RUN_TEST(test_no_separator_returns_negative);
    RUN_TEST(test_single_crlf_is_not_a_separator);
    RUN_TEST(test_lone_lf_is_not_a_separator);
    RUN_TEST(test_crlf_then_single_char_is_not_a_separator);

    RUN_TEST(test_scan_continues_past_embedded_nul);
    RUN_TEST(test_separator_truncated_by_len);
    RUN_TEST(test_separator_exactly_at_len);

    RUN_TEST(test_null_buffer);
    RUN_TEST(test_zero_and_one_byte);
    RUN_TEST(test_separator_only);

    return UNITY_END();
}
