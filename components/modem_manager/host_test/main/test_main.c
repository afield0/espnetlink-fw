/**
 * @file test_main.c
 * @brief Host tests for modem_manager's pure AT-response parsers
 *        (modem_manager_parse.c): AT+IFC? / AT+IPR? payloads as the probe
 *        layer hands them over (prefix already stripped).
 */
#include <stdlib.h>

#include "unity.h"

#include "modem_manager_parse.h"
#include "modem_manager_cmux.h"

void test_parse_ifc_accepts_pair(void)
{
    int rx = -1, tx = -1;

    TEST_ASSERT_TRUE(mm_parse_ifc("2,2", &rx, &tx));
    TEST_ASSERT_EQUAL(2, rx);
    TEST_ASSERT_EQUAL(2, tx);

    TEST_ASSERT_TRUE(mm_parse_ifc("0,1", &rx, &tx));
    TEST_ASSERT_EQUAL(0, rx);
    TEST_ASSERT_EQUAL(1, tx);

    /* %d skips leading whitespace (before each number only) */
    TEST_ASSERT_TRUE(mm_parse_ifc(" 2, 0", &rx, &tx));
    TEST_ASSERT_EQUAL(2, rx);
    TEST_ASSERT_EQUAL(0, tx);
}

void test_parse_ifc_rejects_incomplete(void)
{
    int rx = -1, tx = -1;

    TEST_ASSERT_FALSE(mm_parse_ifc("2", &rx, &tx));      /* one value   */
    TEST_ASSERT_FALSE(mm_parse_ifc("", &rx, &tx));       /* empty       */
    TEST_ASSERT_FALSE(mm_parse_ifc("OK", &rx, &tx));     /* status line */
    /* an unstripped "+IFC: 2,2" must NOT parse — the probe layer strips
     * the prefix before calling */
    TEST_ASSERT_FALSE(mm_parse_ifc("+IFC: 2,2", &rx, &tx));
    /* whitespace BEFORE the comma breaks sscanf's literal ',' match; the
     * probe layer never produces it — documented contract, not a bug */
    TEST_ASSERT_FALSE(mm_parse_ifc("2 ,2", &rx, &tx));
}

void test_parse_ipr_accepts_bauds(void)
{
    int baud = -1;

    TEST_ASSERT_TRUE(mm_parse_ipr("115200", &baud));
    TEST_ASSERT_EQUAL(115200, baud);

    TEST_ASSERT_TRUE(mm_parse_ipr("3000000", &baud));
    TEST_ASSERT_EQUAL(3000000, baud);

    /* trailing CR from the AT line reader is harmless */
    TEST_ASSERT_TRUE(mm_parse_ipr("  921600\r", &baud));
    TEST_ASSERT_EQUAL(921600, baud);
}

void test_parse_ipr_rejects_non_numeric(void)
{
    int baud = -1;

    TEST_ASSERT_FALSE(mm_parse_ipr("", &baud));
    TEST_ASSERT_FALSE(mm_parse_ipr("ERROR", &baud));
    TEST_ASSERT_FALSE(mm_parse_ipr("+IPR: 115200", &baud));
}

/* Validate the exact frames against esp_modem CMux::send_disconnect,
 * including the basic-mode length byte in the UIH checksum. */
static unsigned frames, probes, answer_on, fail_on;

static bool record_frame(const uint8_t *frame, size_t len)
{
    static const uint8_t expected[][8] = {
        {0xf9, 0x07, 0x53, 0x01, 0x3f, 0xf9},
        {0xf9, 0x0b, 0x53, 0x01, 0xb8, 0xf9},
        {0xf9, 0x03, 0xef, 0x05, 0xc3, 0x01, 0xf2, 0xf9},
        {0xf9, 0x03, 0x53, 0x01, 0xfd, 0xf9},
    };
    TEST_ASSERT_LESS_THAN(4, frames);
    TEST_ASSERT_EQUAL(frames == 2 ? 8 : 6, len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected[frames], frame, len);
    if (frames == 3)
    {
        TEST_ASSERT_EQUAL(1, probes);
    }
    return ++frames != fail_on;
}

static bool probe_at(void)
{
    TEST_ASSERT_EQUAL(3 + probes, frames);
    return ++probes == answer_on;
}

static bool recover(unsigned answer, unsigned fail)
{
    frames = probes = 0;
    answer_on = answer;
    fail_on = fail;
    return mm_close_cmux(record_frame, probe_at);
}

void test_cmux_exit_stops_on_first_at_reply(void)
{
    TEST_ASSERT_TRUE(recover(1, 0));
    TEST_ASSERT_EQUAL(3, frames);
    TEST_ASSERT_EQUAL(1, probes);
}

void test_cmux_exit_requires_at_after_fallback(void)
{
    TEST_ASSERT_TRUE(recover(2, 0));
    TEST_ASSERT_EQUAL(4, frames);
    TEST_ASSERT_FALSE(recover(0, 0));
    TEST_ASSERT_EQUAL(2, probes);
}

void test_cmux_exit_stops_on_write_failure(void)
{
    for (unsigned i = 1; i <= 4; ++i)
    {
        TEST_ASSERT_FALSE(recover(0, i));
        TEST_ASSERT_EQUAL(i, frames);
    }
}

void app_main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_cmux_exit_stops_on_first_at_reply);
    RUN_TEST(test_cmux_exit_requires_at_after_fallback);
    RUN_TEST(test_cmux_exit_stops_on_write_failure);

    RUN_TEST(test_parse_ifc_accepts_pair);
    RUN_TEST(test_parse_ifc_rejects_incomplete);
    RUN_TEST(test_parse_ipr_accepts_bauds);
    RUN_TEST(test_parse_ipr_rejects_non_numeric);

    exit(UNITY_END()); /* the CI verdict is this process's exit code */
}
