/*
 * Host-side unit tests for gatt_write_queue (ATT write ordering policy).
 *
 * What these protect: shutter latency.  An ATT bearer carries one outstanding
 * request at a time, so writes to a camera are serialized.  This queue decides
 * who goes first, and the device's whole purpose is to start recording the
 * instant RaceCapture reports it is logging — a command must never end up
 * behind a keepalive or a status poll.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "unity.h"
#include "gatt_write_queue.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- helpers ------------------------------------------------------------- */

static gatt_wq_entry_t *mk(uint16_t attr, gatt_wq_prio_t prio)
{
    gatt_wq_entry_t *e = calloc(1, sizeof(*e) + 4);
    TEST_ASSERT_NOT_NULL(e);
    e->attr_handle = attr;
    e->len         = 4;
    e->prio        = prio;
    return e;
}

static gatt_wq_entry_t *cmd(uint16_t attr)  { return mk(attr, GATT_WQ_PRIO_COMMAND); }
static gatt_wq_entry_t *per(uint16_t attr)  { return mk(attr, GATT_WQ_PRIO_PERIODIC); }

/* Push and free whatever the queue handed back, returning how many it dropped. */
static int push(gatt_wq_t *q, gatt_wq_entry_t *e)
{
    gatt_wq_entry_t *dropped = NULL;
    gatt_wq_push(q, e, &dropped);
    int n = 0;
    while (dropped) {
        gatt_wq_entry_t *next = dropped->next;
        TEST_ASSERT_NOT_EQUAL(GATT_WQ_DROP_NONE, dropped->drop_reason);
        free(dropped);
        n++;
        dropped = next;
    }
    return n;
}

/* Pop one and report its attr handle; -1 when the queue is empty. */
static int pop_attr(gatt_wq_t *q)
{
    gatt_wq_entry_t *e = gatt_wq_pop(q);
    if (!e) return -1;
    int attr = e->attr_handle;
    free(e);
    return attr;
}

static void drain(gatt_wq_t *q)
{
    gatt_wq_entry_t *e = gatt_wq_flush(q);
    while (e) { gatt_wq_entry_t *n = e->next; free(e); e = n; }
}

/* ---- tests --------------------------------------------------------------- */

void test_empty_queue_pops_nothing(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    TEST_ASSERT_EQUAL_INT(0, gatt_wq_depth(&q));
    TEST_ASSERT_NULL(gatt_wq_pop(&q));
}

void test_periodic_writes_are_fifo(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, per(1));
    push(&q, per(2));
    push(&q, per(3));
    TEST_ASSERT_EQUAL_INT(3, gatt_wq_depth(&q));
    TEST_ASSERT_EQUAL_INT(1, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(2, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(3, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(-1, pop_attr(&q));
}

/* The central guarantee: a shutter never waits behind housekeeping. */
void test_command_goes_before_queued_periodic(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, per(10));
    push(&q, per(11));
    int dropped = push(&q, cmd(99));

    /* Both periodics were superseded, so only the command remains. */
    TEST_ASSERT_EQUAL_INT(2, dropped);
    TEST_ASSERT_EQUAL_INT(1, gatt_wq_depth(&q));
    TEST_ASSERT_EQUAL_INT(99, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(-1, pop_attr(&q));
    drain(&q);
}

void test_superseded_periodic_reports_its_reason(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, per(10));

    gatt_wq_entry_t *dropped = NULL;
    gatt_wq_push(&q, cmd(99), &dropped);
    TEST_ASSERT_NOT_NULL(dropped);
    TEST_ASSERT_EQUAL_INT(GATT_WQ_DROP_SUPERSEDED, dropped->drop_reason);
    TEST_ASSERT_EQUAL_INT(10, dropped->attr_handle);
    TEST_ASSERT_NULL(dropped->next);
    free(dropped);
    drain(&q);
}

void test_commands_are_newest_first(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, cmd(1));
    push(&q, cmd(2));
    push(&q, cmd(3));
    /* The newest intent is the live one, so it leads. */
    TEST_ASSERT_EQUAL_INT(3, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(2, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(1, pop_attr(&q));
}

void test_command_never_drops_another_command(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, cmd(1));
    int dropped = push(&q, cmd(2));
    TEST_ASSERT_EQUAL_INT(0, dropped);
    TEST_ASSERT_EQUAL_INT(2, gatt_wq_depth(&q));
    drain(&q);
}

void test_periodic_queued_after_command_waits_its_turn(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, cmd(99));
    push(&q, per(10));
    TEST_ASSERT_EQUAL_INT(99, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(10, pop_attr(&q));
}

void test_overflow_sheds_from_the_tail(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    int dropped = 0;
    for (int i = 0; i < GATT_WQ_DEPTH; i++) {
        dropped += push(&q, per((uint16_t)(100 + i)));
    }
    TEST_ASSERT_EQUAL_INT(0, dropped);
    TEST_ASSERT_EQUAL_INT(GATT_WQ_DEPTH, gatt_wq_depth(&q));

    /* One past capacity: the oldest (tail) goes, depth holds. */
    dropped = push(&q, per(200));
    TEST_ASSERT_EQUAL_INT(1, dropped);
    TEST_ASSERT_EQUAL_INT(GATT_WQ_DEPTH, gatt_wq_depth(&q));

    /* The entry that left is the one that had waited longest. */
    TEST_ASSERT_EQUAL_INT(100, pop_attr(&q));
    drain(&q);
}

void test_overflow_reports_its_reason(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    for (int i = 0; i < GATT_WQ_DEPTH; i++) {
        push(&q, per((uint16_t)(100 + i)));
    }
    gatt_wq_entry_t *dropped = NULL;
    gatt_wq_push(&q, per(200), &dropped);
    TEST_ASSERT_NOT_NULL(dropped);
    TEST_ASSERT_EQUAL_INT(GATT_WQ_DROP_OVERFLOW, dropped->drop_reason);
    free(dropped);
    drain(&q);
}

/* A full queue must still not be able to delay a command. */
void test_command_still_leads_a_full_queue(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    for (int i = 0; i < GATT_WQ_DEPTH; i++) {
        push(&q, per((uint16_t)(100 + i)));
    }
    int dropped = push(&q, cmd(99));
    TEST_ASSERT_EQUAL_INT(GATT_WQ_DEPTH, dropped);   /* every periodic superseded */
    TEST_ASSERT_EQUAL_INT(1, gatt_wq_depth(&q));
    TEST_ASSERT_EQUAL_INT(99, pop_attr(&q));
}

void test_flush_returns_everything_and_empties(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, cmd(1));
    push(&q, per(2));
    push(&q, per(3));

    gatt_wq_entry_t *e = gatt_wq_flush(&q);
    int n = 0;
    while (e) {
        TEST_ASSERT_EQUAL_INT(GATT_WQ_DROP_FLUSHED, e->drop_reason);
        gatt_wq_entry_t *next = e->next;
        free(e);
        n++;
        e = next;
    }
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_INT(0, gatt_wq_depth(&q));
    TEST_ASSERT_NULL(gatt_wq_pop(&q));
}

