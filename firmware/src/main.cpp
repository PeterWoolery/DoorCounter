// firmware/src/main.cpp
#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include "config.h"
#include "provisioning.h"
#include "camera.h"
#include "cv.h"
#include "cv_apply.h"
#include "ble_scanner.h"
#include "reporter.h"

// LED on GPIO2 (TimerCamera-F built-in LED) — verify against board schematic
// Factory reset: hold GPIO37 (BOOT button) for 5 seconds
#define LED_PIN       2
#define BUTTON_PIN   37
#define FACTORY_RESET_HOLD_MS 5000

#define CAM_FPS           5
#define CAM_INTERVAL_MS   (1000 / CAM_FPS)
#define REPORT_INTERVAL_S 3600
#define BOOT_REPORT_DELAY_S 60  // first report fires 60s after NTP sync

static DeviceConfig     g_cfg;
static CVState          g_cv;
static SemaphoreHandle_t s_cv_mutex = nullptr;

// cv_apply.h definitions — live here because they need g_cv + s_cv_mutex.
void cv_apply_tuning(const CVTuning& incoming) {
    if (!s_cv_mutex) return; // pre-init guard
    if (xSemaphoreTake(s_cv_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        g_cv.tuning = incoming;
        xSemaphoreGive(s_cv_mutex);
    } else {
        Serial.println("[CFG] apply skipped (mutex busy)");
    }
}

void cv_get_tuning(CVTuning& out) {
    out = CVTuning{};
    if (!s_cv_mutex) return;
    if (xSemaphoreTake(s_cv_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        out = g_cv.tuning;
        xSemaphoreGive(s_cv_mutex);
    } else {
        Serial.println("[CFG] get_tuning skipped (mutex busy)");
    }
}

// LED: simple on/off — blink patterns can be added later
static void led_set(bool on) { digitalWrite(LED_PIN, on ? HIGH : LOW); }

static void check_factory_reset() {
    if (digitalRead(BUTTON_PIN) != LOW) return;
    uint32_t held = millis();
    while (digitalRead(BUTTON_PIN) == LOW) {
        if (millis() - held >= FACTORY_RESET_HOLD_MS) {
            config_clear_wifi();
            ESP.restart();
        }
        delay(50);
    }
}

// Camera + CV task — runs on core 1 at 5 fps
static void task_camera(void*) {
    static uint8_t frame[CV_PIXELS];  // static: avoids 9KB on task stack
    while (true) {
        if (camera_capture_96(frame)) {
            if (xSemaphoreTake(s_cv_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                CVResult r = cv_process(g_cv, frame);
                if (r.entries_delta) Serial.printf("[CV] entry +%d (total %d)\n", r.entries_delta, g_cv.entries);
                if (r.exits_delta)   Serial.printf("[CV] exit  +%d (total %d)\n", r.exits_delta,  g_cv.exits);
                xSemaphoreGive(s_cv_mutex);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(CAM_INTERVAL_MS));
    }
}

// Hourly reporter task — runs on core 0
static void task_reporter(void*) {
    uint32_t last_report_ts = 0; // 0 = not initialized yet

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(10000)); // check every 10s

        uint32_t now = (uint32_t)(time(nullptr));
        if (now < 1700000000UL) continue; // NTP not synced

        // First valid timestamp — schedule boot report 60s from now
        if (last_report_ts == 0) {
            last_report_ts = now - (REPORT_INTERVAL_S - BOOT_REPORT_DELAY_S);
            continue;
        }

        if ((now - last_report_ts) < REPORT_INTERVAL_S) continue;

        uint32_t period_start = last_report_ts;
        uint32_t period_end   = now;
        last_report_ts = now;

        // Deinit BLE to free ~25KB heap for SSL handshakes
        ble_scanner_deinit();
        led_set(true); // on = uploading

        CameraHourlyRecord cam_rec;
        if (xSemaphoreTake(s_cv_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            cam_rec = {period_start, period_end, g_cv.entries, g_cv.exits};
            cv_reset_counts(g_cv);
            xSemaphoreGive(s_cv_mutex);
        } else {
            // Failed to acquire — skip this cycle, will report next hour
            ble_scanner_reinit();
            led_set(false);
            continue;
        }

        BLEHourlyRecord ble_rec = ble_scanner_collect(period_start, period_end);

        reporter_submit_camera(g_cfg, cam_rec);
        reporter_submit_ble(g_cfg, ble_rec);
        reporter_heartbeat(g_cfg, millis() / 1000, WiFi.RSSI());

        ble_scanner_reinit();
        led_set(false);
    }
}

void setup() {
    Serial.begin(115200);
    pinMode(LED_PIN, OUTPUT);
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    led_set(true); // on = booting

    if (!config_load(g_cfg)) {
        Serial.println("FATAL: device_id/location_id/hmac_secret not provisioned");
        while (true) { delay(500); led_set(!digitalRead(LED_PIN)); } // fast blink
    }

    // Connect to WiFi
    if (!config_has_wifi()) {
        provisioning_run();
        ESP.restart();
    }

    WiFi.begin(g_cfg.wifi_ssid.c_str(), g_cfg.wifi_pass.c_str());
    uint32_t wifi_start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - wifi_start < 15000) {
        check_factory_reset();
        delay(200);
    }

    if (WiFi.status() != WL_CONNECTED) {
        // Saved creds failed — re-provision
        provisioning_run();
        ESP.restart();
    }

    led_set(false); // off = connected

    // NTP sync (UTC)
    configTime(0, 0, "pool.ntp.org", "time.nist.gov");

    cv_init(g_cv);
    if (config_load_tuning(g_cv.tuning)) {
        Serial.printf("[CFG] tuning loaded from NVS, cfg_version=%u\n", g_cv.tuning.cfg_version);
    } else {
        Serial.println("[CFG] no persisted tuning, using defaults");
    }

    if (!camera_init()) {
        Serial.println("FATAL: camera init failed");
        while (true) delay(1000);
    }

    reporter_init();

    ble_scanner_start();

    // OTA update support
    ArduinoOTA.setHostname(g_cfg.device_id.c_str());
    ArduinoOTA.onStart([]() { ble_scanner_pause(); });
    ArduinoOTA.onEnd([]()   { ble_scanner_resume(); ESP.restart(); });
    ArduinoOTA.onError([](ota_error_t e) { ble_scanner_resume(); });
    ArduinoOTA.begin();

    s_cv_mutex = xSemaphoreCreateMutex();

    xTaskCreatePinnedToCore(task_camera,   "cam",  8192, nullptr, 2, nullptr, 1);
    xTaskCreatePinnedToCore(task_reporter, "rep",  8192, nullptr, 1, nullptr, 0);
}

void loop() {
    ArduinoOTA.handle();
    check_factory_reset();

    if (WiFi.status() != WL_CONNECTED) {
        led_set(true); // on = no WiFi
        WiFi.reconnect();
        delay(5000);
        if (WiFi.status() == WL_CONNECTED) {
            led_set(false);
            reporter_flush(g_cfg);
        }
    }
    delay(1000);
}
