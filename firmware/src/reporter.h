// firmware/src/reporter.h
#pragma once
#include <Arduino.h>
#include "config.h"
#include "ble_scanner.h"
#include "durable.h"

struct CameraHourlyRecord {
    uint32_t period_start;
    uint32_t period_end;
    int entries;
    int exits;
};

static const char*  REPORTER_API_HOST_NAME  = "logs.research.bike";
static const uint16_t REPORTER_API_PORT     = 80;
// Hardcoded fallback used when DNS fails (some customer networks intercept
// :53 with a transparent proxy that mangles responses). Update if the
// server's IP changes — but a successful hostByName() always wins over this.
static const char*  REPORTER_API_FALLBACK_IP = "5.78.114.131";

void reporter_init(const DeviceConfig& cfg);
bool reporter_checkpoint(const durable::Active& active);
durable::Active reporter_active();
bool reporter_storage_ready();
bool reporter_close_camera(const DeviceConfig& cfg, const CameraHourlyRecord& rec,
                           const durable::Active& next);
bool reporter_submit_ble(const DeviceConfig& cfg, const BLEHourlyRecord& rec);
struct SensingDiagnostics {
    uint32_t capture_successes = 0, capture_failures = 0, samples_processed = 0;
    uint32_t last_sample_uptime_s = 0, skipped_samples = 0;
    uint32_t last_sample_utc = 0;
    uint32_t time_discontinuities = 0, checkpoint_failures = 0;
    bool counting_enabled = false;
};
void reporter_sensing(const SensingDiagnostics& diagnostics);
bool reporter_heartbeat(const DeviceConfig& cfg, uint32_t uptime_s, int wifi_rssi);
void reporter_flush(const DeviceConfig& cfg);
