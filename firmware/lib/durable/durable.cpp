#include "durable.h"
#include <algorithm>
#include <limits>

namespace durable {
namespace {
using Bytes = std::vector<uint8_t>;
constexpr uint32_t MAGIC = 0x44434a31;
void u32(Bytes& b, uint32_t v) { for (int i=0;i<4;++i) b.push_back(v >> (i*8)); }
void u64(Bytes& b, uint64_t v) { u32(b,v); u32(b,v>>32); }
uint32_t crc(const uint8_t* p, size_t n) {
    uint32_t c=~0u;
    while(n--) { c^=*p++; for(int i=0;i<8;++i) c=(c>>1) ^ (0xedb88320u & (0u-(c&1))); }
    return ~c;
}
void text(Bytes& b, const std::string& s) { u32(b,s.size()); b.insert(b.end(),s.begin(),s.end()); }
void encodeActive(Bytes& b, const Active& a) { u32(b,a.start); u32(b,a.end); u32(b,a.entries); u32(b,a.exits); }
void record(Bytes& b, const Record& r) { u32(b,r.stream); u32(b,r.start); u32(b,r.end); text(b,r.body); }
struct Reader {
    const Bytes& b; size_t p=0; bool ok=true;
    explicit Reader(const Bytes& bytes) : b(bytes) {}
    uint32_t get() { if(p+4>b.size()) {ok=false;return 0;} uint32_t v=0; for(int i=0;i<4;++i)v|=uint32_t(b[p++])<<(8*i);return v; }
    uint64_t wide() { uint64_t lo=get(),hi=get();return lo|(hi<<32); }
    std::string str() { auto n=get(); if(n>b.size()-p){ok=false;return {}; } std::string s(b.begin()+p,b.begin()+p+n);p+=n;return s; }
    Active act() { Active a; a.start=get();a.end=get();a.entries=get();a.exits=get();return a; }
    Record rec() { Record r;r.stream=get();r.start=get();r.end=get();r.body=str();return r; }
    bool done() {return ok&&p==b.size();}
};
Bytes frame(uint64_t gen,uint32_t op,const Bytes& payload) {
    Bytes b;u32(b,MAGIC);u32(b,payload.size());u64(b,gen);u32(b,op);
    b.insert(b.end(),payload.begin(),payload.end());u32(b,crc(b.data(),b.size()));return b;
}
struct Recovered { bool valid=false, dirty=false, corrupt=false;uint64_t gen=0;Active a;std::string owner;std::vector<Record> records; };
Recovered recover(const Bytes& bytes) {
    Recovered s;size_t pos=0;
    while(pos<bytes.size()) {
        if(bytes.size()-pos<24) {s.dirty=true;break;}
        Bytes header(bytes.begin()+pos,bytes.begin()+pos+20);Reader h{header};
        auto magic=h.get(),len=h.get();auto gen=h.wide();auto op=h.get();
        if(magic!=MAGIC||len>LIVE_LIMIT+4096||bytes.size()-pos<24+len) {s.dirty=true;break;}
        Bytes checksum(bytes.begin()+pos+20+len,bytes.begin()+pos+24+len);Reader c{checksum};
        if(c.get()!=crc(bytes.data()+pos,20+len)) {s.corrupt=true;break;}
        Bytes payload(bytes.begin()+pos+20,bytes.begin()+pos+20+len);Reader r{payload};
        if(!s.valid && op!=0) return {};
        if(s.valid && (gen!=s.gen+1||op==0)) {s.dirty=true;break;}
        if(op==0) {
            s.owner=r.str();s.a=r.act();auto n=r.get();if(n>QUEUE_LIMIT)return {};
            for(uint32_t i=0;i<n;++i)s.records.push_back(r.rec());
        } else if(op==1) s.a=r.act();
        else if(op==2||op==3) {s.records.push_back(r.rec());if(op==3)s.a=r.act();}
        else if(op==4) {if(s.records.empty())return {};s.records.erase(s.records.begin());}
        else return {};
        if(!r.done())return {};
        s.valid=true;s.gen=gen;pos+=24+len;
    }
    return s;
}
}
size_t Journal::liveBytes() const {
    size_t n=owner_.size()+24;
    for(const auto& r:records_) n+=16+r.body.size();
    return n;
}
bool Journal::open(const std::string& owner) {
    ready_=false;Bytes banks[2];
    if(!storage_.read(0,banks[0])||!storage_.read(1,banks[1])) {++storageFailures;return false;}
    auto a=recover(banks[0]),b=recover(banks[1]);
    // A full-length CRC failure is not a known torn prefix. In particular, an
    // invalid replacement snapshot must not make us silently select stale
    // counts or resurrect acknowledged records from the previous bank. Without
    // a trusted generation for the damaged frame, fail closed on either bank.
    if(a.corrupt||b.corrupt) {++storageFailures;return false;}
    if(!a.valid&&!b.valid) {
        // Existing corrupt data is never treated as an empty queue.
        if(!banks[0].empty()||!banks[1].empty()) {++storageFailures;return false;}
        owner_=owner;ready_=true;bank_=1;
        return compact();
    }
    bank_=b.valid&&(!a.valid||b.gen>a.gen)?1:0;
    auto& s=bank_?b:a;
    if(s.owner!=owner) {++storageFailures;return false;}
    owner_=s.owner;active_=s.a;records_=s.records;generation_=s.gen;
    bankBytes_=banks[bank_].size();ready_=true;
    // An incomplete tail is recovered to the verified prefix. Compact before
    // appending so no later valid transactions can be hidden behind that tail.
    if(s.dirty) {++recoveries;return compact();}
    return true;
}
bool Journal::compact() {
    Bytes p;text(p,owner_);encodeActive(p,active_);u32(p,records_.size());for(const auto& r:records_)record(p,r);
    auto b=frame(generation_+1,0,p);int next=1-bank_;
    if(!storage_.write(next,b,false)) {ready_=false;++storageFailures;return false;}
    bank_=next;bankBytes_=b.size();++generation_;return true;
}
bool Journal::commit(uint32_t op,const Bytes& p) {
    if(!ready_)return false;
    if(bankBytes_+p.size()+24>BANK_LIMIT&&!compact())return false;
    auto b=frame(generation_+1,op,p);
    if(!storage_.write(bank_,b,true)) {
        // The write result may be ambiguous (e.g. fsync failed after write).
        // Fail closed until reboot/recovery, never apply a second handoff.
        ready_=false;++storageFailures;return false;
    }
    bankBytes_+=b.size();++generation_;return true;
}
bool Journal::checkpoint(const Active& a) {
    Bytes p;encodeActive(p,a);if(!commit(1,p))return false;active_=a;return true;
}
bool Journal::add(const Record& r,const Active* next) {
    if(!ready_)return false;
    if(r.stream>1||!validUtc(r.start)||!validUtc(r.end)||r.end<=r.start)return false;
    for(const auto& old:records_) if(old.stream==r.stream&&old.start==r.start) {
        // No mutation of an existing identity, including in conflict retries.
        if(old.body!=r.body||old.end!=r.end) {++storageFailures;return false;}
        return next==nullptr;
    }
    if(r.body.size()>RECORD_LIMIT||records_.size()>=QUEUE_LIMIT||liveBytes()+16+r.body.size()>LIVE_LIMIT) {++capacityFailures;return false;}
    Bytes p;record(p,r);if(next)encodeActive(p,*next);
    if(!commit(next?3:2,p))return false;
    records_.push_back(r);if(next)active_=*next;return true;
}
bool Journal::close(const Record& r,const Active& next) {return add(r,&next);}
bool Journal::enqueue(const Record& r) {return add(r,nullptr);}
bool Journal::ack() {
    if(records_.empty())return false;
    if(!commit(4,{}))return false;
    records_.erase(records_.begin());return true;
}
bool continuous(uint32_t previous,uint32_t now,uint32_t elapsed) {
    if(!validUtc(previous)||!validUtc(now)||now<previous)return false;
    int64_t error=int64_t(now)-previous-elapsed;
    return error>=-30&&error<=30;
}
bool validUtc(uint32_t now) {return now>=1700000000u&&now<4102444800u;}
bool compatibleAck(int code,bool json,bool status,bool integer,int accepted,bool batch) {
    return code==200 && json && status && (!batch || (integer && accepted>=0 && accepted<=1));
}
bool singleJsonObject(const std::string& body) {
    if(body.empty()||body.size()>2048)return false;
    int depth=0;bool quoted=false,escaped=false,started=false,finished=false;
    for(char ch:body) {
        if(quoted) {
            if(escaped)escaped=false;
            else if(ch=='\\')escaped=true;
            else if(ch=='"')quoted=false;
            continue;
        }
        if(ch==' '||ch=='\r'||ch=='\n'||ch=='\t')continue;
        if(finished)return false;
        if(!started) {if(ch!='{')return false;started=true;}
        if(ch=='"')quoted=true;
        else if(ch=='{')++depth;
        else if(ch=='}') {if(--depth<0)return false;if(!depth)finished=true;}
    }
    return finished&&!quoted;
}
namespace {
bool tokenChar(unsigned char c) {
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
        std::string("!#$%&'*+-.^_`|~").find(c)!=std::string::npos;
}
void whitespace(const std::string& s,size_t& p) {while(p<s.size()&&(s[p]==' '||s[p]=='\t'))++p;}
bool extensions(const std::string& s,size_t p) {
    while(p<s.size()) {
        whitespace(s,p);if(p==s.size())return true;
        if(s[p++]!=';')return false;
        whitespace(s,p);size_t start=p;
        while(p<s.size()&&tokenChar(s[p]))++p;
        if(p==start)return false;
        whitespace(s,p);
        if(p<s.size()&&s[p]=='=') {
            ++p;whitespace(s,p);if(p==s.size())return false;
            if(s[p]=='"') {
                ++p;bool closed=false;
                while(p<s.size()) {
                    unsigned char c=s[p++];
                    if(c=='"') {closed=true;break;}
                    if(c=='\\') {if(p==s.size())return false;c=s[p++];}
                    if((c<32&&c!='\t')||c==127)return false;
                }
                if(!closed)return false;
            } else {
                start=p;while(p<s.size()&&tokenChar(s[p]))++p;
                if(p==start)return false;
            }
        }
    }
    return true;
}
struct AckReader {
    AckSource& source;size_t wire=0;
    explicit AckReader(AckSource& input) : source(input) {}
    int byte() {
        if(wire>=16384)return AckSource::ERROR;
        int c=source.readByte();if(c>=0)++wire;return c;
    }
    bool line(std::string& s) {
        s.clear();
        for(;;) {
            int c=byte();if(c<0)return false;
            if(c=='\r')return byte()=='\n';
            if(c=='\n'||s.size()>=128)return false;
            s.push_back(char(c));
        }
    }
    bool bytes(size_t n,std::string& body) {
        if(n>2048-body.size())return false;
        while(n--) {int c=byte();if(c<0)return false;body.push_back(char(c));}
        return true;
    }
};
std::string lower(std::string s) {for(auto& c:s)if(c>='A'&&c<='Z')c+=32;return s;}
bool trailer(const std::string& s) {
    size_t p=0;while(p<s.size()&&tokenChar(s[p]))++p;
    if(!p||p==s.size()||s[p]!=':')return false;
    auto name=lower(s.substr(0,p));if(name=="content-length"||name=="transfer-encoding")return false;
    for(++p;p<s.size();++p) {unsigned char c=s[p];if((c<32&&c!='\t')||c==127)return false;}
    return true;
}
}
bool readAckBody(AckSource& source,int reportedLength,const std::string& contentLength,
                 const std::string& encoding,std::string& body) {
    body.clear();AckReader r{source};auto enc=lower(encoding);
    if(enc=="chunked") {
        // Reject ambiguous framing instead of letting Content-Length override TE.
        if(reportedLength!=-1||!contentLength.empty())return false;
        std::string line;
        for(;;) {
            if(!r.line(line))return false;
            size_t p=0,n=0;
            while(p<line.size()) {
                unsigned char c=line[p];int digit=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;
                if(digit<0)break;
                n=n*16+digit;if(n>2048)return false;++p;
            }
            if(!p||!extensions(line,p))return false;
            if(!n) {
                do {if(!r.line(line)||(!line.empty()&&!trailer(line)))return false;} while(!line.empty());
                return !body.empty();
            }
            if(!r.bytes(n,body)||r.byte()!='\r'||r.byte()!='\n')return false;
        }
    }
    if(!enc.empty()&&enc!="identity")return false;
    if(!contentLength.empty()||reportedLength!=-1) {
        if(contentLength.empty())return false;
        size_t n=0;
        for(char c:contentLength) {if(c<'0'||c>'9')return false;n=n*10+c-'0';if(n>2048)return false;}
        return n>0&&reportedLength==int(n)&&r.bytes(n,body);
    }
    // A close-delimited body completes only at EOF, not at a timeout or merely
    // because a syntactically complete JSON prefix has arrived.
    for(;;) {
        int c=r.byte();if(c==AckSource::END)return !body.empty();
        if(c<0||body.size()>=2048)return false;
        body.push_back(char(c));
    }
}
}
