// firmware/src/reporter.cpp
#include "reporter.h"
#include "hmac.h"
#include "cv_apply.h"
#include "config.h"
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <vector>
#include <time.h>
#include <freertos/semphr.h>

static std::vector<CameraHourlyRecord> s_cam_buf;
static std::vector<BLEHourlyRecord>    s_ble_buf;
static SemaphoreHandle_t s_buf_mutex = nullptr;

void reporter_init() {
    s_buf_mutex = xSemaphoreCreateMutex();
}

// Returns current Unix timestamp (NTP-synced via configTime in main.cpp).
static uint32_t now_ts() {
    return (uint32_t)time(nullptr);
}

// Returns HTTP status code on success, negative HTTPClient error code on
// transport failure. Returns -1 if pre-flight checks (NTP, HMAC) fail.
// If response_body is non-null and the request succeeded (2xx), captures
// the response (truncated to 2048 chars).
static int post_json(const DeviceConfig& cfg, const char* path,
                     const String& body, String* response_body = nullptr) {
    uint32_t ts  = now_ts();
    // Reject if NTP hasn't synced yet (timestamp would be near epoch 0)
    if (ts < 1700000000UL) return -1; // pre-2023 → clock not valid
    String   sig = hmac_sign(cfg.hmac_secret, "POST", path, ts, body);
    if (sig.isEmpty()) return -1; // HMAC failed

    HTTPClient http;
    String url = String(REPORTER_API_HOST) + path;
    http.begin(url);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-Id",  cfg.device_id);
    http.addHeader("X-Timestamp",  String(ts));
    http.addHeader("X-Signature",  sig);

    int code = http.POST(body);
    if (response_body && code >= 200 && code < 300) {
        String r = http.getString();
        if (r.length() > 2048) r.remove(2048);
        *response_body = r;
    }
    http.end();
    Serial.printf("[HTTP] POST %s → %d\n", url.c_str(), code);
    return code;
}

static String build_camera_batch(const DeviceConfig& cfg,
                                  const std::vector<CameraHourlyRecord>& recs) {
    JsonDocument doc;
    doc["location_id"] = cfg.location_id;
    JsonArray arr = doc["records"].to<JsonArray>();
    for (const auto& r : recs) {
        JsonObject o = arr.add<JsonObject>();
        o["period_start"] = r.period_start;
        o["period_end"]   = r.period_end;
        o["entries"]      = r.entries;
        o["exits"]        = r.exits;
    }
    String out; serializeJson(doc, out);
    return out;
}

static String build_ble_batch(const DeviceConfig& cfg,
                               const std::vector<BLEHourlyRecord>& recs) {
    JsonDocument doc;
    doc["device_id"]   = cfg.device_id;
    doc["location_id"] = cfg.location_id;
    JsonArray arr = doc["records"].to<JsonArray>();
    for (const auto& r : recs) {
        JsonObject o = arr.add<JsonObject>();
        o["period_start"]   = r.period_start;
        o["period_end"]     = r.period_end;
        o["unique_devices"] = r.unique_devices;
        o["max_concurrent"] = r.max_concurrent;
        o["near_count"]     = r.near_count;
        o["mid_count"]      = r.mid_count;
        o["far_count"]      = r.far_count;
        if (!r.device_hashes.empty()) {
            JsonArray ha = o["device_hashes"].to<JsonArray>();
            for (const auto& h : r.device_hashes) ha.add(h);
        }
    }
    String out; serializeJson(doc, out);
    return out;
}

static void buf_add_cam(const CameraHourlyRecord& r) {
    if ((int)s_cam_buf.size() < REPORTER_MAX_BUFFER) s_cam_buf.push_back(r);
}
static void buf_add_ble(const BLEHourlyRecord& r) {
    if ((int)s_ble_buf.size() < REPORTER_MAX_BUFFER) s_ble_buf.push_back(r);
}

void reporter_submit_camera(const DeviceConfig& cfg, const CameraHourlyRecord& rec) {
    if (WiFi.status() != WL_CONNECTED) {
        xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
        buf_add_cam(rec);
        xSemaphoreGive(s_buf_mutex);
        return;
    }

    xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
    std::vector<CameraHourlyRecord> batch;
    batch.insert(batch.end(), s_cam_buf.begin(), s_cam_buf.end());
    batch.push_back(rec);
    s_cam_buf.clear();
    xSemaphoreGive(s_buf_mutex);

    // Cap to MAX_BUFFER: drop oldest to make room for newest
    if ((int)batch.size() > REPORTER_MAX_BUFFER) {
        batch.erase(batch.begin(),
                    batch.begin() + ((int)batch.size() - REPORTER_MAX_BUFFER));
    }

    String body = build_camera_batch(cfg, batch);
    if (post_json(cfg, "/api/v1/camera/events/batch", body) != 200) {
        xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
        s_cam_buf = batch; // re-buffer the whole capped batch
        xSemaphoreGive(s_buf_mutex);
    }
}

