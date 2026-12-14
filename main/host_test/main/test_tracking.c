#include "tracking_policy.h"
#include "trail_policy.h"
#include "unity.h"

static const track_config_t cfg = {
    .enabled = true, .deep_sleep = true, .bump = true, .immediate = true,
    .budget_s = 120, .retry_s = 900, .retry_cap_s = 7200,
    .quiet_s = 600, .parked_s = 1800, .moving_s = 60, .medium_s = 30,
    .high_s = 15, .medium_mph = 15, .high_mph = 45,
};

static void test_wake_and_thresholds(void)
{
    TEST_ASSERT_EQUAL(TRACK_BUMP, track_wake(true, true));
    TEST_ASSERT_EQUAL(TRACK_TIMER, track_wake(false, true));
    TEST_ASSERT_EQUAL(TRACK_BOOT, track_wake(false, false));
    TEST_ASSERT_EQUAL(1800, track_deadline(true, 75, 74, 1800));
    TEST_ASSERT_EQUAL(1874, track_deadline(false, 75, 74, 1800));
    TEST_ASSERT_EQUAL(3800, track_deadline(true, 2001, 2000, 1800));
    TEST_ASSERT_EQUAL(1, track_threshold(4));
    TEST_ASSERT_EQUAL(13, track_threshold(50));
    TEST_ASSERT_EQUAL(255, track_threshold(995));
    track_config_t bad = cfg;
    TEST_ASSERT_TRUE(track_valid(&cfg));
    bad.high_mph = 15;
    TEST_ASSERT_FALSE(track_valid(&bad));
    bad = cfg;
    bad.parked_s = 0;
    TEST_ASSERT_FALSE(track_valid(&bad));
}

static void test_bump_before_fix(void)
{
    track_policy_t s;
    track_init(&s, &cfg, TRACK_BUMP, 0);
    TEST_ASSERT_TRUE(track_tick(&s, &cfg, 6, false, false, 0, 0));
    track_result(&s, 7, true, false);
    TEST_ASSERT_FALSE(track_tick(&s, &cfg, 8, false, false, 0, 0));
    TEST_ASSERT_TRUE(track_tick(&s, &cfg, 9, false, true, 9000, 0));
    track_result(&s, 10, true, true);
    TEST_ASSERT_FALSE(track_can_sleep(&s, &cfg, true, false));
    track_init(&s, &cfg, TRACK_BUMP, 0);
    TEST_ASSERT_TRUE(track_tick(&s, &cfg, 620, false, false, 0, 0));
    track_result(&s, 621, true, false);
    TEST_ASSERT_FALSE(track_can_sleep(&s, &cfg, false, false));
    TEST_ASSERT_TRUE(track_tick(&s, &cfg, 622, false, true, 622000, 0));
    track_config_t delayed = cfg;
    delayed.immediate = false;
    track_init(&s, &delayed, TRACK_BUMP, 0);
    TEST_ASSERT_FALSE(track_tick(&s, &delayed, 6, false, false, 0, 0));
    TEST_ASSERT_TRUE(track_tick(&s, &delayed, 7, true, false, 0, 0));
}

static void test_speed_samples_and_hysteresis(void)
{
    track_policy_t s;
    track_init(&s, &cfg, TRACK_BOOT, 0);
    track_tick(&s, &cfg, 1, false, true, 1000, 48);
    track_tick(&s, &cfg, 2, false, true, 1000, 48);
    TEST_ASSERT_EQUAL(STOPPING, s.band);
    track_tick(&s, &cfg, 3, false, true, 3000, 45);
    TEST_ASSERT_EQUAL(HIGH_SPEED, s.band);
    TEST_ASSERT_EQUAL(15, s.interval);
    track_tick(&s, &cfg, 4, false, true, 4000, 43);
    TEST_ASSERT_EQUAL(HIGH_SPEED, s.band);
    track_tick(&s, &cfg, 5, false, true, 5000, 42);
    TEST_ASSERT_EQUAL(30, s.interval);
    track_tick(&s, &cfg, 6, false, true, 6000, 14);
    TEST_ASSERT_EQUAL(DRIVING, s.band);
    track_tick(&s, &cfg, 7, false, true, 7000, 12);
    TEST_ASSERT_EQUAL(MOVING, s.band);
    track_tick(&s, &cfg, 8, true, false, 0, 80);
    TEST_ASSERT_EQUAL(60, s.interval);
    track_tick(&s, &cfg, 9, false, true, 9000, 1);
    TEST_ASSERT_EQUAL(STOPPING, s.band);
    track_tick(&s, &cfg, 607, true, false, 0, 0);
    TEST_ASSERT_EQUAL(1207, s.quiet_until);
}

static void test_timer_delivery_and_cancellation(void)
{
    track_policy_t s;
    track_init(&s, &cfg, TRACK_TIMER, 0);
    TEST_ASSERT_FALSE(track_tick(&s, &cfg, 3, false, true, 3000, 0));
    TEST_ASSERT_FALSE(track_tick(&s, &cfg, 10, false, false, 0, 0));
    TEST_ASSERT_TRUE(track_tick(&s, &cfg, 11, false, true, 11000, 0));
    TEST_ASSERT_FALSE(track_can_sleep(&s, &cfg, true, false));
    track_result(&s, 12, true, true);
    TEST_ASSERT_FALSE(track_can_sleep(&s, &cfg, false, false));
    TEST_ASSERT_FALSE(track_can_sleep(&s, &cfg, true, true));
    TEST_ASSERT_TRUE(track_can_sleep(&s, &cfg, true, false));
    TEST_ASSERT_TRUE(track_tick(&s, &cfg, 13, true, false, 0, 0));
    TEST_ASSERT_FALSE(track_can_sleep(&s, &cfg, true, false));
}

