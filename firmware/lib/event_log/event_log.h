// firmware/lib/event_log/event_log.h
#pragma once
#include <stdint.h>
#include <stddef.h>

enum EventLogTag : uint8_t {
    EVT_BOOT           = 1,  // data0 = esp_reset_reason() value
    EVT_WIFI_UP        = 2,  // data0 = rssi (signed, cast)
    EVT_WIFI_DOWN      = 3,  // data0 = disconnect reason code
    EVT_HTTP_OK        = 4,  // data0 = path hash (fnv1a16), data1 = elapsed_ms
    EVT_HTTP_FAIL      = 5,  // data0 = path hash, data1 = (http_code or negative errno)
    EVT_HEARTBEAT_MISS = 6,  // data0 = consecutive miss count
    EVT_NTP_SYNC       = 7,  // data0 = seconds since boot
    EVT_REBOOT         = 8,  // data0 = reason enum (defined below)
};

enum RebootReason : uint8_t {
    REBOOT_HEARTBEAT_MISS = 1,
    REBOOT_FACTORY_RESET  = 2,
    REBOOT_OTA            = 3,
    REBOOT_WIFI_REPROV    = 4,
    REBOOT_FATAL_CONFIG   = 5,
    REBOOT_FATAL_CAMERA   = 6,
};

struct EventLogEntry {
    uint32_t ts_unix;     // 0 if NTP not synced yet; fall back to millis/1000
    uint32_t uptime_s;    // millis()/1000 at log time
    uint16_t data0;
    uint16_t data1;
    uint8_t  tag;         // EventLogTag
    uint32_t seq;         // widened; survives multi-year event rates
    uint8_t  _pad[15];    // pad to 32 bytes for fixed slot size
} __attribute__((packed));
static_assert(sizeof(EventLogEntry) == 32, "EventLogEntry must be 32 bytes");

// NVS-backed 32-slot ring buffer. Safe to call before NTP sync.
// Call exactly once from application setup, before any task writes events.
void event_log_init();

// Safe to call from any FreeRTOS task after event_log_init().
// Bounded mutex wait (~50ms) — will silently skip on contention rather than
// block the calling task. Acceptable for diagnostic logging.
void event_log_write(EventLogTag tag, uint16_t data0 = 0, uint16_t data1 = 0);

// Same bounded-wait contract as event_log_write: returns 0 on mutex timeout.
size_t event_log_read_recent(EventLogEntry* out, size_t max_entries);
uint16_t event_log_path_hash(const char* path);  // fnv1a16 — exposed for tests
