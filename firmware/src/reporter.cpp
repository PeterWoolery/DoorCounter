#include "reporter.h"
#include "hmac.h"
#include "event_log.h"
#include "net_guard.h"
#include "version.h"
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <SPIFFS.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <freertos/semphr.h>
#include <esp_task_wdt.h>
#include <esp_system.h>

namespace {
class FlashStorage : public durable::Storage {
public:
    bool mounted = false;
    const char* path(int bank) { return bank ? "/dc-journal-1" : "/dc-journal-0"; }
    bool read(int bank, std::vector<uint8_t>& bytes) override {
        if (!mounted) return false;
        if (!SPIFFS.exists(path(bank))) return true;
        File f = SPIFFS.open(path(bank), FILE_READ);
        if (!f || f.size() > durable::BANK_LIMIT) return false;
        bytes.resize(f.size());
        return f.read(bytes.data(), bytes.size()) == bytes.size();
    }
    bool write(int bank, const std::vector<uint8_t>& bytes, bool append) override {
        if (!mounted) return false;
        String name = String("/spiffs") + path(bank);
        int fd = ::open(name.c_str(), O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0600);
        if (fd < 0) return false;
        ssize_t n = ::write(fd, bytes.data(), bytes.size());
        bool ok = n == (ssize_t)bytes.size() && ::fsync(fd) == 0;
        if (::close(fd) != 0) ok = false;
        return ok;
    }
} flash;
durable::Journal journal(flash);
SemaphoreHandle_t state_mutex = nullptr, io_mutex = nullptr;
SensingDiagnostics sensing;
struct Lock {
    SemaphoreHandle_t mutex;
    explicit Lock(SemaphoreHandle_t m) : mutex(m) { xSemaphoreTake(mutex, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex); }
};
IPAddress cached_api_ip;
// Keep the URL's real host for HTTPClient's generated Host header while routing
// the socket through the resolved/cache/fallback IP. Host is a reserved header
// in HTTPClient and cannot reliably be overridden with addHeader().
class PinnedClient : public WiFiClient {
    IPAddress ip_;
public:
    explicit PinnedClient(IPAddress ip) : ip_(ip) {}
    int connect(const char*, uint16_t port) override {
        return WiFiClient::connect(ip_,port,5000);
    }
    int connect(const char*, uint16_t port, int32_t timeout) override {
        return WiFiClient::connect(ip_,port,timeout);
    }
};
class HTTPAckSource : public durable::AckSource {
    WiFiClient& client_;
    uint32_t started_=millis();
public:
    explicit HTTPAckSource(WiFiClient& client) : client_(client) {}
    int readByte() override {
        for(;;) {
            if(uint32_t(millis()-started_)>=10000)return ERROR;
            int available=client_.available();
            if(available<0)return ERROR;
            if(available>0) {int c=client_.read();return c>=0?c:ERROR;}
            if(!client_.connected())return END;
            vTaskDelay(1);
        }
    }
};
bool resolve_api_ip(IPAddress& out) {
    if (WiFi.hostByName(REPORTER_API_HOST_NAME, out)) { cached_api_ip=out; return true; }
    net_guard_dump_dns("on-fail"); net_guard_pin_dns();
    if ((uint32_t)cached_api_ip != 0) { out=cached_api_ip; return true; }
    return out.fromString(REPORTER_API_FALLBACK_IP);
}
bool post_once(const DeviceConfig& cfg, const char* path, const String& body, bool batch) {
    uint32_t ts = time(nullptr);
    if (!WiFi.isConnected() || !durable::validUtc(ts)) return false;
    String sig=hmac_sign(cfg.hmac_secret,"POST",path,ts,body);
    IPAddress ip;
    if (sig.isEmpty() || !resolve_api_ip(ip)) return false;
    PinnedClient client(ip);
    HTTPClient http;
    String url=String("http://")+REPORTER_API_HOST_NAME+":"+REPORTER_API_PORT+path;
    if (!http.begin(client,url)) return false;
    http.setConnectTimeout(5000); http.setTimeout(10000);
    const char* response_headers[]={"Content-Length","Transfer-Encoding"};
    http.collectHeaders(response_headers,2);
    http.addHeader("Content-Type","application/json");
    http.addHeader("X-Device-Id",cfg.device_id);
    http.addHeader("X-Timestamp",String(ts));
    http.addHeader("X-Signature",sig);
    uint32_t started=millis();
    int code=http.POST(body);
    bool ok=false;
    // Arduino 2.0.14 writeToStream() neither validates the final chunk trailer
    // terminator nor bounds idle body waits. Its supported raw stream API lets
    // us enforce complete framing, a decoded-body cap and a total read deadline.
    if (code==200) {
        esp_task_wdt_reset();
        WiFiClient* stream=http.getStreamPtr();
        std::string response;
        bool complete=false;
        if(stream) {
            HTTPAckSource source(*stream);
            complete=durable::readAckBody(source,http.getSize(),
                http.header("Content-Length").c_str(),http.header("Transfer-Encoding").c_str(),response);
        }
        JsonDocument doc;
        bool parsed=complete && durable::singleJsonObject(response) &&
            !deserializeJson(doc,response.c_str(),response.size());
        ok=durable::compatibleAck(code,parsed,
            doc["status"].is<const char*>() && String(doc["status"].as<const char*>())=="ok",
            doc["accepted"].is<int>(),doc["accepted"].as<int>(),batch);
    }
    http.end();
    uint32_t elapsed=millis()-started;
    event_log_write(ok?EVT_HTTP_OK:EVT_HTTP_FAIL,event_log_path_hash(path),
        ok?(uint16_t)(elapsed>65535?65535:elapsed):(uint16_t)code);
    return ok;
}
bool post_json(const DeviceConfig& cfg,const char* path,const String& body,bool batch) {
    static const uint16_t delays[]={0,2000,5000};
    for (int i=0;i<3;++i) {
        esp_task_wdt_reset();
        if(delays[i])vTaskDelay(pdMS_TO_TICKS(delays[i]));
        esp_task_wdt_reset();
        if(post_once(cfg,path,body,batch))return true;
    }
    return false;
}
String camera_body(const DeviceConfig& cfg,const CameraHourlyRecord& r) {
    JsonDocument doc;doc["location_id"]=cfg.location_id;
    JsonObject o=doc["records"].to<JsonArray>().add<JsonObject>();
    o["period_start"]=r.period_start;o["period_end"]=r.period_end;
    o["entries"]=r.entries;o["exits"]=r.exits;
    String out;serializeJson(doc,out);return out;
}
String ble_body(const DeviceConfig& cfg,const BLEHourlyRecord& r) {
    JsonDocument doc;doc["device_id"]=cfg.device_id;doc["location_id"]=cfg.location_id;
    JsonObject o=doc["records"].to<JsonArray>().add<JsonObject>();
    o["period_start"]=r.period_start;o["period_end"]=r.period_end;
    o["unique_devices"]=r.unique_devices;o["max_concurrent"]=r.max_concurrent;
    o["near_count"]=r.near_count;o["mid_count"]=r.mid_count;o["far_count"]=r.far_count;
    if(!r.device_hashes.empty()) {auto hashes=o["device_hashes"].to<JsonArray>();for(const auto& h:r.device_hashes)hashes.add(h);}
    String out;serializeJson(doc,out);return out;
}
}

