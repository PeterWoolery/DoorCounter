// firmware/src/provisioning.h
#pragma once
#include <stdint.h>

// Start WiFi captive portal AP and block until user submits credentials
// or timeout_ms elapses. Returns true if WiFi credentials were saved.
bool provisioning_run(uint32_t timeout_ms = 5 * 60 * 1000);

struct DeviceConfig;
// Service the non-blocking recovery portal; returns whether it is still open.
// Run net_guard_tick only when false, so a form submission crossing the retry
// deadline cannot race a saved-network attempt while the portal is active.
bool provisioning_tick(DeviceConfig& cfg, bool available);
