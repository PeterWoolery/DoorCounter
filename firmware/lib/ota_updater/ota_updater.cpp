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

#include <Arduino.h>
#include <time.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <mbedtls/base64.h>
#include "hmac.h"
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

static bool add_hmac_headers(HTTPClient& http, const char* method, const char* path) {
    uint32_t ts = (uint32_t)time(nullptr);
    if (ts < 1700000000UL) {
        Serial.printf("[OTA] Clock not synced (ts=%u) — skipping HMAC sign\n", (unsigned)ts);
        return false;
    }
    String sig = hmac_sign(s_hmac_secret, method, path, ts, "");
    if (sig.isEmpty()) {
        Serial.println("[OTA] HMAC sign failed");
        return false;
    }
    Serial.printf("[OTA] HMAC headers: device=%s ts=%u sig=%s...\n",
                  s_device_id, (unsigned)ts, sig.substring(0, 12).c_str());
    http.addHeader("X-Device-Id", s_device_id);
    http.addHeader("X-Timestamp", String(ts));
    http.addHeader("X-Signature", sig);
    return true;
}

static bool download_and_flash(const char* fw_url, size_t expected_size,
                                const uint8_t sig64[64]) {
    const esp_partition_t* running = esp_ota_get_running_partition();
    const esp_partition_t* target  = esp_ota_get_next_update_partition(nullptr);
    if (!target) {
        Serial.println("[OTA] No update partition found");
        return false;
    }
    Serial.printf("[OTA] running='%s' (off=0x%x sz=0x%x), target='%s' (off=0x%x sz=0x%x)\n",
                  running ? running->label : "?",
                  running ? (unsigned)running->address : 0,
                  running ? (unsigned)running->size    : 0,
                  target->label,
                  (unsigned)target->address, (unsigned)target->size);

    if (expected_size > target->size) {
        Serial.printf("[OTA] image (%zu) larger than partition (%u)\n",
                      expected_size, (unsigned)target->size);
        return false;
    }

    esp_ota_handle_t handle;
    esp_err_t er = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (er != ESP_OK) {
        Serial.printf("[OTA] esp_ota_begin failed: %s\n", esp_err_to_name(er));
        return false;
    }

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);

    HTTPClient http;
    http.begin(fw_url);
    http.setTimeout(30000);
    if (!add_hmac_headers(http, "GET", "/ota/firmware")) {
        Serial.println("[OTA] Aborting firmware download: HMAC sign failed");
        mbedtls_sha256_free(&sha_ctx);
        esp_ota_abort(handle);
        return false;
    }
    Serial.printf("[OTA] downloading firmware: %s\n", fw_url);
    int code = http.GET();
    Serial.printf("[OTA] firmware response: HTTP %d\n", code);
    if (code != HTTP_CODE_OK) {
        String body = http.getString();
        Serial.printf("[OTA] error body: %s\n", body.c_str());
        http.end();
        mbedtls_sha256_free(&sha_ctx);
        esp_ota_abort(handle);
        return false;
    }

    int content_len = http.getSize();
    Serial.printf("[OTA] Content-Length: %d (expected %zu)\n",
                  content_len, expected_size);

    WiFiClient* stream = http.getStreamPtr();
    uint8_t buf[4096];
    size_t  written       = 0;
    size_t  last_log_at   = 0;
    bool    write_failed  = false;

    uint32_t start_ms = millis();
    while (written < expected_size) {
        size_t want = min((size_t)sizeof(buf), expected_size - written);
        int got = stream->readBytes(buf, want);
        if (got <= 0) {
            Serial.printf("[OTA] stream ended at %zu/%zu bytes (readBytes=%d)\n",
                          written, expected_size, got);
            break;
        }
        esp_err_t we = esp_ota_write(handle, buf, (size_t)got);
        if (we != ESP_OK) {
            Serial.printf("[OTA] esp_ota_write failed at offset %zu: %s\n",
                          written, esp_err_to_name(we));
            write_failed = true;
            break;
        }
        mbedtls_sha256_update(&sha_ctx, buf, (size_t)got);
        written += (size_t)got;
        if (written - last_log_at >= 131072 || written == expected_size) {
            Serial.printf("[OTA] progress: %zu/%zu bytes\n", written, expected_size);
            last_log_at = written;
        }
    }
    uint32_t elapsed_ms = millis() - start_ms;
    http.end();
    Serial.printf("[OTA] download done: %zu bytes in %u ms\n",
                  written, (unsigned)elapsed_ms);

    uint8_t hash[32];
    mbedtls_sha256_finish(&sha_ctx, hash);
    mbedtls_sha256_free(&sha_ctx);

    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + i*2, 3, "%02x", hash[i]);
    Serial.printf("[OTA] sha256(image)=%s\n", hex);

    if (write_failed) {
        esp_ota_abort(handle);
        return false;
    }
    if (written != expected_size) {
        Serial.printf("[OTA] Download truncated (%zu/%zu bytes)\n", written, expected_size);
        esp_ota_abort(handle);
        return false;
    }

    if (!ota_verify_signature_with_key(hash, sig64, kOtaPublicKey)) {
        Serial.println("[OTA] SIGNATURE INVALID — staying on current firmware");
        esp_ota_abort(handle);
        return false;
    }
    Serial.println("[OTA] signature OK");

    esp_err_t end_err = esp_ota_end(handle);
    if (end_err != ESP_OK) {
        Serial.printf("[OTA] esp_ota_end failed: %s\n", esp_err_to_name(end_err));
        return false;
    }
    esp_err_t boot_err = esp_ota_set_boot_partition(target);
    if (boot_err != ESP_OK) {
        Serial.printf("[OTA] esp_ota_set_boot_partition failed: %s\n",
                      esp_err_to_name(boot_err));
        return false;
    }

    Serial.printf("[OTA] boot partition set to '%s' — rebooting in 500 ms\n",
                  target->label);
    Serial.flush();
    delay(500);
    esp_restart();
    return true;  // unreachable
}