void reporter_init(const DeviceConfig& cfg) {
    state_mutex=xSemaphoreCreateMutex();io_mutex=xSemaphoreCreateMutex();
    flash.mounted=SPIFFS.begin(false); // Never format an unmountable journal.
    bool ok=journal.open(std::string(cfg.device_id.c_str())+"/"+cfg.location_id.c_str());
    Serial.printf("[JOURNAL] ready=%d pending=%u storage_failures=%u\n",ok,(unsigned)journal.records().size(),journal.storageFailures);
}
bool reporter_storage_ready() { Lock l(state_mutex);return journal.ready(); }
durable::Active reporter_active() { Lock l(state_mutex);return journal.active(); }
bool reporter_checkpoint(const durable::Active& a) { Lock l(state_mutex);return journal.checkpoint(a); }
void reporter_sensing(const SensingDiagnostics& d) { Lock l(state_mutex);sensing=d; }
bool reporter_close_camera(const DeviceConfig& cfg,const CameraHourlyRecord& r,const durable::Active& next) {
    String body=camera_body(cfg,r);Lock l(state_mutex);
    return journal.close({0,r.period_start,r.period_end,body.c_str()},next);
}
bool reporter_submit_ble(const DeviceConfig& cfg,const BLEHourlyRecord& r) {
    String body=ble_body(cfg,r);Lock l(state_mutex);
    return journal.enqueue({1,r.period_start,r.period_end,body.c_str()});
}
void reporter_flush(const DeviceConfig& cfg) {
    // Only this I/O owner can retire a head. Enqueue/checkpoint hold the short
    // state lock, never a network lock, so camera sampling continues during POST.
    Lock io(io_mutex);
    for(size_t i=0;i<durable::QUEUE_LIMIT;++i) {
        durable::Record r;
        { Lock l(state_mutex);if(!journal.ready()||journal.records().empty())break;r=journal.records().front(); }
        const char* path=r.stream?"/api/v1/events/batch":"/api/v1/camera/events/batch";
        if(!post_json(cfg,path,String(r.body.c_str()),true))break;
        { Lock l(state_mutex);if(!journal.ack())break; }
    }
}
bool reporter_heartbeat(const DeviceConfig& cfg,uint32_t uptime_s,int wifi_rssi) {
    JsonDocument doc;
    doc["device_id"]=cfg.device_id;doc["firmware_version"]=FW_VERSION;
    doc["wifi_rssi"]=wifi_rssi;doc["uptime_seconds"]=uptime_s;
    if(flash.mounted && SPIFFS.totalBytes())doc["free_storage_pct"]=100*(SPIFFS.totalBytes()-SPIFFS.usedBytes())/SPIFFS.totalBytes();
    else doc["free_storage_pct"]=nullptr;
    {
        Lock l(state_mutex);uint32_t cam=0,ble=0,oldest=0;
        bool ready=journal.ready();
        for(const auto& r:journal.records()) {if(r.stream)++ble;else ++cam;if(!oldest||r.start<oldest)oldest=r.start;}
        uint32_t now=time(nullptr);
        if(ready) {
            doc["pending_records"]=cam+ble;doc["pending_camera_records"]=cam;doc["pending_ble_records"]=ble;
            doc["queue_live_bytes"]=journal.liveBytes();
        } else {
            // Failed mount/recovery or an ambiguous append means disk state is
            // unknown. RAM defaults/stale state must not claim an empty queue.
            doc["pending_records"]=nullptr;doc["pending_camera_records"]=nullptr;doc["pending_ble_records"]=nullptr;
            doc["queue_live_bytes"]=nullptr;
        }
        if(ready && oldest && now>=oldest && durable::validUtc(now))doc["oldest_pending_age_seconds"]=now-oldest;
        else doc["oldest_pending_age_seconds"]=nullptr;
        doc["storage_ready"]=ready;doc["storage_failures"]=journal.storageFailures;
        doc["queue_capacity_failures"]=journal.capacityFailures;doc["journal_recoveries"]=journal.recoveries;
        doc["queue_capacity_bytes"]=durable::LIVE_LIMIT;
        doc["dropped_records"]=0; // Queued records are never evicted.
        doc["capture_successes"]=sensing.capture_successes;doc["capture_failures"]=sensing.capture_failures;
        doc["samples_processed"]=sensing.samples_processed;doc["skipped_samples"]=sensing.skipped_samples;
        if(sensing.samples_processed)doc["last_sample_uptime_seconds"]=sensing.last_sample_uptime_s;
        else doc["last_sample_uptime_seconds"]=nullptr;
        if(sensing.last_sample_utc)doc["last_sample_utc"]=sensing.last_sample_utc;
        else doc["last_sample_utc"]=nullptr;
        if(ready && journal.active().end)doc["last_checkpoint_utc"]=journal.active().end;
        else doc["last_checkpoint_utc"]=nullptr;
        doc["sensing_healthy"]=ready && sensing.counting_enabled && sensing.samples_processed && uptime_s-sensing.last_sample_uptime_s<=5;
        doc["counting_enabled"]=ready && sensing.counting_enabled;
        doc["time_discontinuities"]=sensing.time_discontinuities;doc["checkpoint_failures"]=sensing.checkpoint_failures;
    }
    doc["ble_observation_drops"]=ble_scanner_drops();
    doc["report_interval_seconds"]=3600;doc["heartbeat_interval_seconds"]=3600;
    doc["checkpoint_interval_seconds"]=60;doc["flush_interval_seconds"]=60;
    doc["reset_reason"]=(int)esp_reset_reason();doc["heap_free"]=(int)esp_get_free_heap_size();
    doc["heap_min_free"]=(int)esp_get_minimum_free_heap_size();doc["last_disconnect_code"]=(int)net_guard_last_disconnect_reason();
    EventLogEntry recent[8];size_t n=event_log_read_recent(recent,8);
    auto evs=doc["recent_events"].to<JsonArray>();
    for(size_t i=0;i<n;++i) {auto e=evs.add<JsonObject>();e["t"]=recent[i].tag;e["d0"]=recent[i].data0;e["d1"]=recent[i].data1;e["ts"]=recent[i].ts_unix;e["up"]=recent[i].uptime_s;}
    String body;serializeJson(doc,body);Lock io(io_mutex);
    return post_json(cfg,"/api/v1/heartbeat",body,false);
}
