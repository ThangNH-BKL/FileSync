#include "pch.h"
#include "ReportTransport.h"
#include "FrameCodec.h"
#include "Util.h"
#include <bcrypt.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <thread>
#pragma comment(lib,"Ws2_32.lib")
#pragma comment(lib,"Bcrypt.lib")

namespace fsyn::diagnostic {
namespace {
using Bytes=std::vector<uint8_t>;
constexpr uint32_t timeout=1800,limit=4096;
constexpr size_t tagSize=32;
bool Tag(const std::string& key,const char* purpose,const Bytes& client,
         const Bytes& server,const Bytes& body,Bytes& mac){
    if(key.empty() || key.size()>4096 || client.size()!=32 || server.size()!=32)return false;
    BCRYPT_ALG_HANDLE provider=nullptr;
    if(BCryptOpenAlgorithmProvider(&provider,BCRYPT_SHA256_ALGORITHM,nullptr,BCRYPT_ALG_HANDLE_HMAC_FLAG)<0)return false;
    struct Close{BCRYPT_ALG_HANDLE h; ~Close(){BCryptCloseAlgorithmProvider(h,0);}} close{provider};
    DWORD n=0,got=0;
    if(BCryptGetProperty(provider,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&n),sizeof(n),&got,0)<0 || !n)return false;
    Bytes object(n);
    BCRYPT_HASH_HANDLE handle=nullptr;
    if(BCryptCreateHash(provider,&handle,object.data(),n,
        reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),static_cast<ULONG>(key.size()),0)<0)return false;
    struct Wipe { BCRYPT_HASH_HANDLE h; Bytes& o;
        ~Wipe(){BCryptDestroyHash(h);SecureZeroMemory(o.data(),o.size());} } wipe{handle,object};
    auto add=[&](const void* data,size_t len){
        return !len || BCryptHashData(handle,(PUCHAR)data,static_cast<ULONG>(len),0)>=0;
    };
    mac.resize(tagSize);
    return add(purpose,strlen(purpose)) && add(client.data(),client.size()) &&
        add(server.data(),server.size()) && add(body.data(),body.size()) &&
        BCryptFinishHash(handle,mac.data(),static_cast<ULONG>(mac.size()),0)>=0;
}
bool Matches(const Bytes& wire,const Bytes& mac){
    return wire.size()>=tagSize && mac.size()==tagSize &&
        ConstantTimeEquals(std::string(wire.end()-tagSize,wire.end()),std::string(mac.begin(),mac.end()));
}
bool Valid(const SourceNote& n){
    if(n.watchRoot.empty()||n.watchRoot.size()>1024||n.detail.size()>2048||
       n.code.empty()||n.code.size()>64||n.action.empty()||n.action.size()>20||
       (n.sourceId.size()!=64 && !n.sourceId.empty()))return false;
    if(n.code=="HEALTHY" || n.code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")!=std::string::npos||
       n.action.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_ ")!=std::string::npos ||
       n.sourceId.find_first_not_of("0123456789ABCDEF")!=std::string::npos)return false;
    for(const auto* f:{&n.watchRoot,&n.detail}){
        for(unsigned char c:*f)if(c<32||c==127)return false;
        if(WideToUtf8(Utf8ToWide(*f))!=*f)return false;
    }
    return true;
}
Bytes Pack(const SourceNote& n){
    Bytes b;
    for(uint32_t v:{n.error,n.attempts})
        for(unsigned i=0;i<4;++i)b.push_back(uint8_t(v>>(8*i)));
    for(const auto* p:{&n.watchRoot,&n.sourceId,&n.code,&n.action,&n.detail}){
        b.push_back(uint8_t(p->size())); b.push_back(uint8_t(p->size()>>8));
        b.insert(b.end(),p->begin(),p->end());
    }
    return b;
}
bool Unpack(const Bytes& b,SourceNote& n){
    if(b.size()<18)return false;
    size_t off=0;
    for(auto p:{&n.error,&n.attempts}){
        *p=0;for(unsigned i=0;i<4;++i)*p|=uint32_t(b[off++])<<(8*i);
    }
    for(auto p:{&n.watchRoot,&n.sourceId,&n.code,&n.action,&n.detail}){
        if(off+2>b.size())return false;
        const auto size=b[off]+256U*b[off+1];off+=2;
        if(off+size>b.size())return false;
        p->assign(b.begin()+off,b.begin()+off+size);off+=size;
    }
    return off==b.size() && Valid(n);
}
bool Frame(FrameCodec& fc,MsgType type,const Bytes& b,const std::atomic<bool>& stop){
    std::string err;
    return b.size()<=limit&&fc.SendFrame(type,b.data(),uint32_t(b.size()),timeout,stop,err);
}
bool Read(FrameCodec& fc,MsgType expected,Bytes& b,const std::atomic<bool>& stop){
    std::string err;MsgType type;
    return fc.RecvFrame(type,b,timeout,stop,err,limit)&&type==expected;
}
}
bool Receive(FrameCodec& fc,const Bytes& opening,const std::string& key,
             const std::atomic<bool>& stop,SourceNote& out){
    Bytes nonce(32),mac,wire;
    if(opening.size()!=32 || BCryptGenRandom(nullptr,nonce.data(),32,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0 ||
       !Tag(key,"FileSync/NOTE/v1/server",opening,nonce,{},mac))return false;
    Bytes challenge=nonce;
    challenge.insert(challenge.end(),mac.begin(),mac.end());
    if(!Frame(fc,MsgType::NOTE_CHALLENGE,challenge,stop)||!Read(fc,MsgType::NOTE_REPORT,wire,stop)||
       wire.size()<=tagSize)return false;
    Bytes body(wire.begin(),wire.end()-tagSize);
    if(!Tag(key,"FileSync/NOTE/v1/client",opening,nonce,body,mac) || !Matches(wire,mac) || !Unpack(body,out))return false;
    Frame(fc,MsgType::NOTE_ACK,{},stop);
    return true;
}
bool Send(const std::string& ip,uint16_t port,const std::string& key,
          const SourceNote& note,const std::atomic<bool>& stop){
    if(!Valid(note)||!port||stop.load())return false;
    WSADATA data{};
    if(WSAStartup(MAKEWORD(2,2),&data))return false;
    struct Cleanup{~Cleanup(){WSACleanup();}} cleanup;
    sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(port);
    if(InetPtonA(AF_INET,ip.c_str(),&addr.sin_addr)!=1)return false;
    SOCKET sock=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(sock==INVALID_SOCKET)return false;
    struct Close{SOCKET s;~Close(){closesocket(s);}} close{sock};
    if(!SetSocketNonBlocking(sock,true))return false;
    if(connect(sock,(sockaddr*)&addr,sizeof(addr))!=0){
        if(WSAGetLastError()!=WSAEWOULDBLOCK)return false;
        bool ready=false;
        for(int i=0;i<12&&!stop.load();++i){
            fd_set wr,ex;FD_ZERO(&wr);FD_SET(sock,&wr);ex=wr;timeval t{0,100000};
            const int r=select(0,nullptr,&wr,&ex,&t);
            if(r<0||FD_ISSET(sock,&ex))return false;
            if(r>0){ready=true;break;}
        }
        int err=0,len=sizeof(err);
        if(!ready||getsockopt(sock,SOL_SOCKET,SO_ERROR,(char*)&err,&len)||err)return false;
    }
    FrameCodec fc(sock);Bytes opening(32),wire,mac;
    if(BCryptGenRandom(nullptr,opening.data(),32,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0 ||
       !Frame(fc,MsgType::NOTE_OPEN,opening,stop)||!Read(fc,MsgType::NOTE_CHALLENGE,wire,stop)||wire.size()!=64)return false;
    Bytes nonce(wire.begin(),wire.begin()+32);
    if(!Tag(key,"FileSync/NOTE/v1/server",opening,nonce,{},mac)||!Matches(wire,mac))return false;
    Bytes body=Pack(note);
    if(!Tag(key,"FileSync/NOTE/v1/client",opening,nonce,body,mac))return false;
    body.insert(body.end(),mac.begin(),mac.end());
    return Frame(fc,MsgType::NOTE_REPORT,body,stop)&&Read(fc,MsgType::NOTE_ACK,wire,stop)&&wire.empty();
}

// Bounded, best-effort diagnostics. No network I/O on the watcher or manager loop.
struct Reporter::Impl {
    struct Item {
        std::string ip,token;uint16_t port;SourceNote note;
        ~Item(){if(!token.empty())SecureZeroMemory(token.data(),token.size());}
    };
    std::mutex mu;
    std::condition_variable wake;
    std::deque<std::unique_ptr<Item>> items;
    std::atomic<bool> stop{false};
    std::thread thread;
    ~Impl(){
        {std::lock_guard<std::mutex> l(mu);stop.store(true);}
        wake.notify_all();
        if(thread.joinable())thread.join();
    }
    void Run(){
        for(;;){
            std::unique_ptr<Item> job;
            {
                std::unique_lock<std::mutex> l(mu);
                wake.wait(l,[this]{return stop.load()||!items.empty();});
                if(stop.load())break;
                job=std::move(items.front());items.pop_front();
            }
            try{Send(job->ip,job->port,job->token,job->note,stop);}catch(...){}
        }
    }
};
Reporter::Reporter():state_(std::make_unique<Impl>()){}
Reporter::~Reporter()=default;
void Reporter::Offer(const std::string& ip,uint16_t port,const std::string& token,SourceNote note) noexcept{
    try{
        if(!Valid(note)||token.empty())return;
        auto& s=*state_;
        auto next=std::unique_ptr<Impl::Item>(new Impl::Item{ip,token,port,std::move(note)});
        std::lock_guard<std::mutex> l(s.mu);
        if(!s.thread.joinable())s.thread=std::thread(&Impl::Run,&s);
        for(auto& slot:s.items)if(slot->ip==ip&&slot->port==port&&slot->note.watchRoot==next->note.watchRoot){
            slot=std::move(next);return;
        }
        if(s.items.size()>=64)s.items.pop_front();
        s.items.push_back(std::move(next));s.wake.notify_one();
    }catch(...){}
}
} // namespace fsyn::diagnostic
