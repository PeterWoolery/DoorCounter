// firmware/src/ble_scanner.h
#pragma once
#include <Arduino.h>
#include <vector>

struct BLEHourlyRecord {
    uint32_t period_start;
    uint32_t period_end;
    int unique_devices;
    int max_concurrent;
    int near_count;    // RSSI > -65 dBm
    int mid_count;     // RSSI -65 to -80 dBm
    int far_count;     // RSSI < -80 dBm
    std::vector<String> device_hashes; // SHA256(MAC) first 16 hex chars
};

// Start continuous passive BLE scan (call once at boot).
void ble_scanner_start();

// Pause/resume scan (lightweight — stack stays initialized).
void ble_scanner_pause();
void ble_scanner_resume();

// Full deinit/reinit — frees ~25KB NimBLE heap for SSL, then restarts scan.
void ble_scanner_deinit();
void ble_scanner_reinit();

// Snapshot without resetting. Pause/deinit scan before snapshot + durable enqueue
// and call reset ONLY after enqueue succeeds; failed storage retains observations.
BLEHourlyRecord ble_scanner_collect(uint32_t period_start, uint32_t period_end);
void ble_scanner_reset();
uint32_t ble_scanner_drops();
