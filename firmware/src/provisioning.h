// firmware/src/provisioning.h
#pragma once
#include <stdint.h>

// Start WiFi captive portal AP and block until user submits credentials
// or timeout_ms elapses. Returns true if WiFi credentials were saved.
bool provisioning_run(uint32_t timeout_ms = 5 * 60 * 1000);
