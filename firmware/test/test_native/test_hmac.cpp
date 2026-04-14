// firmware/test/test_native/test_hmac.cpp
#include <unity.h>
#include "hmac.h"

void setUp(void) {}
void tearDown(void) {}

// Expected value derived via:
// import hmac, hashlib
// secret = bytes.fromhex("0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20")
// body = '{"location_id":"retailer-123","records":[]}'
// body_hash = hashlib.sha256(body.encode()).hexdigest()
// msg = f"dc-0042:1712000000:{body_hash}"
// hmac.new(secret, msg.encode(), hashlib.sha256).hexdigest()
void test_hmac_known_vector() {
    HString secret = "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20";
    HString device = "dc-0042";
    HString body   = "{\"location_id\":\"retailer-123\",\"records\":[]}";
    uint32_t ts    = 1712000000;

    HString result = hmac_sign(secret, device, ts, body);

    TEST_ASSERT_EQUAL_STRING("90f5fa5fdbf7f95e7475791bf5bb90cdef7f16534d9a7d263fc588305bad0525", result.c_str());
}

void test_hmac_different_timestamp_gives_different_sig() {
    HString secret = "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20";
    HString device = "dc-0042";
    HString body   = "{}";

    HString sig1 = hmac_sign(secret, device, 1712000000, body);
    HString sig2 = hmac_sign(secret, device, 1712000001, body);
    TEST_ASSERT_NOT_EQUAL(0, sig1.compare(sig2));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_hmac_known_vector);
    RUN_TEST(test_hmac_different_timestamp_gives_different_sig);
    return UNITY_END();
}
