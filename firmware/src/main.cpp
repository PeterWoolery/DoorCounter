// firmware/src/main.cpp
#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include "config.h"
#include "provisioning.h"
#include "camera.h"
#include "cv.h"
#include "ble_scanner.h"
#include "reporter.h"
#include "event_log.h"
#include "net_guard.h"
#include "version.h"
#include "ota_updater.h"
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_ota_ops.h>

// LED on GPIO2 (TimerCamera-F built-in LED) — verify against board schematic
// Factory reset: hold GPIO37 (BOOT button) for 5 seconds
#define LED_PIN       2
#define BUTTON_PIN   37
#define FACTORY_RESET_HOLD_MS 5000

// BLE scanning disabled in production until the NimBLE-Arduino 1.4.2 timer
// race is resolved. Symptom: FreeRTOS timer task dispatches an
// os_callout_timer_cb whose callback fn is NULL, causing PC=0 fetch and
// Historical note: NimBLE-Arduino 1.4.2 had an init/fire race in its FreeRTOS
// callout porting layer that caused a NULL-fn dispatch (PC=0,
// InstrFetchProhibited) within ~1s of boot when the camera task starved the
// timer service. Fixed by upgrading to 2.x (see platformio.ini).
#define BLE_SCANNING_ENABLED 1

#define CAM_FPS           5
#define CAM_INTERVAL_MS   (1000 / CAM_FPS)
#define REPORT_INTERVAL_S 3600
#define BOOT_REPORT_DELAY_S 60  // first report fires 60s after NTP sync

static DeviceConfig     g_cfg;
static CVState          g_cv;
static SemaphoreHandle_t s_cv_mutex = nullptr;
static durable::Active s_active;
static SensingDiagnostics s_sensing;
static bool s_recovered = false, s_close_requested = false;

// Called with the CV lock. The journal transaction includes BOTH the immutable
// interval and the next active state; resetting RAM afterwards is crash-safe.
static bool close_camera_locked(const durable::Active& next) {
    bool ok;
    if (s_active.end > s_active.start) {
        CameraHourlyRecord rec{s_active.start,s_active.end,g_cv.entries,g_cv.exits};
        ok=reporter_close_camera(g_cfg,rec,next);
    } else {
        if(g_cv.entries || g_cv.exits)return false;
        ok=reporter_checkpoint(next);
    }
    if(ok) {cv_reset_counts(g_cv);s_active=next;}
    return ok;
}

static void led_set(bool on) { digitalWrite(LED_PIN, on ? HIGH : LOW); }

// Non-blocking-ish detection blink. Saves and restores the current LED state
// so it doesn't clobber upload/no-wifi indicators. Total duration: ~60ms per
// pulse + 80ms gap between pulses.
static void led_blink_pattern(int pulses) {
    bool prev = digitalRead(LED_PIN);
    for (int i = 0; i < pulses; i++) {
        led_set(true);
        vTaskDelay(pdMS_TO_TICKS(60));
        led_set(false);
        if (i < pulses - 1) vTaskDelay(pdMS_TO_TICKS(80));
    }
    led_set(prev);
}

static void check_factory_reset() {
    if (digitalRead(BUTTON_PIN) != LOW) return;
    uint32_t held = millis();
    while (digitalRead(BUTTON_PIN) == LOW) {
        if (millis() - held >= FACTORY_RESET_HOLD_MS) {
            event_log_write(EVT_REBOOT, REBOOT_FACTORY_RESET, 0);
            config_clear_wifi();
            ESP.restart();
        }
        delay(50);
        esp_task_wdt_reset();
    }
}

