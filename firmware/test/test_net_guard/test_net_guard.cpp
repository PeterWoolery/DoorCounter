// firmware/test/test_net_guard/test_net_guard.cpp
#include <unity.h>
#include "net_guard.h"

void setUp()    {}
void tearDown() {}

void test_backoff_starts_at_one_second() {
    TEST_ASSERT_EQUAL(1000, net_guard_next_backoff_ms(0));
}

void test_backoff_doubles_each_attempt() {
    TEST_ASSERT_EQUAL(2000,  net_guard_next_backoff_ms(1));
    TEST_ASSERT_EQUAL(4000,  net_guard_next_backoff_ms(2));
    TEST_ASSERT_EQUAL(8000,  net_guard_next_backoff_ms(3));
    TEST_ASSERT_EQUAL(16000, net_guard_next_backoff_ms(4));
    TEST_ASSERT_EQUAL(32000, net_guard_next_backoff_ms(5));
}

void test_backoff_retries_every_30_minutes_after_short_attempts() {
    TEST_ASSERT_EQUAL(1800000, net_guard_next_backoff_ms(6));
    TEST_ASSERT_EQUAL(1800000, net_guard_next_backoff_ms(7));
    TEST_ASSERT_EQUAL(1800000, net_guard_next_backoff_ms(100));
    TEST_ASSERT_EQUAL(1800000, net_guard_next_backoff_ms(UINT32_MAX));
}

void test_portal_waits_for_association_and_pauses_for_retry() {
    TEST_ASSERT_FALSE(net_guard_portal_allowed(15000, 1800000, 0, 5));
    TEST_ASSERT_FALSE(net_guard_portal_allowed(14999, 1800000, 0, 6));
    TEST_ASSERT_TRUE(net_guard_portal_allowed(15000, 1800000, 0, 6));
    TEST_ASSERT_TRUE(net_guard_portal_allowed(1799999, 1800000, 0, 6));
    TEST_ASSERT_FALSE(net_guard_portal_allowed(1800000, 1800000, 0, 6));
    TEST_ASSERT_FALSE(net_guard_portal_allowed(1800001, 3600000, 1800000, 6));
    TEST_ASSERT_TRUE(net_guard_portal_allowed(1815000, 3600000, 1800000, 6));
}

void test_portal_timing_survives_millis_wrap() {
    uint32_t start = UINT32_MAX - 10000;
    uint32_t deadline = start + 1800000u;
    TEST_ASSERT_FALSE(net_guard_portal_allowed(start + 14999u, deadline, start, 6));
    TEST_ASSERT_TRUE(net_guard_portal_allowed(start + 15000u, deadline, start, 6));
    TEST_ASSERT_FALSE(net_guard_portal_allowed(deadline, deadline, start, 6));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_backoff_starts_at_one_second);
    RUN_TEST(test_backoff_doubles_each_attempt);
    RUN_TEST(test_backoff_retries_every_30_minutes_after_short_attempts);
    RUN_TEST(test_portal_waits_for_association_and_pauses_for_retry);
    RUN_TEST(test_portal_timing_survives_millis_wrap);
    return UNITY_END();
}
