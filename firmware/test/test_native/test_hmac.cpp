// firmware/test/test_native/test_hmac.cpp
#include <unity.h>
#include "hmac.h"

void setUp(void) {}
void tearDown(void) {}

// Expected value derived via:
// import hmac, hashlib
// secret = bytes.fromhex("0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20")
// method = "POST"
// path = "/api/v1/camera/events/batch"
// timestamp = 1712000000
// body = '{"location_id":"retailer-123","records":[]}'
// body_hash = hashlib.sha256(body.encode()).hexdigest()
// message = f"{method}\n{path}\n{timestamp}\n{body_hash}"
// hmac.new(secret, message.encode(), hashlib.sha256).hexdigest()
void test_hmac_known_vector() {
    HString secret = "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20";
    HString method = "POST";
    HString path   = "/api/v1/camera/events/batch";
    HString body   = "{\"location_id\":\"retailer-123\",\"records\":[]}";
    uint32_t ts    = 1712000000;

    HString result = hmac_sign(secret, method, path, ts, body);

    TEST_ASSERT_EQUAL_STRING("44a0e129d7635a76190f63bfb65b08ad20bdd237b6382503cbe675165619ed6d", result.c_str());
}

void test_hmac_different_timestamp_gives_different_sig() {
    HString secret = "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20";
    HString body   = "{}";

    HString sig1 = hmac_sign(secret, "POST", "/api/v1/heartbeat", 1712000000, body);
    HString sig2 = hmac_sign(secret, "POST", "/api/v1/heartbeat", 1712000001, body);
    TEST_ASSERT_NOT_EQUAL(0, sig1.compare(sig2));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_hmac_known_vector);
    RUN_TEST(test_hmac_different_timestamp_gives_different_sig);
    return UNITY_END();
}
