// firmware/lib/event_log/event_log.cpp
#include "event_log.h"
#include <string.h>
#include <stdio.h>

#ifdef ARDUINO
  #include <Arduino.h>
  #include <Preferences.h>
  #include <time.h>
  #include <freertos/FreeRTOS.h>
  #include <freertos/semphr.h>
  static Preferences s_prefs;
  static const char* NVS_NS   = "evlog";
  static bool s_ok = false;
  static SemaphoreHandle_t s_mutex = nullptr;
  static uint32_t g_head = 0;  // next write slot (0..31), RAM-only
  static uint32_t g_cnt  = 0;  // total writes since boot scan, RAM-only
  static constexpr time_t NTP_SYNC_THRESHOLD = 1700000000; // 2023-11-14
#else
  // Native build: in-memory stub
  #include <cstdint>
  static uint8_t  g_slots[32 * 32];
  static uint32_t g_head = 0;
  static uint32_t g_cnt  = 0;
  extern "C" void event_log_test_reset() {
      memset(g_slots, 0, sizeof(g_slots));
      g_head = 0;
      g_cnt  = 0;
  }
  extern "C" void event_log_test_simulate_reboot() {
      // Simulate device reboot: clear in-RAM state, keep persistent slots.
      g_head = 0;
      g_cnt  = 0;
  }
#endif

static const size_t SLOTS     = 32;
static const size_t SLOT_SIZE = sizeof(EventLogEntry);

uint16_t event_log_path_hash(const char* path) {
    // fnv1a-16 (fold 32-bit fnv1a down to 16 bits)
    uint32_t h = 0x811c9dc5u;
    while (*path) { h ^= (uint8_t)*path++; h *= 0x01000193u; }
    return (uint16_t)((h >> 16) ^ (h & 0xFFFF));
}

static void slot_write(size_t idx, const EventLogEntry& e) {
#ifdef ARDUINO
    char key[8]; snprintf(key, sizeof(key), "s%u", (unsigned)idx);
    s_prefs.putBytes(key, &e, SLOT_SIZE);
#else
    memcpy(&g_slots[idx * SLOT_SIZE], &e, SLOT_SIZE);
#endif
}

static bool slot_read(size_t idx, EventLogEntry& e) {
#ifdef ARDUINO
    char key[8]; snprintf(key, sizeof(key), "s%u", (unsigned)idx);
    size_t n = s_prefs.getBytes(key, &e, SLOT_SIZE);
    return n == SLOT_SIZE;
#else
    memcpy(&e, &g_slots[idx * SLOT_SIZE], SLOT_SIZE);
    return true;
#endif
}

void event_log_init() {
#ifdef ARDUINO
    if (s_mutex == nullptr) {
        s_mutex = xSemaphoreCreateMutex();
    }
    s_ok = s_prefs.begin(NVS_NS, /*readOnly=*/false);
    if (!s_ok) {
        Serial.println("[evlog] NVS begin failed");
        return;
    }
#endif
    // Scan all 32 slots; locate the one with the largest seq.
    // Empty log: every slot tag == 0 (not a valid EventLogTag, which starts at 1).
    uint32_t max_seq = 0;
    int      max_idx = -1;
    bool     any_valid = false;
    for (size_t i = 0; i < SLOTS; i++) {
        EventLogEntry e = {};
        if (!slot_read(i, e)) continue;
        if (e.tag == 0) continue;
        any_valid = true;
        if (max_idx < 0 || e.seq >= max_seq) {
            max_seq = e.seq;
            max_idx = (int)i;
        }
    }
    if (any_valid) {
        g_head = (uint32_t)((max_idx + 1) % SLOTS);
        g_cnt  = max_seq + 1;
    } else {
        g_head = 0;
        g_cnt  = 0;
    }
}

void event_log_write(EventLogTag tag, uint16_t data0, uint16_t data1) {
#ifdef ARDUINO
    if (!s_ok) return;
    // Bounded wait: skip on contention rather than stall the calling task.
    // This matters because event_log_write runs from the WiFi event task
    // (priority 23); blocking it on a 10-100ms NVS write can overflow the
    // event queue. Diagnostic loss is preferable to dropped WiFi events.
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return;
    EventLogEntry e = {};
    time_t now = time(nullptr);
    e.ts_unix  = (now > NTP_SYNC_THRESHOLD) ? (uint32_t)now : 0;
    e.uptime_s = (uint32_t)(millis() / 1000);
    e.tag   = (uint8_t)tag;
    e.data0 = data0;
    e.data1 = data1;
    e.seq   = g_cnt;
    slot_write(g_head % SLOTS, e);
    g_head = (g_head + 1) % SLOTS;
    g_cnt  = g_cnt + 1;
    if (s_mutex) xSemaphoreGive(s_mutex);
#else
    EventLogEntry e = {};
    e.ts_unix  = 0;
    e.uptime_s = 0;
    e.tag   = (uint8_t)tag;
    e.data0 = data0;
    e.data1 = data1;
    e.seq   = g_cnt;
    slot_write(g_head % SLOTS, e);
    g_head = (g_head + 1) % SLOTS;
    g_cnt  = g_cnt + 1;
#endif
}

size_t event_log_read_recent(EventLogEntry* out, size_t max_entries) {
#ifdef ARDUINO
    if (!s_ok) return 0;
    // Bounded wait to match event_log_write. Reads are slower (32 NVS gets),
    // but returning 0 entries under contention beats blocking the caller.
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return 0;
#endif
    uint32_t head = g_head;
    uint32_t cnt  = g_cnt;
    size_t available = (cnt < SLOTS) ? (size_t)cnt : SLOTS;
    size_t n = (max_entries < available) ? max_entries : available;
    for (size_t i = 0; i < n; i++) {
        // newest is at (head - 1), then (head - 2), ... modulo SLOTS
        size_t idx = (head + SLOTS - 1 - i) % SLOTS;
        slot_read(idx, out[i]);
    }
#ifdef ARDUINO
    if (s_mutex) xSemaphoreGive(s_mutex);
#endif
    return n;
}