// Camera + CV task — runs on core 1 at 5 fps
static void task_camera(void*) {
    static uint8_t frame[CV_PIXELS];  // static: avoids 9KB on task stack
    int last_logged_track_id = 0;     // diagnostic: log each new track once
    uint32_t previous_utc=0,previous_ms=millis(),checkpoint_ms=millis(),retry_ms=millis()-1000;
    durable::Uptime uptime(millis());
    bool clock_ok=false;
    esp_task_wdt_add(nullptr);
    while (true) {
        bool captured=camera_capture_96(frame);
        {
            if (xSemaphoreTake(s_cv_mutex, portMAX_DELAY) == pdTRUE) {
                if(captured)++s_sensing.capture_successes;else ++s_sensing.capture_failures;
                uint32_t ms=millis(),now=time(nullptr);
                uint32_t uptime_s=uptime.seconds(ms);
                bool valid=durable::validUtc(now);
                bool jump=previous_utc && (!valid || !durable::continuous(previous_utc,now,(ms-previous_ms)/1000));
                if(jump) {++s_sensing.time_discontinuities;clock_ok=false;s_recovered=true;}
                previous_utc=valid?now:0;previous_ms=ms;
                bool ready=reporter_storage_ready();
                if(ready && (uint32_t)(ms-retry_ms)>=1000) {
                    retry_ms=ms;
                    if(s_recovered) {
                        // Close only to the last known sample/checkpoint, never
                        // across downtime or a wall-clock discontinuity.
                        durable::Active waiting{s_active.end+1,0,0,0};
                        if(close_camera_locked(waiting)) {cv_init(g_cv);s_recovered=false;s_close_requested=false;}
                    }
                    if(!s_recovered && valid && !s_active.end && now>=s_active.start) {
                        durable::Active next{now,now,0,0};
                        if(reporter_checkpoint(next)) {s_active=next;clock_ok=true;checkpoint_ms=ms;}
                    }
                    if(s_close_requested && !s_recovered && valid && now>s_active.start) {
                        durable::Active next{now,now,0,0};
                        if(close_camera_locked(next)) {s_close_requested=false;clock_ok=true;checkpoint_ms=ms;}
                    }
                }
                s_sensing.counting_enabled=ready && clock_ok && valid && !s_recovered && !s_close_requested;
                CVResult r{};
                if(captured && s_sensing.counting_enabled) {
                    r=cv_process(g_cv,frame,g_cfg.line_offset,g_cfg.invert_dir);
                    s_active.end=now;s_active.entries=g_cv.entries;s_active.exits=g_cv.exits;
                    ++s_sensing.samples_processed;s_sensing.last_sample_uptime_s=uptime_s;s_sensing.last_sample_utc=now;
                } else ++s_sensing.skipped_samples;
                if(s_sensing.counting_enabled && (uint32_t)(ms-checkpoint_ms)>=60000) {
                    checkpoint_ms=ms;
                    if(!reporter_checkpoint(s_active)) {++s_sensing.checkpoint_failures;s_sensing.counting_enabled=false;}
                }
                reporter_sensing(s_sensing);
                (void)last_logged_track_id;
                if (r.entries_delta) Serial.printf("[CV] entry +%d (total %d) first=%.1f min=%.1f max=%.1f last=%.1f dur=%d\n",
                    r.entries_delta, g_cv.entries,
                    r.fire_first_c, r.fire_min_c, r.fire_max_c, r.fire_last_c, r.fire_duration);
                if (r.exits_delta)   Serial.printf("[CV] exit  +%d (total %d) first=%.1f min=%.1f max=%.1f last=%.1f dur=%d\n",
                    r.exits_delta,  g_cv.exits,
                    r.fire_first_c, r.fire_min_c, r.fire_max_c, r.fire_last_c, r.fire_duration);
                xSemaphoreGive(s_cv_mutex);
                if (r.entries_delta) led_blink_pattern(1);
                if (r.exits_delta)   led_blink_pattern(2);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(CAM_INTERVAL_MS));
        esp_task_wdt_reset();
    }
}

static void ota_task(void*) {
    // Min 10s to avoid pathological fast loops if NVS is corrupted
    uint32_t interval_ms = g_cfg.ota_interval_s < 10 ? 10000UL : g_cfg.ota_interval_s * 1000UL;
    Serial.printf("[OTA] task started, interval=%u ms\n", (unsigned)interval_ms);
    for (;;) {
        if (WiFi.isConnected()) {
            Serial.println("[OTA] tick: WiFi connected, running check");
            ota_updater_check_and_apply();
        } else {
            Serial.printf("[OTA] tick: WiFi not connected (status=%d), skipping\n",
                          WiFi.status());
        }
        vTaskDelay(pdMS_TO_TICKS(interval_ms));
    }
}

// Hourly reporter task — runs on core 0
static void task_reporter(void*) {
    uint32_t report_ms=millis(),heartbeat_ms=millis(),flush_ms=millis();
    durable::Uptime uptime(millis());
    uint32_t ble_start=0;
    bool first_report=true,first_heartbeat=true;
    esp_task_wdt_add(nullptr);

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(10000)); // check every 10s
        esp_task_wdt_reset();

        uint32_t now = (uint32_t)(time(nullptr));
        uint32_t ms=millis();
        uptime.seconds(ms);
        if(durable::validUtc(now) && !ble_start) {
            ble_scanner_pause();ble_scanner_reset();ble_start=now;ble_scanner_resume();
            report_ms=ms;
            event_log_write(EVT_NTP_SYNC,(uint16_t)(ms/1000),0);
        }
        bool due=ble_start && (uint32_t)(ms-report_ms)>=(first_report?BOOT_REPORT_DELAY_S:REPORT_INTERVAL_S)*1000UL;
        if(!due) {
            if(WiFi.isConnected() && (uint32_t)(ms-flush_ms)>=60000) {flush_ms=ms;reporter_flush(g_cfg);}
            if(durable::validUtc(now) && (uint32_t)(ms-heartbeat_ms)>=(first_heartbeat?60:REPORT_INTERVAL_S)*1000UL) {
                heartbeat_ms=ms;first_heartbeat=false;reporter_heartbeat(g_cfg,uptime.seconds(millis()),WiFi.RSSI());
            }
            continue;
        }
        report_ms=ms;first_report=false;

        // Deinit BLE to free ~25KB heap for SSL handshakes
#if BLE_SCANNING_ENABLED
        ble_scanner_deinit();
#endif
        led_set(true); // on = uploading

        if (xSemaphoreTake(s_cv_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            s_close_requested=true;
            xSemaphoreGive(s_cv_mutex);
        } else {
            // Failed to acquire — skip this cycle, will report next hour
#if BLE_SCANNING_ENABLED
            ble_scanner_reinit();
#endif
            led_set(false);
            continue;
        }

#if !BLE_SCANNING_ENABLED
        BLEHourlyRecord ble_rec = {ble_start, now, 0, 0};
#else
        BLEHourlyRecord ble_rec = ble_scanner_collect(ble_start, now);
#endif

        if(durable::validUtc(now) && now>ble_start && reporter_submit_ble(g_cfg,ble_rec)) {
            ble_scanner_reset();ble_start=now;
        }
        reporter_flush(g_cfg);
        bool hb_ok = reporter_heartbeat(g_cfg, uptime.seconds(millis()), WiFi.RSSI());
        heartbeat_ms=millis();first_heartbeat=false;flush_ms=heartbeat_ms;

#if BLE_SCANNING_ENABLED
        ble_scanner_reinit();
#endif
        led_set(false);

        static uint8_t consecutive_misses = 0;
        // A WiFi outage is handled by net_guard. Rebooting here would lose
        // in-memory counts/queues without helping the unavailable network.
        if (hb_ok || !WiFi.isConnected()) {
            consecutive_misses = 0;
        } else {
            consecutive_misses++;
            event_log_write(EVT_HEARTBEAT_MISS, consecutive_misses, 0);
            Serial.printf("[WDG] heartbeat miss %u/6\n", consecutive_misses);
            if (consecutive_misses >= 6) {
                event_log_write(EVT_REBOOT, REBOOT_HEARTBEAT_MISS, 0);
                delay(200); // let NVS commit before reboot
                ESP.restart();
            }
        }
    }
}