void reporter_submit_ble(const DeviceConfig& cfg, const BLEHourlyRecord& rec) {
    if (WiFi.status() != WL_CONNECTED) {
        xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
        buf_add_ble(rec);
        xSemaphoreGive(s_buf_mutex);
        return;
    }

    xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
    std::vector<BLEHourlyRecord> batch;
    batch.insert(batch.end(), s_ble_buf.begin(), s_ble_buf.end());
    batch.push_back(rec);
    s_ble_buf.clear();
    xSemaphoreGive(s_buf_mutex);

    // Cap to MAX_BUFFER: drop oldest to make room for newest
    if ((int)batch.size() > REPORTER_MAX_BUFFER) {
        batch.erase(batch.begin(),
                    batch.begin() + ((int)batch.size() - REPORTER_MAX_BUFFER));
    }

    String body = build_ble_batch(cfg, batch);
    if (post_json(cfg, "/api/v1/events/batch", body) != 200) {
        xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
        s_ble_buf = batch; // re-buffer the whole capped batch
        xSemaphoreGive(s_buf_mutex);
    }
}

void reporter_heartbeat(const DeviceConfig& cfg, uint32_t uptime_s, int wifi_rssi) {
    JsonDocument doc;
    doc["device_id"]         = cfg.device_id;
    doc["firmware_version"]  = "1.0.0";
    doc["free_storage_pct"]  = 100;
    doc["wifi_rssi"]         = wifi_rssi;
    doc["pending_records"]   = (int)(s_cam_buf.size() + s_ble_buf.size());
    doc["uptime_seconds"]    = uptime_s;
    String body; serializeJson(doc, body);

    String resp;
    int code = post_json(cfg, "/api/v1/heartbeat", body, &resp);
    if (code != 200 || resp.isEmpty()) return;

    JsonDocument rdoc;
    DeserializationError err = deserializeJson(rdoc, resp);
    if (err) {
        Serial.println("[CFG] bad JSON in heartbeat response");
        return;
    }
    JsonVariant cfgv = rdoc["config"];
    if (!cfgv.is<JsonObject>()) return; // no config pushed → silent no-op
    JsonObject obj = cfgv.as<JsonObject>();

    if (!obj["cfg_version"].is<uint32_t>() && !obj["cfg_version"].is<int>()) {
        Serial.println("[CFG] missing cfg_version, skip");
        return;
    }
    uint32_t new_ver = obj["cfg_version"].as<uint32_t>();

    CVTuning current;
    cv_get_tuning(current);
    if (new_ver <= current.cfg_version) {
        Serial.printf("[CFG] stale version %u (have %u), skip\n",
                      (unsigned)new_ver, (unsigned)current.cfg_version);
        return;
    }

    CVTuning candidate = current;
    candidate.cfg_version = new_ver;

    // Present-but-wrong-type fields reject the whole update. Absent fields
    // (isNull == true) fall back to the current value. This prevents
    // cfg_version bumping while silently dropping malformed fields.
    bool bad_type = false;
    if (!obj["diff_thresh"].isNull()) {
        if (!obj["diff_thresh"].is<int>()) bad_type = true;
        else candidate.diff_thresh = (uint8_t)obj["diff_thresh"].as<int>();
    }
    if (!obj["min_blob_px"].isNull()) {
        if (!obj["min_blob_px"].is<int>()) bad_type = true;
        else candidate.min_blob_px = obj["min_blob_px"].as<int>();
    }
    if (!obj["max_move"].isNull()) {
        // max_move is float — accept int literal too (JSON 12 vs 12.0)
        if (!(obj["max_move"].is<float>() || obj["max_move"].is<double>()
              || obj["max_move"].is<int>())) bad_type = true;
        else candidate.max_move = obj["max_move"].as<float>();
    }
    if (!obj["max_missed"].isNull()) {
        if (!obj["max_missed"].is<int>()) bad_type = true;
        else candidate.max_missed = obj["max_missed"].as<int>();
    }
    if (!obj["line_offset"].isNull()) {
        if (!obj["line_offset"].is<int>()) bad_type = true;
        else candidate.line_offset = (uint8_t)obj["line_offset"].as<int>();
    }
    if (bad_type) {
        Serial.printf("[CFG] rejected malformed config v=%u\n", (unsigned)new_ver);
        return;
    }

    if (!cv_tuning_validate(candidate)) {
        Serial.printf("[CFG] rejected invalid config v=%u\n", (unsigned)new_ver);
        return;
    }

    cv_apply_tuning(candidate);
    if (!config_save_tuning(candidate)) {
        Serial.printf("[CFG] applied v=%u but NVS save failed\n", (unsigned)new_ver);
    } else {
        Serial.printf("[CFG] applied v=%u\n", (unsigned)new_ver);
    }
}

void reporter_flush(const DeviceConfig& cfg) {
    xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
    std::vector<CameraHourlyRecord> cam_snap = s_cam_buf;
    std::vector<BLEHourlyRecord>    ble_snap = s_ble_buf;
    xSemaphoreGive(s_buf_mutex);

    if (!cam_snap.empty()) {
        String body = build_camera_batch(cfg, cam_snap);
        if (post_json(cfg, "/api/v1/camera/events/batch", body) == 200) {
            xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
            s_cam_buf.clear();
            xSemaphoreGive(s_buf_mutex);
        }
    }
    if (!ble_snap.empty()) {
        String body = build_ble_batch(cfg, ble_snap);
        if (post_json(cfg, "/api/v1/events/batch", body) == 200) {
            xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
            s_ble_buf.clear();
            xSemaphoreGive(s_buf_mutex);
        }
    }
}
