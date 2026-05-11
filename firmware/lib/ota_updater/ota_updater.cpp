// firmware/lib/ota_updater/ota_updater.cpp
#include "ota_updater.h"
#include <stdio.h>
#include <string.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/bignum.h>

// ── version comparison ─────────────────────────────────────────────────────

bool ota_version_newer(const char* current, const char* remote) {
    int ca = 0, cb = 0, cc = 0;
    int ra = 0, rb = 0, rc = 0;
    if (sscanf(current, "%d.%d.%d", &ca, &cb, &cc) != 3) return false;
    if (sscanf(remote,  "%d.%d.%d", &ra, &rb, &rc) != 3) return false;
    if (ra != ca) return ra > ca;
    if (rb != cb) return rb > cb;
    return rc > cc;
}

// ── signature verification ─────────────────────────────────────────────────
bool ota_verify_signature_with_key(const uint8_t hash32[32], const uint8_t sig64[64],
                                    const uint8_t pubkey65[65]) {
    mbedtls_ecp_group grp;
    mbedtls_ecp_point Q;
    mbedtls_mpi       r, s;

    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&Q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    bool ok = false;
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecp_point_read_binary(&grp, &Q, pubkey65, 65) == 0 &&
        mbedtls_mpi_read_binary(&r, sig64,      32) == 0 &&
        mbedtls_mpi_read_binary(&s, sig64 + 32, 32) == 0 &&
        mbedtls_ecdsa_verify(&grp, hash32, 32, &Q, &r, &s) == 0) {
        ok = true;
    }

    mbedtls_ecp_group_free(&grp);
    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    return ok;
}

// ── device-only code ───────────────────────────────────────────────────────
#ifndef NATIVE_TEST

#include "ota_pubkey.h"
#include "version.h"

bool ota_verify_signature(const uint8_t hash32[32], const uint8_t sig64[64]) {
    return ota_verify_signature_with_key(hash32, sig64, kOtaPublicKey);
}

static const char* s_server_base   = nullptr;
static const char* s_device_id     = nullptr;
static const char* s_hmac_secret   = nullptr;
static uint32_t    s_interval_ms   = 21600000UL; // 6 h default
static uint32_t    s_last_check_ms = 0;

void ota_updater_init(const char* server_base, const char* device_id,
                      const char* hmac_secret, uint32_t check_interval_ms) {
    s_server_base   = server_base;
    s_device_id     = device_id;
    s_hmac_secret   = hmac_secret;
    s_interval_ms   = check_interval_ms;
    s_last_check_ms = 0; // force first check on next call
}

bool ota_updater_check_and_apply() { return false; } // filled in Task 8

#endif // NATIVE_TEST