bool ota_updater_check_and_apply() {
    if (!s_server_base || !s_device_id || !s_hmac_secret) {
        Serial.println("[OTA] check skipped: updater not initialized");
        return false;
    }
    if (s_last_check_ms != 0 &&
        (uint32_t)(millis() - s_last_check_ms) < s_interval_ms) {
        return false;
    }
    s_last_check_ms = millis();

    if (WiFi.status() != WL_CONNECTED) {
        Serial.printf("[OTA] check skipped: WiFi not connected (status=%d)\n",
                      WiFi.status());
        return false;
    }

    char check_path[128];
    snprintf(check_path, sizeof(check_path), "/ota/check?version=%s", FW_VERSION);
    char check_url[256];
    snprintf(check_url, sizeof(check_url), "%s%s", s_server_base, check_path);

    Serial.printf("[OTA] check → GET %s (fw=%s)\n", check_url, FW_VERSION);

    HTTPClient http;
    if (!http.begin(check_url)) {
        Serial.println("[OTA] http.begin() failed");
        return false;
    }
    if (!add_hmac_headers(http, "GET", check_path)) {
        Serial.println("[OTA] Aborting check: HMAC sign failed");
        http.end();
        return false;
    }
    int code = http.GET();
    Serial.printf("[OTA] check response: HTTP %d\n", code);
    if (code != HTTP_CODE_OK) {
        String body = http.getString();
        Serial.printf("[OTA] error body: %s\n", body.c_str());
        http.end();
        return false;
    }

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, http.getStream());
    http.end();
    if (err) {
        Serial.printf("[OTA] JSON parse error: %s\n", err.c_str());
        return false;
    }

    if (!doc["update"].as<bool>()) {
        Serial.printf("[OTA] Firmware up to date (%s)\n", FW_VERSION);
        return false;
    }

    const char* remote_ver = doc["version"] | "";
    size_t      fw_size    = doc["size"]    | 0;
    const char* sig_b64    = doc["sig_b64"] | "";

    if (fw_size == 0 || strlen(sig_b64) == 0) {
        log_e("[OTA] Invalid update manifest");
        return false;
    }

    log_i("[OTA] Update: %s → %s (%zu bytes)", FW_VERSION, remote_ver, fw_size);

    uint8_t sig64[64];
    size_t  sig_len = 0;
    if (mbedtls_base64_decode(sig64, sizeof(sig64), &sig_len,
                              (const uint8_t*)sig_b64, strlen(sig_b64)) != 0 ||
        sig_len != 64) {
        log_e("[OTA] Bad signature encoding (len=%zu)", sig_len);
        return false;
    }

    char fw_url[256];
    snprintf(fw_url, sizeof(fw_url), "%s/ota/firmware", s_server_base);
    return download_and_flash(fw_url, fw_size, sig64);
}

#endif // NATIVE_TEST
