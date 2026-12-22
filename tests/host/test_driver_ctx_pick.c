/*
 * test_driver_ctx_pick.c — Unity tests for driver_ctx_pick.
 *
 * Models the two tables that have to stay in step: camera_manager's slots,
 * which are compacted on removal and permuted on reorder, and a driver's
 * contexts, which never move.  Each slot remembers the context cam_core was
 * given when the camera was added; the bug was that a later lookup by slot
 * number returned a different one.
 */
#include <string.h>

#include "unity.h"
#include "camera_types.h"
#include "driver_ctx_pick.h"

typedef struct {
    uint8_t mac[6];
    int     ctx;        /* what cam_core holds as driver_ctx */
} slot_t;

static slot_t  s_slots[CAMERA_MAX_SLOTS];
static int     s_slot_count;
static uint8_t s_ctx_mac[CAMERA_MAX_SLOTS][6];
static bool    s_ctx_linked[CAMERA_MAX_SLOTS];

void setUp(void)
{
    memset(s_slots, 0, sizeof(s_slots));
    memset(s_ctx_mac, 0, sizeof(s_ctx_mac));
    memset(s_ctx_linked, 0, sizeof(s_ctx_linked));
    s_slot_count = 0;
}
void tearDown(void) {}

/* Cameras are named by a single letter; the MAC is derived from it. */
static const uint8_t *mac_of(char cam)
{
    static uint8_t mac[6];
    memset(mac, cam, sizeof(mac));
    return mac;
}

static int slot_of(const uint8_t mac[6])
{
    for (int i = 0; i < s_slot_count; i++) {
        if (memcmp(s_slots[i].mac, mac, 6) == 0) return i;
    }
    return -1;
}

/* What a driver does when a camera connects: find that camera's context. */
static int lookup(char cam)
{
    driver_ctx_owner_t owners[CAMERA_MAX_SLOTS];
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        memcpy(owners[i].mac, s_ctx_mac[i], 6);
        owners[i].in_use = s_ctx_linked[i] || slot_of(s_ctx_mac[i]) >= 0;
    }
    return driver_ctx_pick(owners, CAMERA_MAX_SLOTS, mac_of(cam));
}

/* camera_manager_register_new, then the driver's ctx_create. */
static int add(char cam)
{
    int slot = s_slot_count++;
    memcpy(s_slots[slot].mac, mac_of(cam), 6);
    int ctx = lookup(cam);
    if (ctx >= 0) memcpy(s_ctx_mac[ctx], mac_of(cam), 6);
    s_slots[slot].ctx = ctx;
    return ctx;
}

/* camera_manager_remove_slot: higher slots shift down by one. */
static void remove_cam(char cam)
{
    for (int i = slot_of(mac_of(cam)); i < s_slot_count - 1; i++) {
        s_slots[i] = s_slots[i + 1];
    }
    s_slot_count--;
}

/* camera_manager_reorder_slots: slot i takes what was at order[i]. */
static void reorder(const int *order)
{
    slot_t tmp[CAMERA_MAX_SLOTS];
    for (int i = 0; i < s_slot_count; i++) tmp[i] = s_slots[order[i]];
    memcpy(s_slots, tmp, sizeof(slot_t) * s_slot_count);
}

/* Every camera must still be found at the context cam_core holds for it, and
 * no two cameras may hold the same one. */
static void assert_consistent(void)
{
    bool taken[CAMERA_MAX_SLOTS] = { false };
    for (int i = 0; i < s_slot_count; i++) {
        TEST_ASSERT_TRUE(s_slots[i].ctx >= 0);
        TEST_ASSERT_EQUAL_INT(s_slots[i].ctx, lookup((char)s_slots[i].mac[0]));
        TEST_ASSERT_FALSE(taken[s_slots[i].ctx]);
        taken[s_slots[i].ctx] = true;
    }
}

static void test_remove_keeps_context_of_later_cameras(void)
{
    add('A');
    int b = add('B');
    int c = add('C');
    remove_cam('A');
    TEST_ASSERT_EQUAL_INT(0, slot_of(mac_of('B')));   /* renumbered ... */
    TEST_ASSERT_EQUAL_INT(b, lookup('B'));            /* ... same context */
    TEST_ASSERT_EQUAL_INT(c, lookup('C'));
    assert_consistent();
}

static void test_reorder_keeps_contexts(void)
{
    int a = add('A');
    int b = add('B');
    int c = add('C');
    reorder((const int[]){ 2, 0, 1 });
    TEST_ASSERT_EQUAL_INT(a, lookup('A'));
    TEST_ASSERT_EQUAL_INT(b, lookup('B'));
    TEST_ASSERT_EQUAL_INT(c, lookup('C'));
    assert_consistent();
}

static void test_add_after_removal_gets_the_freed_context(void)
{
    int a = add('A');
    int b = add('B');
    remove_cam('A');
    TEST_ASSERT_EQUAL_INT(a, add('C'));               /* slot 1, context 0 */
    TEST_ASSERT_EQUAL_INT(b, lookup('B'));
    assert_consistent();
}

static void test_add_after_reorder_and_removal(void)
{
    add('A');
    add('B');
    add('C');
    reorder((const int[]){ 1, 2, 0 });
    remove_cam('C');
    add('D');
    add('E');
    assert_consistent();
}

static void test_removed_camera_still_connected_keeps_its_context(void)
{
    int a = add('A');
    add('B');
    add('C');
    add('D');
    s_ctx_linked[a] = true;
    remove_cam('A');
    TEST_ASSERT_EQUAL_INT(-1, lookup('E'));           /* nothing free yet */
    s_ctx_linked[a] = false;
    TEST_ASSERT_EQUAL_INT(a, add('E'));
    assert_consistent();
}

static void test_removed_camera_added_again(void)
{
    int a = add('A');
    add('B');
    remove_cam('A');
    TEST_ASSERT_EQUAL_INT(a, add('A'));
    assert_consistent();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_remove_keeps_context_of_later_cameras);
    RUN_TEST(test_reorder_keeps_contexts);
    RUN_TEST(test_add_after_removal_gets_the_freed_context);
    RUN_TEST(test_add_after_reorder_and_removal);
    RUN_TEST(test_removed_camera_still_connected_keeps_its_context);
    RUN_TEST(test_removed_camera_added_again);
    return UNITY_END();
}
