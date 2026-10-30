#include <unity.h>
#include <durable.h>
#include <algorithm>
#include <limits>

using namespace durable;
struct Memory : Storage {
    std::vector<uint8_t> bank[2];
    size_t cut=std::numeric_limits<size_t>::max();
    bool readFail=false, ambiguous=false;
    bool read(int n,std::vector<uint8_t>& b) override {b=bank[n];return !readFail;}
    bool write(int n,const std::vector<uint8_t>& b,bool append) override {
        if(!append)bank[n].clear();
        auto size=std::min(cut,b.size());bank[n].insert(bank[n].end(),b.begin(),b.begin()+size);
        return size==b.size()&&!ambiguous;
    }
};
static constexpr uint32_t T=1800000000u;
static Record cam(uint32_t start=T) {return {0,start,start+60,"camera immutable counts=7"};}
static void test_checkpoint_reboot_and_owner() {
    Memory m;Journal j(m);TEST_ASSERT_TRUE(j.open("device/location"));
    TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,2}));
    Journal reboot(m);TEST_ASSERT_TRUE(reboot.open("device/location"));
    TEST_ASSERT_EQUAL_UINT32(7,reboot.active().entries);
    TEST_ASSERT_EQUAL_UINT32(T+60,reboot.active().end);
    Journal wrong(m);TEST_ASSERT_FALSE(wrong.open("other/location"));
}
static void test_every_close_write_boundary() {
    Memory base;Journal j(base);TEST_ASSERT_TRUE(j.open("d"));
    TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,2}));
    Memory complete=base;Journal good(complete);TEST_ASSERT_TRUE(good.open("d"));
    size_t before=complete.bank[0].size();
    TEST_ASSERT_TRUE(good.close(cam(),{T+60,T+60,0,0}));
    size_t bytes=complete.bank[0].size()-before;
    for(size_t cut=0;cut<=bytes;++cut) {
        Memory m=base;Journal live(m);TEST_ASSERT_TRUE(live.open("d"));m.cut=cut;
        bool committed=live.close(cam(),{T+60,T+60,0,0});
        TEST_ASSERT_EQUAL(cut==bytes,committed);
        m.cut=std::numeric_limits<size_t>::max();Journal boot(m);TEST_ASSERT_TRUE(boot.open("d"));
        if(committed) {TEST_ASSERT_EQUAL(1,boot.records().size());TEST_ASSERT_EQUAL(0,boot.active().entries);}
        else {TEST_ASSERT_EQUAL(0,boot.records().size());TEST_ASSERT_EQUAL(7,boot.active().entries);
            TEST_ASSERT_TRUE(boot.close(cam(),{T+60,T+60,0,0}));}
        // Either old active counts OR queued closed counts, never both/neither.
        TEST_ASSERT_EQUAL(1,boot.records().size());TEST_ASSERT_EQUAL(0,boot.active().entries);
    }
}
static void test_ack_torn_and_lost_response_retry() {
    Memory base;Journal j(base);TEST_ASSERT_TRUE(j.open("d"));TEST_ASSERT_TRUE(j.enqueue(cam()));
    // Lost response: no ACK transaction; reboot retries exactly the same bytes.
    Journal retry(base);TEST_ASSERT_TRUE(retry.open("d"));TEST_ASSERT_EQUAL_STRING(cam().body.c_str(),retry.records()[0].body.c_str());
    for(size_t cut=0;cut<=24;++cut) {
        Memory m=base;Journal a(m);TEST_ASSERT_TRUE(a.open("d"));m.cut=cut;a.ack();
        m.cut=std::numeric_limits<size_t>::max();Journal boot(m);TEST_ASSERT_TRUE(boot.open("d"));
        TEST_ASSERT_EQUAL(cut==24?0:1,boot.records().size());
    }
}
static void test_ambiguous_sync_failure_fails_closed() {
    Memory m;Journal j(m);TEST_ASSERT_TRUE(j.open("d"));TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,0}));
    m.ambiguous=true;TEST_ASSERT_FALSE(j.close(cam(),{T+60,T+60,0,0}));
    TEST_ASSERT_FALSE(j.ready());TEST_ASSERT_FALSE(j.close(cam(),{}));
    m.ambiguous=false;Journal boot(m);TEST_ASSERT_TRUE(boot.open("d"));
    TEST_ASSERT_EQUAL(1,boot.records().size());TEST_ASSERT_EQUAL(0,boot.active().entries);
}
static void test_full_preserves_active_and_immutable_records() {
    Memory m;Journal j(m);TEST_ASSERT_TRUE(j.open("d"));TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,0}));
    for(size_t i=0;i<QUEUE_LIMIT;++i)TEST_ASSERT_TRUE(j.enqueue({1,T+(uint32_t)i,T+100,"ble"}));
    TEST_ASSERT_FALSE(j.close(cam(),{}));TEST_ASSERT_EQUAL(7,j.active().entries);
    TEST_ASSERT_EQUAL(1,j.capacityFailures);TEST_ASSERT_EQUAL(QUEUE_LIMIT,j.records().size());
    TEST_ASSERT_TRUE(j.ack());TEST_ASSERT_TRUE(j.close(cam(),{}));
    Record conflict=cam();conflict.body="different counts";TEST_ASSERT_FALSE(j.enqueue(conflict));
    TEST_ASSERT_EQUAL_STRING(cam().body.c_str(),j.records().back().body.c_str());
}
static void test_variable_ble_byte_capacity() {
    Memory m;Journal j(m);TEST_ASSERT_TRUE(j.open("d"));
    for(unsigned i=0;i<7;++i)TEST_ASSERT_TRUE(j.enqueue({1,T+i,T+100,std::string(RECORD_LIMIT,'h')}));
    TEST_ASSERT_FALSE(j.enqueue({1,T+8,T+100,std::string(RECORD_LIMIT,'h')}));
    TEST_ASSERT_FALSE(j.enqueue({1,T+9,T+100,std::string(RECORD_LIMIT+1,'h')}));
    TEST_ASSERT_EQUAL(7,j.records().size());
}
static void test_corrupt_empty_and_torn_tail() {
    Memory m;m.bank[0]={1,2,3};Journal bad(m);TEST_ASSERT_FALSE(bad.open("d"));
    Memory clean;Journal j(clean);TEST_ASSERT_TRUE(j.open("d"));TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,0}));
    clean.bank[0].push_back(42);Journal boot(clean);TEST_ASSERT_TRUE(boot.open("d"));
    TEST_ASSERT_EQUAL(1,boot.recoveries);TEST_ASSERT_EQUAL(7,boot.active().entries);
    TEST_ASSERT_TRUE(boot.enqueue(cam()));Journal again(clean);TEST_ASSERT_TRUE(again.open("d"));TEST_ASSERT_EQUAL(1,again.records().size());
    Memory broken=clean;for(auto& bank:broken.bank)if(!bank.empty())bank[0]^=0x40;
    Journal corrupt(broken);TEST_ASSERT_FALSE(corrupt.open("d"));
}
static void test_compaction_crash_boundaries() {
    Memory base;Journal j(base);TEST_ASSERT_TRUE(j.open("d"));TEST_ASSERT_TRUE(j.enqueue(cam()));
    // Checkpoints are 40 bytes. Stop immediately before bank rollover.
    while(base.bank[0].size()+40<=BANK_LIMIT)TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,0}));
    for(size_t cut: {size_t(0),size_t(1),size_t(20),size_t(45),size_t(80),size_t(200)}) {
        Memory m=base;Journal current(m);TEST_ASSERT_TRUE(current.open("d"));m.cut=cut;
        current.checkpoint({T,T+90,8,0});m.cut=std::numeric_limits<size_t>::max();
        Journal boot(m);TEST_ASSERT_TRUE(boot.open("d"));TEST_ASSERT_EQUAL(1,boot.records().size());
        TEST_ASSERT_TRUE(boot.active().entries==7||boot.active().entries==8);
    }
}
static void test_time_and_ack_contract() {
    TEST_ASSERT_TRUE(continuous(T,T+60,60));TEST_ASSERT_FALSE(continuous(T,T-1,60));
    TEST_ASSERT_FALSE(continuous(T,T+3600,60));TEST_ASSERT_FALSE(continuous(0,T,60));
    TEST_ASSERT_FALSE(validUtc(0xffffffffu));
    TEST_ASSERT_TRUE(singleJsonObject(" {\"status\":\"ok\",\"accepted\":0} \n"));
    TEST_ASSERT_TRUE(singleJsonObject("{\"nested\":{\"quoted\":\"}\\\"{\"}}"));
    TEST_ASSERT_FALSE(singleJsonObject("{\"status\":\"ok\"}garbage"));
    TEST_ASSERT_FALSE(singleJsonObject("{}{}"));TEST_ASSERT_FALSE(singleJsonObject("{\"status\":\"ok\""));
    TEST_ASSERT_FALSE(singleJsonObject("[]"));
    TEST_ASSERT_TRUE(compatibleAck(200,true,true,true,0,true)); // production duplicate
    TEST_ASSERT_TRUE(compatibleAck(200,true,true,true,1,true));
    TEST_ASSERT_FALSE(compatibleAck(200,false,true,true,1,true));
    TEST_ASSERT_FALSE(compatibleAck(200,true,false,true,1,true));
    TEST_ASSERT_FALSE(compatibleAck(200,true,true,false,0,true));
    TEST_ASSERT_FALSE(compatibleAck(200,true,true,true,2,true));
    TEST_ASSERT_FALSE(compatibleAck(500,true,true,true,1,true));
    TEST_ASSERT_TRUE(compatibleAck(200,true,true,false,0,false));
}
static void test_checkpoint_torn_and_complete_corruption() {
    Memory base;Journal j(base);TEST_ASSERT_TRUE(j.open("d"));TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,0}));
    for(size_t cut=0;cut<=40;++cut) {
        Memory m=base;Journal a(m);TEST_ASSERT_TRUE(a.open("d"));m.cut=cut;a.checkpoint({T,T+120,9,0});
        m.cut=std::numeric_limits<size_t>::max();Journal boot(m);TEST_ASSERT_TRUE(boot.open("d"));
        TEST_ASSERT_EQUAL(cut==40?9:7,boot.active().entries);
    }
    Memory corrupt=base;corrupt.bank[0].back()^=1;Journal bad(corrupt);
    TEST_ASSERT_FALSE(bad.open("d"));TEST_ASSERT_EQUAL(1,bad.storageFailures);
}
static void test_corrupt_new_snapshot_cannot_roll_back_acknowledgements() {
    Memory m;Journal j(m);TEST_ASSERT_TRUE(j.open("d"));TEST_ASSERT_TRUE(j.enqueue(cam()));
    while(m.bank[0].size()+40<=BANK_LIMIT)TEST_ASSERT_TRUE(j.checkpoint({T,T+60,7,0}));
    TEST_ASSERT_TRUE(j.checkpoint({T,T+90,8,0})); // replacement snapshot in bank 1
    TEST_ASSERT_TRUE(j.ack());
    Journal good(m);TEST_ASSERT_TRUE(good.open("d"));TEST_ASSERT_EQUAL(0,good.records().size());
    TEST_ASSERT_EQUAL(8,good.active().entries);
    m.bank[1][24]^=1; // full-length snapshot with a bad CRC, not a torn prefix
    Journal corrupt(m);
    TEST_ASSERT_FALSE(corrupt.open("d")); // never resurrect bank 0's acknowledged head/counts
    TEST_ASSERT_FALSE(corrupt.ready());
    TEST_ASSERT_EQUAL(1,corrupt.storageFailures);
}
static void test_sample_age_and_uptime_survive_millis_rollover() {
    Uptime camera(0xfffffc18u),reporter(0xfffffc18u); // 1000 ms before wrap
    auto sample=camera.seconds(0xffffff00u);
    auto heartbeat=reporter.seconds(744u);
    TEST_ASSERT_EQUAL_UINT32(4294967u,sample);
    TEST_ASSERT_EQUAL_UINT32(4294968u,heartbeat);
    TEST_ASSERT_EQUAL_UINT32(1u,heartbeat-sample);
    TEST_ASSERT_EQUAL_UINT32(4294968u,camera.seconds(744u));
    // Independent task clocks must stay aligned, including a second rollover.
    camera.seconds(0x80000000u);reporter.seconds(0x80000000u);
    camera.seconds(0xffffff00u);reporter.seconds(0xffffff00u);
    TEST_ASSERT_EQUAL_UINT32(8589935u,camera.seconds(744u));
    TEST_ASSERT_EQUAL_UINT32(camera.seconds(744u),reporter.seconds(744u));
}
struct AckBytes : AckSource {
    std::string wire;size_t offset=0;int ending=END;
    explicit AckBytes(std::string bytes,int end=END) : wire(bytes),ending(end) {}
    int readByte() override {return offset<wire.size()?(uint8_t)wire[offset++]:ending;}
};
static const std::string ACK="{\"status\":\"ok\",\"accepted\":1}";
static std::string chunk(const std::string& bytes) {
    char hex[20];snprintf(hex,sizeof(hex),"%zx\r\n",bytes.size());
    return std::string(hex)+bytes+"\r\n";
}
static void test_ack_all_three_complete_framings() {
    std::string body;AckBytes fixed(ACK);
    TEST_ASSERT_TRUE(readAckBody(fixed,ACK.size(),std::to_string(ACK.size()),"",body));
    TEST_ASSERT_EQUAL_STRING(ACK.c_str(),body.c_str());
    AckBytes close(ACK);
    TEST_ASSERT_TRUE(readAckBody(close,-1,"","",body));
    TEST_ASSERT_EQUAL_STRING(ACK.c_str(),body.c_str());
    // Chunks need not align to JSON tokens; the connection may stay open.
    AckBytes chunks(chunk(ACK.substr(0,9))+chunk(ACK.substr(9))+"0\r\n\r\n",AckSource::ERROR);
    TEST_ASSERT_TRUE(readAckBody(chunks,-1,"","chunked",body));
    TEST_ASSERT_EQUAL_STRING(ACK.c_str(),body.c_str());
    TEST_ASSERT_TRUE(singleJsonObject(body));
}
static void test_ack_requires_complete_framing_even_after_complete_json() {
    std::string body;AckBytes fixed(ACK);
    TEST_ASSERT_FALSE(readAckBody(fixed,ACK.size()+1,std::to_string(ACK.size()+1),"",body));
    // HTTPClient writeToStream() treats a non-hex chunk line as zero, and does
    // not consume the final trailer terminator. Neither is a complete message.
    for(const auto& tail:{"","0","0\r\n","garbage\r\n\r\n","0junk\r\n\r\n","0\r\nX: y\r\n"}) {
        AckBytes chunks(chunk(ACK)+tail);
        TEST_ASSERT_FALSE(readAckBody(chunks,-1,"","chunked",body));
    }
    AckBytes timeout(ACK,AckSource::ERROR);
    TEST_ASSERT_FALSE(readAckBody(timeout,-1,"","",body));
    AckBytes truncated(chunk(ACK).substr(0,chunk(ACK).size()-1)+"0\r\n\r\n");
    TEST_ASSERT_FALSE(readAckBody(truncated,-1,"","chunked",body));
    std::string wire=chunk(ACK.substr(0,9))+chunk(ACK.substr(9))+"0\r\nX-Trace: a\r\n\r\n";
    for(size_t cut=0;cut<=wire.size();++cut) {
        AckBytes bytes(wire.substr(0,cut));
        TEST_ASSERT_EQUAL(cut==wire.size(),readAckBody(bytes,-1,"","chunked",body));
    }
    for(size_t cut=0;cut<=ACK.size();++cut) {
        AckBytes fixedPrefix(ACK.substr(0,cut)),closePrefix(ACK.substr(0,cut));
        TEST_ASSERT_EQUAL(cut==ACK.size(),readAckBody(fixedPrefix,ACK.size(),std::to_string(ACK.size()),"",body));
        bool closeComplete=readAckBody(closePrefix,-1,"","",body)&&singleJsonObject(body);
        TEST_ASSERT_EQUAL(cut==ACK.size(),closeComplete);
    }
}
static void test_ack_decoded_and_metadata_bounds() {
    std::string body;
    for(size_t n:{size_t(2048),size_t(2049)}) {
        AckBytes fixed(std::string(n,'x')),close(std::string(n,'x')),chunks(chunk(std::string(n,'x'))+"0\r\n\r\n");
        TEST_ASSERT_EQUAL(n==2048,readAckBody(fixed,n,std::to_string(n),"",body));
        TEST_ASSERT_EQUAL(n==2048,readAckBody(close,-1,"","",body));
        TEST_ASSERT_EQUAL(n==2048,readAckBody(chunks,-1,"","chunked",body));
    }
    AckBytes longLine("1;"+std::string(128,'a')+"\r\nx\r\n0\r\n\r\n");
    TEST_ASSERT_FALSE(readAckBody(longLine,-1,"","chunked",body));
    std::string metadata=chunk(ACK)+"0\r\n";
    for(int i=0;i<2000;++i)metadata+="X-Pad: a\r\n";
    AckBytes tooMuch(metadata+"\r\n");
    TEST_ASSERT_FALSE(readAckBody(tooMuch,-1,"","chunked",body));
    TEST_ASSERT_LESS_OR_EQUAL(16384,tooMuch.offset);
}
static void test_ack_extensions_trailers_and_invalid_headers() {
    std::string body;
    char hex[20];snprintf(hex,sizeof(hex),"%zx",ACK.size());
    AckBytes good(std::string(hex)+";name=token;quoted=\"a\\\"b\"\r\n"+ACK+"\r\n0;done\r\nX-Trace: value\r\n\r\n");
    TEST_ASSERT_TRUE(readAckBody(good,-1,"","ChUnKeD",body));
    TEST_ASSERT_EQUAL_STRING(ACK.c_str(),body.c_str());
    for(const auto& length:{"-1","28junk","+28","999999999999999999","","0"}) {
        AckBytes bytes(ACK);TEST_ASSERT_FALSE(readAckBody(bytes,28,length,"",body));
    }
    AckBytes ambiguous(chunk(ACK)+"0\r\n\r\n");
    TEST_ASSERT_FALSE(readAckBody(ambiguous,28,"28","chunked",body));
    AckBytes encoding(ACK);TEST_ASSERT_FALSE(readAckBody(encoding,-1,"","gzip",body));
    for(const auto& wire:{"1;\r\nx\r\n0\r\n\r\n","0\r\nInvalid trailer\r\n\r\n","0\r\nBad Name: x\r\n\r\n"}) {
        AckBytes bad(wire);TEST_ASSERT_FALSE(readAckBody(bad,-1,"","chunked",body));
    }
}
int main() {
    UNITY_BEGIN();
    RUN_TEST(test_checkpoint_reboot_and_owner);RUN_TEST(test_every_close_write_boundary);
    RUN_TEST(test_ack_torn_and_lost_response_retry);RUN_TEST(test_ambiguous_sync_failure_fails_closed);
    RUN_TEST(test_full_preserves_active_and_immutable_records);RUN_TEST(test_variable_ble_byte_capacity);
    RUN_TEST(test_corrupt_empty_and_torn_tail);RUN_TEST(test_compaction_crash_boundaries);
    RUN_TEST(test_time_and_ack_contract);
    RUN_TEST(test_checkpoint_torn_and_complete_corruption);
    RUN_TEST(test_corrupt_new_snapshot_cannot_roll_back_acknowledgements);
    RUN_TEST(test_sample_age_and_uptime_survive_millis_rollover);
    RUN_TEST(test_ack_all_three_complete_framings);
    RUN_TEST(test_ack_requires_complete_framing_even_after_complete_json);
    RUN_TEST(test_ack_decoded_and_metadata_bounds);
    RUN_TEST(test_ack_extensions_trailers_and_invalid_headers);
    return UNITY_END();
}
