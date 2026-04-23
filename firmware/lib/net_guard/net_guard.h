// firmware/lib/net_guard/net_guard.h
#pragma once
#include <stdint.h>

// Exponential backoff: 1s, 2s, 4s, 8s, 16s, 32s, 60s, 60s, ...
// attempt 0 -> 1000ms, clamped at 60000ms.
uint32_t net_guard_next_backoff_ms(uint32_t attempt);

#ifdef ARDUINO
struct DeviceConfig;  // forward-decl; only net_guard_start needs the full type

// Registers WiFi.onEvent() handler and starts auto-reconnect loop.
// Must be called once after WiFi.begin() succeeds.
void net_guard_start(const DeviceConfig& cfg);

// True iff WiFi is currently associated with IP.
bool net_guard_is_up();

// Last disconnect reason code from WIFI_EVENT_STA_DISCONNECTED (0 = none).
uint8_t net_guard_last_disconnect_reason();

// Non-blocking tick called from loop(); kicks reconnect if due.
extern "C" void net_guard_tick();
#endif