void setup() {
    Serial.begin(115200);
    pinMode(LED_PIN, OUTPUT);
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    led_set(true); // on = booting

    // OTA rollback guard: if booted from a freshly-flashed OTA image while the
    // bootloader has rollback enabled, the image is PENDING_VERIFY and will be
    // rolled back on the next reboot unless we mark it valid. Harmless no-op
    // when rollback is disabled. Always log the running partition + state so
    // we can see post-OTA boot behavior on serial.
    {
        const esp_partition_t* running = esp_ota_get_running_partition();
        esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
        if (running) {
            esp_ota_get_state_partition(running, &state);
            Serial.printf("[BOOT] running partition '%s' (off=0x%x) state=%d fw=%s\n",
                          running->label, (unsigned)running->address,
                          (int)state, FW_VERSION);
        }
        if (state == ESP_OTA_IMG_PENDING_VERIFY) {
            esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
            Serial.printf("[BOOT] esp_ota_mark_app_valid_cancel_rollback: %s\n",
                          esp_err_to_name(e));
        }
    }

    event_log_init();
    event_log_write(EVT_BOOT, (uint16_t)esp_reset_reason(), 0);

    if (!config_load(g_cfg)) {
        Serial.println("FATAL: device_id/location_id/hmac_secret not provisioned");
        event_log_write(EVT_REBOOT, REBOOT_FATAL_CONFIG, 0);
        // Blink fast for 3s so a physically-present operator can see it,
        // then reboot so EVT_BOOT history on the next heartbeat surfaces
        // the failure — though in this case the device can't heartbeat
        // without config, so the real signal is the fast-blink-then-reboot
        // cycle visible on the LED.
        uint32_t t0 = millis();
        while (millis() - t0 < 3000) { led_set(!digitalRead(LED_PIN)); delay(100); }
        ESP.restart();
    }

    // Connect to WiFi
    if (!config_has_wifi()) {
        provisioning_run();
        event_log_write(EVT_REBOOT, REBOOT_WIFI_REPROV, 0);
        ESP.restart();
    }

    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(false); // net_guard owns retry timing
    WiFi.begin(g_cfg.wifi_ssid.c_str(), g_cfg.wifi_pass.c_str());
    uint32_t wifi_start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - wifi_start < 15000) {
        check_factory_reset();
        delay(200);
    }

    if (WiFi.status() != WL_CONNECTED) {
        // A router outage must not strand a configured device in setup mode.
        // Continue counting offline; offer setup between saved-network retries.
        Serial.println("[WiFi] boot connection failed; retrying in 30 minutes");
        event_log_write(EVT_WIFI_DOWN, 0xFF, 0);
    }

    // Boot connect happens before net_guard registers its WiFi event handler,
    // so the GOT_IP-driven DNS override there won't fire for this association.
    // Pin DNS now; net_guard re-applies it on every subsequent reconnect.
    if (WiFi.isConnected()) net_guard_pin_dns();

    net_guard_start(g_cfg);
    led_set(!net_guard_is_up()); // on while offline

    // NTP sync (UTC)
    configTime(0, 0, "pool.ntp.org", "time.nist.gov");

    cv_init(g_cv);

    if (!camera_init()) {
        Serial.println("FATAL: camera init failed");
        event_log_write(EVT_REBOOT, REBOOT_FATAL_CAMERA, 0);
        uint32_t t0 = millis();
        while (millis() - t0 < 3000) { led_set(!digitalRead(LED_PIN)); delay(100); }
        ESP.restart();
    }

    reporter_init(g_cfg);
    s_active=reporter_active();
    g_cv.entries=s_active.entries;g_cv.exits=s_active.exits;
    s_recovered=s_active.end!=0;

