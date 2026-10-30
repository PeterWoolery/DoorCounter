// firmware/src/provisioning.cpp
#include "provisioning.h"
#include "config.h"
#include <WiFiManager.h>

bool provisioning_tick(DeviceConfig& cfg, bool available) {
    static WiFiManager wm;
    static bool initialized = false;
    if (!initialized) {
        wm.setTitle("DoorCounter Setup");
        wm.setConfigPortalBlocking(false);
        wm.setConfigPortalTimeout(0); // net_guard controls the retry deadline
        wm.setWiFiAutoReconnect(false);
        wm.setConnectRetries(1);
        wm.setSaveConnectTimeout(15); // stay within the 30s loop watchdog
        wm.setSaveConfigCallback([&cfg]() {
            // WiFiManager calls this only after the submitted network connects.
            String ssid = wm.getWiFiSSID();
            String pass = wm.getWiFiPass();
            if (config_save_wifi(ssid, pass)) {
                cfg.wifi_ssid = ssid;
                cfg.wifi_pass = pass;
                Serial.println("[WiFi] replacement credentials saved");
            } else {
                Serial.println("[WiFi] ERROR: could not persist replacement credentials");
            }
        });
        initialized = true;
    }
    if (!available || WiFi.isConnected()) {
        if (wm.getConfigPortalActive()) wm.stopConfigPortal();
        return false;
    }
    if (!wm.getConfigPortalActive()) {
        Serial.println("[WiFi] opening DoorCounter-Setup until next retry");
        wm.startConfigPortal("DoorCounter-Setup");
    }
    wm.process();
    return wm.getConfigPortalActive();
}

bool provisioning_run(uint32_t timeout_ms) {
    WiFiManager wm;
    wm.setConfigPortalTimeout(timeout_ms / 1000);
    wm.setTitle("DoorCounter Setup");
    wm.setCustomHeadElement(
        "<style>"
        "body{font-family:sans-serif;max-width:400px;margin:40px auto;padding:0 16px}"
        "h1{font-size:1.2em;color:#333}"
        "p{color:#666;font-size:.9em}"
        "</style>"
    );

    bool connected = wm.startConfigPortal("DoorCounter-Setup");

    if (connected) {
        config_save_wifi(wm.getWiFiSSID(), wm.getWiFiPass());
    }
    return connected;
}
