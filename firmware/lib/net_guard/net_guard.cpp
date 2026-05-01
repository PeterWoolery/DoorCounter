// firmware/lib/net_guard/net_guard.cpp
#include "net_guard.h"

uint32_t net_guard_next_backoff_ms(uint32_t attempt) {
    if (attempt >= 6) return 60000;
    return 1000u * (1u << attempt);
}

#ifdef ARDUINO
#include "config.h"
#include <WiFi.h>
#include <Arduino.h>
#include <lwip/dns.h>
#include <esp_netif.h>
#include "event_log.h"

// Both lwIP's ip_addr_t and esp-netif's esp_ip_addr_t alias the same on-disk
// layout for IPv4, but the C++ types differ. Take the raw u32 to sidestep it.
static String fmt_v4(uint32_t addr_be) {
    if (addr_be == 0) return String("0.0.0.0");
    char b[16];
    snprintf(b, sizeof(b), "%u.%u.%u.%u",
        (unsigned)((addr_be >> 0)  & 0xFF),
        (unsigned)((addr_be >> 8)  & 0xFF),
        (unsigned)((addr_be >> 16) & 0xFF),
        (unsigned)((addr_be >> 24) & 0xFF));
    return String(b);
}

void net_guard_dump_dns(const char* tag) {
    const ip_addr_t* d0 = dns_getserver(0);
    const ip_addr_t* d1 = dns_getserver(1);
    Serial.printf("[DNS] %s lwip: %s , %s\n", tag,
        fmt_v4(d0 ? ip_2_ip4(d0)->addr : 0).c_str(),
        fmt_v4(d1 ? ip_2_ip4(d1)->addr : 0).c_str());

    esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta) {
        esp_netif_dns_info_t main_dns{}, backup_dns{};
        esp_netif_get_dns_info(sta, ESP_NETIF_DNS_MAIN,   &main_dns);
        esp_netif_get_dns_info(sta, ESP_NETIF_DNS_BACKUP, &backup_dns);
        Serial.printf("[DNS] %s netif: %s , %s\n", tag,
            fmt_v4(main_dns.ip.u_addr.ip4.addr).c_str(),
            fmt_v4(backup_dns.ip.u_addr.ip4.addr).c_str());
    } else {
        Serial.printf("[DNS] %s netif: <no STA handle>\n", tag);
    }
}

void net_guard_pin_dns() {
    ip_addr_t d1, d2;
    IP_ADDR4(&d1, 1, 1, 1, 1);
    IP_ADDR4(&d2, 8, 8, 8, 8);
    dns_setserver(0, &d1);
    dns_setserver(1, &d2);

    // Also push through the esp_netif layer. dns_setserver() writes the
    // global lwIP table directly; esp_netif_set_dns_info() is what the
    // DHCP client itself calls, so writing here prevents the next DHCP
    // event from silently overwriting our pin.
    esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta) {
        esp_netif_dns_info_t info{};
        IP_ADDR4(&info.ip, 1, 1, 1, 1);
        esp_netif_set_dns_info(sta, ESP_NETIF_DNS_MAIN, &info);
        IP_ADDR4(&info.ip, 8, 8, 8, 8);
        esp_netif_set_dns_info(sta, ESP_NETIF_DNS_BACKUP, &info);
    }
    net_guard_dump_dns("pinned");
}

// Shared with the WiFi event task. 32-bit aligned loads/stores are atomic on
// Xtensa; volatile suffices. Tick re-evaluates every loop iteration, so stale
// reads self-correct within ~200ms.
static const DeviceConfig* s_cfg = nullptr;
static volatile uint8_t    s_last_disconnect = 0;
static volatile bool       s_up = false;
static volatile uint32_t   s_attempts = 0;
static volatile uint32_t   s_next_retry_ms = 0;

static void on_wifi_event(WiFiEvent_t event, WiFiEventInfo_t info) {
    switch (event) {
        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            // Override DHCP-supplied DNS. Some routers return TC=1 for short
            // answers (forcing TCP fallback that lwIP can't follow), or hand
            // out an unreachable resolver. Pin to public resolvers so
            // hostByName() never depends on the local network's DNS quality.
            net_guard_pin_dns();
            s_up = true;
            s_attempts = 0;
            s_next_retry_ms = 0;
            event_log_write(EVT_WIFI_UP, (uint16_t)(int16_t)WiFi.RSSI(), 0);
            break;
        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
            s_up = false;
            s_last_disconnect = (uint8_t)info.wifi_sta_disconnected.reason;
            event_log_write(EVT_WIFI_DOWN, s_last_disconnect, 0);
            s_next_retry_ms = millis() + net_guard_next_backoff_ms(s_attempts);
            break;
        default: break;
    }
}

void net_guard_start(const DeviceConfig& cfg) {
    s_cfg = &cfg;
    // Seed s_up from the current WiFi state. setup()'s busy-wait on
    // WiFi.begin() can produce a STA_GOT_IP before onEvent() is registered;
    // without this seed, the first tick would force a spurious reconnect.
    if (WiFi.status() == WL_CONNECTED) s_up = true;
    WiFi.onEvent(on_wifi_event);
    WiFi.setAutoReconnect(false); // we drive reconnect ourselves
}

bool net_guard_is_up() { return s_up; }

uint8_t net_guard_last_disconnect_reason() { return s_last_disconnect; }

extern "C" void net_guard_tick() {
    // Watchdog against silent WiFi death: if we think we're up but the radio
    // disagrees, force the DOWN state so reconnect scheduling kicks in.
    if (s_up && WiFi.status() != WL_CONNECTED) {
        s_up = false;
        s_last_disconnect = 0xFF; // 0xFF = "silent death, no event"
        event_log_write(EVT_WIFI_DOWN, s_last_disconnect, 0);
        s_next_retry_ms = millis() + net_guard_next_backoff_ms(s_attempts);
    }

    if (s_up || s_cfg == nullptr) return;
    // Wrap-safe: signed difference handles the ~49.7-day millis() wrap. The
    // device is meant to run for months between reboots, so absolute compare
    // (millis() < s_next_retry_ms) would either tight-loop retries across the
    // wrap or stall them until millis() climbed back past an old high mark.
    if ((int32_t)(millis() - s_next_retry_ms) < 0) return;
    if (s_up) return;  // re-check after the timing gate — closes GOT_IP-vs-tick race
    s_attempts++;
    // WiFi.begin() alone re-associates cleanly; a prior WiFi.disconnect() call
    // synchronously emits STA_DISCONNECTED on the event task, which would
    // double-log EVT_WIFI_DOWN (reason=ASSOC_LEAVE) on every retry.
    WiFi.begin(s_cfg->wifi_ssid.c_str(), s_cfg->wifi_pass.c_str());
    s_next_retry_ms = millis() + net_guard_next_backoff_ms(s_attempts);
}
#endif
