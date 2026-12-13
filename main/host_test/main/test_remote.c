#include "remote_policy.h"
#include "unity.h"
#include <string.h>

static bool parse(const char *s, unsigned rev, remote_policy_t *p)
{
    return remote_parse(s, strlen(s), rev, 1800000000, p);
}

static void test_signed_fields(void)
{
    remote_policy_t p;
    const char *normal = "8,1,1,1,50,10,30,60,15,30,45,15,0,0,0,0,2,15,120";
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,15,0,0,0,0,0,15,120", 7, &p));
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,15,0,0,0,0,2,120,15", 7, &p));
    TEST_ASSERT_TRUE(parse(normal, 7, &p));
    track_config_t c = remote_effective(&p, (track_config_t){0});
    TEST_ASSERT_EQUAL(120, c.budget_s);
    TEST_ASSERT_EQUAL(900, c.retry_s);
    TEST_ASSERT_EQUAL(7200, c.retry_cap_s);
    TEST_ASSERT_FALSE(parse(normal, 8, &p));
    TEST_ASSERT_FALSE(parse(normal, 9, &p));
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,15,0,0,0,0,1,2,15,120", 7, &p));
    TEST_ASSERT_FALSE(parse("4294967296,1,1,1,50,10,30,60,15,30,45,15,0,0,0,0,2,15,120", 7, &p));
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,15,0,0,0,2,15,120", 7, &p));
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,15,0,0,0,00,2,15,120", 7, &p));
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,14,15,0,0,0,0,2,15,120", 7, &p));
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,31,0,0,0,0,2,15,120", 7, &p));
}

static void test_temporary_modes(void)
{
    remote_policy_t p;
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,15,4,1800000000,0,0,2,15,120", 7, &p));
    TEST_ASSERT_FALSE(parse("8,1,1,1,50,10,30,60,15,30,45,15,4,1800086401,0,0,2,15,120", 7, &p));
    TEST_ASSERT_TRUE(parse("8,1,1,1,50,10,30,60,15,30,45,15,4,1800003600,1,0,2,15,120", 7, &p));
    track_config_t local = {.enabled = true, .immediate = true};
    track_config_t c = remote_effective(&p, local);
    TEST_ASSERT_FALSE(c.deep_sleep);
    TEST_ASSERT_TRUE(c.enabled && c.immediate);
    TEST_ASSERT_EQUAL(30, c.high_s);
    TEST_ASSERT_EQUAL(30, c.parked_s);
    p.v[RC_TEMP] = RC_MAINTENANCE;
    c = remote_effective(&p, local);
    TEST_ASSERT_EQUAL(60, c.parked_s);
    p.v[RC_TEMP] = 0;
    c = remote_effective(&p, local);
    TEST_ASSERT_TRUE(c.deep_sleep);
    TEST_ASSERT_EQUAL(1800, c.parked_s);
}

void run_remote_tests(void)
{
    RUN_TEST(test_signed_fields);
    RUN_TEST(test_temporary_modes);
}