#if BLE_SCANNING_ENABLED
    ble_scanner_start();
#endif

    // OTA update support
    ArduinoOTA.setHostname(g_cfg.device_id.c_str());
#if !BLE_SCANNING_ENABLED
    ArduinoOTA.onStart([]() { });
#else
    ArduinoOTA.onStart([]() { ble_scanner_pause(); });
#endif
    ArduinoOTA.onEnd([]()   {
#if BLE_SCANNING_ENABLED
        ble_scanner_resume();
#endif
        event_log_write(EVT_REBOOT, REBOOT_OTA, 0);
        ESP.restart();
    });
#if !BLE_SCANNING_ENABLED
    ArduinoOTA.onError([](ota_error_t e) { });
#else
    ArduinoOTA.onError([](ota_error_t e) { ble_scanner_resume(); });
#endif
    ArduinoOTA.begin();

    s_cv_mutex = xSemaphoreCreateMutex();

    // Task watchdog: 30s timeout, panic on trigger so we reboot and log
    // via esp_reset_reason() in EVT_BOOT on the next boot.
    esp_task_wdt_init(30, /*panic=*/true);
    esp_task_wdt_add(nullptr); // subscribe the Arduino loopTask

    xTaskCreatePinnedToCore(task_camera,   "cam",  8192, nullptr, 2, nullptr, 1);
    xTaskCreatePinnedToCore(task_reporter, "rep",  8192, nullptr, 1, nullptr, 0);

    // static: ota_updater stores raw pointer; must outlive setup()
    static String s_ota_base = String("http://") + REPORTER_API_HOST_NAME + ":" + REPORTER_API_PORT;
    ota_updater_init(
        s_ota_base.c_str(),
        g_cfg.device_id.c_str(),
        g_cfg.hmac_secret.c_str(),
        g_cfg.ota_interval_s < 10 ? 10000UL : g_cfg.ota_interval_s * 1000UL
    );
    xTaskCreate(ota_task, "ota", 8192, nullptr, 1, nullptr);
}

void loop() {
    esp_task_wdt_reset();
    ArduinoOTA.handle();
    check_factory_reset();
    if (!provisioning_tick(g_cfg, net_guard_setup_available())) {
        net_guard_tick();
    }

    static bool s_was_up = true;
    bool up = net_guard_is_up();
    if (up != s_was_up) {
        led_set(!up); // LED on when NOT up
        // Reporter owns network flushes on a monotonic 60s retry cadence.
        s_was_up = up;
    }
    delay(200);
}