static void test_failed_delivery_backoff(void)
{
    track_policy_t s;
    track_init(&s, &cfg, TRACK_TIMER, 0);
    unsigned now = 10;
    unsigned delays[] = {15, 30, 60, 120, 300, 300};
    for (int i = 0; i < 6; i++)
    {
        TEST_ASSERT_TRUE(track_tick(&s, &cfg, now, false, true, now*1000, 0));
        track_result(&s, now, false, true);
        TEST_ASSERT_FALSE(track_can_sleep(&s, &cfg, true, false));
        now += delays[i];
        TEST_ASSERT_FALSE(track_tick(&s, &cfg, now-1, false, true, (now-1)*1000, 0));
    }
    track_result(&s, now, true, true);
    TEST_ASSERT_TRUE(track_can_sleep(&s, &cfg, true, false));
}

static void test_parked_heartbeat_without_sleep(void)
{
    track_config_t awake = cfg;
    awake.deep_sleep = false;
    track_policy_t s;
    track_init(&s, &awake, TRACK_BOOT, 0);
    track_result(&s, 599, true, true);
    TEST_ASSERT_TRUE(track_tick(&s, &awake, 600, false, false, 0, 0));
    track_result(&s, 600, true, false);
    TEST_ASSERT_FALSE(track_tick(&s, &awake, 601, false, false, 0, 0));
    TEST_ASSERT_TRUE(track_tick(&s, &awake, 602, false, true, 602000, 0));
    track_result(&s, 602, true, true);
    TEST_ASSERT_FALSE(track_can_sleep(&s, &awake, true, false));
    TEST_ASSERT_FALSE(track_tick(&s, &awake, 2401, false, true, 2401000, 0));
    TEST_ASSERT_TRUE(track_tick(&s, &awake, 2402, false, true, 2402000, 0));
}

static void test_sleep_budget(void)
{
    track_policy_t s;
    track_init(&s, &cfg, TRACK_TIMER, 0);
    track_tick(&s, &cfg, 124, false, false, 0, 0);
    TEST_ASSERT_FALSE(track_timeout(&s, &cfg, 124, false));
    TEST_ASSERT_TRUE(track_timeout(&s, &cfg, 125, false)); // no modem or GPS
    TEST_ASSERT_FALSE(track_timeout(&s, &cfg, 125, true));
    track_config_t awake = cfg;
    awake.deep_sleep = false;
    TEST_ASSERT_FALSE(track_timeout(&s, &awake, 125, false));
    track_result(&s, 125, false, true);
    TEST_ASSERT_TRUE(track_timeout(&s, &cfg, 126, false));
    TEST_ASSERT_TRUE(track_tick(&s, &cfg, 127, true, false, 0, 0));
    TEST_ASSERT_FALSE(track_timeout(&s, &cfg, 127, false));
    track_tick(&s, &cfg, 847, false, true, 2000, 50);
    TEST_ASSERT_FALSE(track_timeout(&s, &cfg, 847, false)); // first fast sample
    track_tick(&s, &cfg, 848, false, true, 3000, 50);
    TEST_ASSERT_FALSE(track_timeout(&s, &cfg, 848, false));
    unsigned expected[] = {900,1800,3600,7200,7200};
    for (unsigned i = 0; i < 5; ++i) TEST_ASSERT_EQUAL(expected[i], track_retry(&cfg, i));
    awake.retry_cap_s = 2100;
    TEST_ASSERT_EQUAL(2100, track_retry(&awake, 3));
    awake.retry_cap_s = 300;
    TEST_ASSERT_FALSE(track_valid(&awake));
}

static void test_offline_history(void)
{
    struct tm utc = {.tm_year = 124, .tm_mon = 1, .tm_mday = 29};
    TEST_ASSERT_EQUAL_UINT32(1709164800, trail_utc(&utc));
    utc.tm_year = 125;
    TEST_ASSERT_EQUAL(0, trail_utc(&utc));
    trail_t history = {0};
    for (unsigned i = 1; i <= 40; i++)
        trail_append(&history, (trail_fix_t){i * 60, -1, 2}, false);
    TEST_ASSERT_EQUAL(TRAIL_SIZE, history.count);
    TEST_ASSERT_EQUAL(540, history.points[0].utc);
    trail_append(&history, (trail_fix_t){2401, 4, 5}, false);
    TEST_ASSERT_EQUAL(2400, history.points[TRAIL_SIZE-1].utc);
    trail_append(&history, (trail_fix_t){2401, 4, 5}, true);
    TEST_ASSERT_EQUAL(2401, history.points[TRAIL_SIZE-1].utc);
    trail_append(&history, (trail_fix_t){2401, 4, 5}, true);
    TEST_ASSERT_EQUAL(600, history.points[0].utc);
}

void run_tracking_tests(void)
{
    RUN_TEST(test_sleep_budget);
    RUN_TEST(test_offline_history);
    RUN_TEST(test_parked_heartbeat_without_sleep);
    RUN_TEST(test_wake_and_thresholds);
    RUN_TEST(test_bump_before_fix);
    RUN_TEST(test_speed_samples_and_hysteresis);
    RUN_TEST(test_timer_delivery_and_cancellation);
    RUN_TEST(test_failed_delivery_backoff);
}
