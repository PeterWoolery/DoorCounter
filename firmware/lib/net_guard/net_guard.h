// firmware/lib/net_guard/net_guard.h
#pragma once
#include <stdint.h>

// Short-dropout backoff: 1s, 2s, 4s, 8s, 16s, 32s, then every 30 minutes.
// A successful connection resets the attempt counter.
uint32_t net_guard_next_backoff_ms(uint32_t attempt);

// Setup is available between long retries, after a 15s association window.
bool net_guard_portal_allowed(uint32_t now, uint32_t next_retry,
                              uint32_t attempt_started, uint32_t attempts);

#ifdef ARDUINO
struct DeviceConfig;  // forward-decl; only net_guard_start needs the full type

// Registers WiFi.onEvent() handler and starts auto-reconnect loop.
// Call once after the initial WiFi.begin() attempt, even if it failed.
// An offline start schedules the next attempt in 30 minutes.
void net_guard_start(const DeviceConfig& cfg);

// True iff WiFi is currently associated with IP.
bool net_guard_is_up();
bool net_guard_setup_available();

// Last disconnect reason code from WIFI_EVENT_STA_DISCONNECTED (0 = none).
uint8_t net_guard_last_disconnect_reason();

// Non-blocking tick called from loop(); kicks reconnect if due.
extern "C" void net_guard_tick();

// Override DHCP-supplied DNS with public resolvers (1.1.1.1, 8.8.8.8).
// Idempotent; safe to call repeatedly. net_guard re-applies on every GOT_IP,
// but main.cpp must call it once for the boot association (which completes
// before net_guard_start() registers its event handler).
void net_guard_pin_dns();

// Diagnostic: print current DNS table state from both lwIP and esp_netif.
void net_guard_dump_dns(const char* tag);
#endif
