#pragma once
#include "SourceNote.h"
#include <atomic>
#include <memory>
#include <vector>

namespace fsyn {
class FrameCodec;
namespace diagnostic {
// Diagnostic sockets never open an inventory, obtain a source lease or
// execute a command. Both endpoints authenticate with the configured token.
bool Receive(FrameCodec& conn,const std::vector<uint8_t>& opening,const std::string& token,
             const std::atomic<bool>& stop,SourceNote& out);
bool Send(const std::string& ip,uint16_t port,const std::string& token,
          const SourceNote& note,const std::atomic<bool>& stop);
class Reporter {
    struct Impl;
    std::unique_ptr<Impl> state_;
public:
    Reporter();
    ~Reporter();
    Reporter(const Reporter&)=delete;
    Reporter& operator=(const Reporter&)=delete;
    void Offer(const std::string& ip,uint16_t port,const std::string& token,SourceNote note) noexcept;
};
}}