void test_flush_of_empty_queue_is_safe(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    TEST_ASSERT_NULL(gatt_wq_flush(&q));
    TEST_ASSERT_EQUAL_INT(0, gatt_wq_depth(&q));
}

/* Depth and the tail pointer must stay consistent across mixed traffic —
 * a stale tail would silently append to a detached list. */
void test_depth_and_tail_survive_mixed_traffic(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    push(&q, per(1));
    push(&q, cmd(2));      /* drops per(1) */
    push(&q, per(3));      /* appends after cmd(2) */
    push(&q, cmd(4));      /* drops per(3), leads */
    TEST_ASSERT_EQUAL_INT(2, gatt_wq_depth(&q));
    TEST_ASSERT_EQUAL_INT(4, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(2, pop_attr(&q));
    TEST_ASSERT_EQUAL_INT(0, gatt_wq_depth(&q));

    /* Tail was reset by the final pop; appending again must work. */
    push(&q, per(5));
    TEST_ASSERT_EQUAL_INT(1, gatt_wq_depth(&q));
    TEST_ASSERT_EQUAL_INT(5, pop_attr(&q));
}

void test_payload_is_carried_intact(void)
{
    gatt_wq_t q; gatt_wq_init(&q);
    gatt_wq_entry_t *e = cmd(7);
    memcpy(e->data, "\x03\x01\x01\x01", 4);
    push(&q, e);

    gatt_wq_entry_t *out = gatt_wq_pop(&q);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_EQUAL_INT(4, out->len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY("\x03\x01\x01\x01", out->data, 4);
    free(out);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_empty_queue_pops_nothing);
    RUN_TEST(test_periodic_writes_are_fifo);
    RUN_TEST(test_command_goes_before_queued_periodic);
    RUN_TEST(test_superseded_periodic_reports_its_reason);
    RUN_TEST(test_commands_are_newest_first);
    RUN_TEST(test_command_never_drops_another_command);
    RUN_TEST(test_periodic_queued_after_command_waits_its_turn);
    RUN_TEST(test_overflow_sheds_from_the_tail);
    RUN_TEST(test_overflow_reports_its_reason);
    RUN_TEST(test_command_still_leads_a_full_queue);
    RUN_TEST(test_flush_returns_everything_and_empties);
    RUN_TEST(test_flush_of_empty_queue_is_safe);
    RUN_TEST(test_depth_and_tail_survive_mixed_traffic);
    RUN_TEST(test_payload_is_carried_intact);
    return UNITY_END();
}
