#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace durable {
// Two bounded append-only banks. A bank begins with a complete snapshot; each
// following CRC-protected frame is one transaction. Never overwrite the current
// bank until its replacement snapshot has been synced successfully.
constexpr size_t LIVE_LIMIT = 128 * 1024;
constexpr size_t BANK_LIMIT = 320 * 1024;
constexpr size_t RECORD_LIMIT = 16 * 1024;
constexpr size_t QUEUE_LIMIT = 48;
struct Storage {
    virtual ~Storage() = default;
    virtual bool read(int bank, std::vector<uint8_t>& bytes) = 0;
    virtual bool write(int bank, const std::vector<uint8_t>& bytes, bool append) = 0;
};
struct Active {
    uint32_t start = 0, end = 0, entries = 0, exits = 0;
    Active(uint32_t s=0,uint32_t e=0,uint32_t in=0,uint32_t out=0)
        : start(s),end(e),entries(in),exits(out) {}
};
struct Record {
    uint32_t stream = 0, start = 0, end = 0;
    std::string body;
    Record(uint32_t type=0,uint32_t s=0,uint32_t e=0,const std::string& payload={})
        : stream(type),start(s),end(e),body(payload) {}
};
class Journal {
public:
    explicit Journal(Storage& storage) : storage_(storage) {}
    bool open(const std::string& owner);
    bool checkpoint(const Active& active);
    // Atomically enqueue the closed camera interval and replace its active
    // counts. A retry cannot replay the old active counts after a committed close.
    bool close(const Record& record, const Active& next);
    bool enqueue(const Record& record);
    bool ack(); // retire exactly the FIFO head; caller serializes network I/O
    bool ready() const { return ready_; }
    const Active& active() const { return active_; }
    const std::vector<Record>& records() const { return records_; }
    size_t liveBytes() const;
    uint32_t storageFailures = 0, capacityFailures = 0, recoveries = 0;
private:
    Storage& storage_;
    bool ready_ = false;
    int bank_ = 0;
    uint64_t generation_ = 0;
    size_t bankBytes_ = 0;
    std::string owner_;
    Active active_;
    std::vector<Record> records_;
    bool commit(uint32_t op, const std::vector<uint8_t>& payload);
    bool compact();
    bool add(const Record&, const Active*);
};
// UTC timestamps are labels only. Sampling/report scheduling uses monotonic
// elapsed time; reject backward and >30s discontinuities rather than inventing
// coverage between two wall-clock labels.
bool continuous(uint32_t previous, uint32_t now, uint32_t elapsedSeconds);
bool validUtc(uint32_t now);
// One instance per task; update at least once per millis() wrap. Keep telemetry
// in the same since-boot seconds domain across the 32-bit millisecond rollover.
class Uptime {
public:
    explicit Uptime(uint32_t ms) : previous_(ms), elapsed_(ms) {}
    uint32_t seconds(uint32_t ms) {
        elapsed_ += uint32_t(ms-previous_);previous_=ms;
        return uint32_t(elapsed_/1000);
    }
private:
    uint32_t previous_;
    uint64_t elapsed_;
};
bool compatibleAck(int httpCode, bool validJson, bool statusOk,
                   bool acceptedIsInteger, int accepted, bool batch);
// ArduinoJson permits trailing input. Require a single complete object before
// letting ArduinoJson validate its contents and interpret the response fields.
bool singleJsonObject(const std::string& body);
// HTTPClient 2.0.14 getStreamPtr() exposes undecoded response bytes. Distinguish
// orderly end-of-stream from timeout/read failure; never treat a timeout as EOF.
struct AckSource {
    static constexpr int END = -1, ERROR = -2;
    virtual ~AckSource() = default;
    virtual int readByte() = 0;
};
// At most 2048 decoded bytes, 16384 wire bytes and 128 bytes per chunk/trailer
// line. Success requires complete HTTP body framing, not merely a JSON prefix.
bool readAckBody(AckSource& source, int reportedLength,
                 const std::string& contentLength, const std::string& encoding,
                 std::string& body);
}
