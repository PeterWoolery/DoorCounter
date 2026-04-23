// firmware/test/test_native/test_event_log.cpp
#include <unity.h>
#include <string.h>
#include "event_log.h"

// --- Native NVS stub (declared in event_log.cpp for native builds) ---
extern "C" void event_log_test_reset();

void setUp()    { event_log_test_reset(); }
void tearDown() {}

void test_entry_is_32_bytes() {
    TEST_ASSERT_EQUAL(32, sizeof(EventLogEntry));
}

void test_path_hash_is_stable_and_differs() {
    uint16_t a = event_log_path_hash("/api/v1/heartbeat");
    uint16_t b = event_log_path_hash("/api/v1/heartbeat");
    uint16_t c = event_log_path_hash("/api/v1/camera/events/batch");
    TEST_ASSERT_EQUAL(a, b);
    TEST_ASSERT_NOT_EQUAL(a, c);
}

void test_write_then_read_recent_returns_newest_first() {
    event_log_init();
    event_log_write(EVT_BOOT, 1, 0);
    event_log_write(EVT_WIFI_UP, 2, 0);
    event_log_write(EVT_HTTP_FAIL, 3, 500);
    EventLogEntry buf[8];
    size_t n = event_log_read_recent(buf, 8);
    TEST_ASSERT_EQUAL(3, n);
    TEST_ASSERT_EQUAL(EVT_HTTP_FAIL, buf[0].tag);
    TEST_ASSERT_EQUAL(500, buf[0].data1);
    TEST_ASSERT_EQUAL(EVT_WIFI_UP, buf[1].tag);
    TEST_ASSERT_EQUAL(EVT_BOOT, buf[2].tag);
}

void test_ring_buffer_wraps_after_32_entries() {
    event_log_init();
    for (int i = 0; i < 40; i++) event_log_write(EVT_HTTP_OK, (uint16_t)i, 0);
    EventLogEntry buf[32];
    size_t n = event_log_read_recent(buf, 32);
    TEST_ASSERT_EQUAL(32, n);
    // Newest first: data0 should be 39, 38, 37, ... down to 8
    TEST_ASSERT_EQUAL(39, buf[0].data0);
    TEST_ASSERT_EQUAL(8,  buf[31].data0);
}

void test_empty_log_read_returns_zero() {
    event_log_init();
    EventLogEntry buf[8];
    size_t n = event_log_read_recent(buf, 8);
    TEST_ASSERT_EQUAL(0, n);
}

void test_read_recent_truncates_to_max_entries() {
    event_log_init();
    for (int i = 0; i < 10; i++) event_log_write(EVT_HTTP_OK, (uint16_t)i, 0);
    EventLogEntry buf[3];
    size_t n = event_log_read_recent(buf, 3);
    TEST_ASSERT_EQUAL(3, n);
    // Newest 3: data0 == 9, 8, 7
    TEST_ASSERT_EQUAL(9, buf[0].data0);
    TEST_ASSERT_EQUAL(8, buf[1].data0);
    TEST_ASSERT_EQUAL(7, buf[2].data0);
}

void test_path_hash_distinguishes_real_api_paths() {
    uint16_t h1 = event_log_path_hash("/api/v1/heartbeat");
    uint16_t h2 = event_log_path_hash("/api/v1/camera/events/batch");
    uint16_t h3 = event_log_path_hash("/api/v1/events/batch");
    TEST_ASSERT_NOT_EQUAL(h1, h2);
    TEST_ASSERT_NOT_EQUAL(h1, h3);
    TEST_ASSERT_NOT_EQUAL(h2, h3);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_entry_is_32_bytes);
    RUN_TEST(test_path_hash_is_stable_and_differs);
    RUN_TEST(test_write_then_read_recent_returns_newest_first);
    RUN_TEST(test_ring_buffer_wraps_after_32_entries);
    RUN_TEST(test_empty_log_read_returns_zero);
    RUN_TEST(test_read_recent_truncates_to_max_entries);
    RUN_TEST(test_path_hash_distinguishes_real_api_paths);
    return UNITY_END();
}
