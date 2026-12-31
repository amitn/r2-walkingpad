// Host tests for the battery level: `just test`.
#include <unity.h>

#include "battery_level.c"

static battery_level_t b;

void setUp(void) { battery_level_init(&b); }
void tearDown(void) {}

static int settle(int mv)
{
    for (int i = 0; i < 200; i++) battery_level_update(&b, mv);
    return b.percent;
}

static void test_first_reading_shows_at_once(void)
{
    TEST_ASSERT_EQUAL(-1, b.percent);
    TEST_ASSERT_TRUE(battery_level_update(&b, 3750));
    TEST_ASSERT_EQUAL(50, b.percent);
    TEST_ASSERT_FALSE(b.cable);
}

static void test_ends_of_the_range(void)
{
    TEST_ASSERT_EQUAL(100, settle(4200));
    TEST_ASSERT_EQUAL(100, settle(4030));
    TEST_ASSERT_EQUAL(10, settle(3500));
    TEST_ASSERT_EQUAL(0, settle(3000));
    TEST_ASSERT_EQUAL(0, settle(2800));
}

static void test_falls_steadily_while_discharging(void)
{
    int last = settle(4100);
    for (int mv = 4100; mv >= 2950; mv--) {
        battery_level_update(&b, mv);
        TEST_ASSERT_TRUE(b.percent <= last);
        TEST_ASSERT_TRUE(last - b.percent <= 10);
        TEST_ASSERT_EQUAL(0, b.percent % 5);
        last = b.percent;
    }
    TEST_ASSERT_EQUAL(0, settle(2950));
}

static void test_cable_hides_the_level(void)
{
    settle(3700);
    TEST_ASSERT_TRUE(battery_level_update(&b, 4600));
    TEST_ASSERT_TRUE(b.cable);
    TEST_ASSERT_EQUAL(-1, b.percent);
    TEST_ASSERT_FALSE(battery_level_update(&b, 4610));
    // Unplugged: the new voltage counts at once, not mixed with the old one.
    TEST_ASSERT_TRUE(battery_level_update(&b, 3900));
    TEST_ASSERT_FALSE(b.cable);
    TEST_ASSERT_EQUAL(80, b.percent);
}

static void test_noise_does_not_flicker(void)
{
    settle(3712);       // 42 %, right between two steps
    int changes = 0;
    for (int i = 0; i < 1000; i++) changes += battery_level_update(&b, 3712 + (i % 7 - 3) * 8);
    TEST_ASSERT_EQUAL(0, changes);
}

static void test_a_short_dip_is_ignored(void)
{
    settle(3750);
    TEST_ASSERT_FALSE(battery_level_update(&b, 3700));
    TEST_ASSERT_FALSE(battery_level_update(&b, 3750));
}

static void test_failed_reading_changes_nothing(void)
{
    settle(3750);
    TEST_ASSERT_FALSE(battery_level_update(&b, -1));
    TEST_ASSERT_EQUAL(50, b.percent);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_first_reading_shows_at_once);
    RUN_TEST(test_ends_of_the_range);
    RUN_TEST(test_falls_steadily_while_discharging);
    RUN_TEST(test_cable_hides_the_level);
    RUN_TEST(test_noise_does_not_flicker);
    RUN_TEST(test_a_short_dip_is_ignored);
    RUN_TEST(test_failed_reading_changes_nothing);
    return UNITY_END();
}
