// firmware/src/config.cpp
#include "config.h"
#include <Preferences.h>

static const char* NS = "doorcounter";

bool config_load(DeviceConfig& cfg) {
    Preferences prefs;
    prefs.begin(NS, true); // read-only

    cfg.device_id   = prefs.getString("device_id", "");
    cfg.location_id = prefs.getString("location_id", "");
    cfg.hmac_secret = prefs.getString("hmac_secret", "");
    cfg.wifi_ssid   = prefs.getString("wifi_ssid", "");
    cfg.wifi_pass   = prefs.getString("wifi_pass", "");
    cfg.line_offset = (uint8_t)prefs.getUInt("line_offset", 50);
    cfg.invert_dir  = prefs.getUInt("invert_dir", 0) != 0;
    cfg.ota_interval_s = prefs.getUInt("ota_interval", 21600);  // 6 h default

    prefs.end();

    return !cfg.device_id.isEmpty() &&
           !cfg.location_id.isEmpty() &&
           !cfg.hmac_secret.isEmpty();
}

bool config_save_wifi(const String& ssid, const String& pass) {
    Preferences prefs;
    prefs.begin(NS, false);
    size_t r1 = prefs.putString("wifi_ssid", ssid);
    size_t r2 = prefs.putString("wifi_pass", pass);
    prefs.end();
    return (r1 > 0) && (r2 > 0);
}

bool config_has_wifi() {
    Preferences prefs;
    prefs.begin(NS, true);
    String ssid = prefs.getString("wifi_ssid", "");
    prefs.end();
    return !ssid.isEmpty();
}

void config_clear_wifi() {
    Preferences prefs;
    prefs.begin(NS, false);
    prefs.remove("wifi_ssid");
    prefs.remove("wifi_pass");
    prefs.end();
}
