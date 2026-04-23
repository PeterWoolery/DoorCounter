// firmware/src/reporter.cpp
#include "reporter.h"
#include "hmac.h"
#include "event_log.h"
#include "net_guard.h"
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <vector>
#include <time.h>
#include <freertos/semphr.h>
#include <esp_task_wdt.h>
#include <esp_system.h>
#include <esp_heap_caps.h>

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

static bool post_json_once(const DeviceConfig& cfg, const char* path, const String& body) {
    uint32_t ts  = now_ts();
    if (ts < 1700000000UL) return false;
    String   sig = hmac_sign(cfg.hmac_secret, "POST", path, ts, body);
    if (sig.isEmpty()) return false;

    HTTPClient http;
    String url = String(REPORTER_API_HOST) + path;
    http.begin(url);
    http.setConnectTimeout(5000);   // DNS + TCP connect
    http.setTimeout(10000);         // per-transaction response timeout
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-Id",  cfg.device_id);
    http.addHeader("X-Timestamp",  String(ts));
    http.addHeader("X-Signature",  sig);

    uint32_t t0 = millis();
    int code = http.POST(body);
    uint32_t elapsed = millis() - t0;
    http.end();
    uint16_t phash = event_log_path_hash(path);
    Serial.printf("[HTTP] POST %s -> %d (%u ms)\n", url.c_str(), code, (unsigned)elapsed);
    if (code == 200) {
        event_log_write(EVT_HTTP_OK, phash, (uint16_t)((elapsed > 65535) ? 65535 : elapsed));
        return true;
    }
    event_log_write(EVT_HTTP_FAIL, phash, (uint16_t)code);
    return false;
}

static bool post_json(const DeviceConfig& cfg, const char* path, const String& body) {
    // 3 attempts. Worst case per call: 3 × (5s connect + 10s response) + 0 + 2 + 5 = 52s.
    // TWDT is fed before the backoff delay and before each attempt so the 30s
    // timeout doesn't fire mid-sequence.
    static const uint16_t DELAYS_MS[] = { 0, 2000, 5000 };
    for (int i = 0; i < 3; i++) {
        esp_task_wdt_reset();
        if (DELAYS_MS[i]) vTaskDelay(pdMS_TO_TICKS(DELAYS_MS[i]));
        esp_task_wdt_reset();
        if (post_json_once(cfg, path, body)) return true;
    }
    return false;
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
    if (!post_json(cfg, "/api/v1/camera/events/batch", body)) {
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
    if (!post_json(cfg, "/api/v1/events/batch", body)) {
        xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
        s_ble_buf = batch; // re-buffer the whole capped batch
        xSemaphoreGive(s_buf_mutex);
    }
}

bool reporter_heartbeat(const DeviceConfig& cfg, uint32_t uptime_s, int wifi_rssi) {
    JsonDocument doc;
    doc["device_id"]         = cfg.device_id;
    doc["firmware_version"]  = "1.1.0";
    doc["free_storage_pct"]  = 100;
    doc["wifi_rssi"]         = wifi_rssi;
    doc["pending_records"]   = (int)(s_cam_buf.size() + s_ble_buf.size());
    doc["uptime_seconds"]    = uptime_s;

    // Diagnostics (new in 1.1.0)
    doc["reset_reason"]         = (int)esp_reset_reason();
    doc["heap_free"]            = (int)esp_get_free_heap_size();
    doc["heap_min_free"]        = (int)esp_get_minimum_free_heap_size();
    doc["last_disconnect_code"] = (int)net_guard_last_disconnect_reason();

    // Last 8 event-log entries, newest first
    EventLogEntry recent[8];
    size_t n = event_log_read_recent(recent, 8);
    JsonArray evs = doc["recent_events"].to<JsonArray>();
    for (size_t i = 0; i < n; i++) {
        JsonObject e = evs.add<JsonObject>();
        e["t"]  = recent[i].tag;
        e["d0"] = recent[i].data0;
        e["d1"] = recent[i].data1;
        e["ts"] = recent[i].ts_unix;
        e["up"] = recent[i].uptime_s;
    }

    String body; serializeJson(doc, body);
    return post_json(cfg, "/api/v1/heartbeat", body);
}

void reporter_flush(const DeviceConfig& cfg) {
    xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
    std::vector<CameraHourlyRecord> cam_snap = s_cam_buf;
    std::vector<BLEHourlyRecord>    ble_snap = s_ble_buf;
    xSemaphoreGive(s_buf_mutex);

    if (!cam_snap.empty()) {
        String body = build_camera_batch(cfg, cam_snap);
        if (post_json(cfg, "/api/v1/camera/events/batch", body)) {
            xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
            s_cam_buf.clear();
            xSemaphoreGive(s_buf_mutex);
        }
    }
    if (!ble_snap.empty()) {
        String body = build_ble_batch(cfg, ble_snap);
        if (post_json(cfg, "/api/v1/events/batch", body)) {
            xSemaphoreTake(s_buf_mutex, portMAX_DELAY);
            s_ble_buf.clear();
            xSemaphoreGive(s_buf_mutex);
        }
    }
}
