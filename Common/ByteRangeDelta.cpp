#include "ByteRangeDelta.h"
#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace fsyn {
namespace {
// Rsync-style rolling checksum modulo 2^16, with full-window byte order.
constexpr uint32_t mask = 0xffffu;
constexpr uint32_t kLiteralMax = 64u * 1024u;
constexpr uint32_t kCopyMax = 1024u * 1024u;
constexpr uint32_t kMaxBlockSize = 1024u * 1024u;
constexpr uint32_t kReadBufferSize = 256u * 1024u;
constexpr size_t kMaxSignatures = kSignatureLimit;
constexpr size_t kMaxOps = 2000000;
constexpr uint64_t kStrongSeed = UINT64_C(14695981039346656037);

uint64_t ExtendStrong64(uint64_t hash, const uint8_t* bytes, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        hash ^= bytes[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

struct SignatureKey {
    uint32_t weak;
    uint64_t strong;
    bool operator==(const SignatureKey& other) const {
        return weak == other.weak && strong == other.strong;
    }
};

struct SignatureKeyHash {
    size_t operator()(const SignatureKey& key) const {
        return std::hash<uint64_t>{}(key.strong ^ (uint64_t(key.weak) << 32));
    }
};

struct ReaderCache {
    uint64_t size;
    const ByteRead& read;
    uint64_t start = 0;
    uint32_t length = 0;
    bool failed = false;
    std::vector<uint8_t> buf;
    ReaderCache(uint64_t s, const ByteRead& r) : size(s), read(r), buf(kReadBufferSize) {}
    bool Load(uint64_t at) {
        if (failed || at >= size) { failed = true; return false; }
        if (at < start || at >= start + length) {
            start = at;
            length = static_cast<uint32_t>((std::min)(uint64_t(buf.size()), size - at));
            failed = read(start, buf.data(), length) != length;
        }
        return !failed;
    }
    uint8_t Get(uint64_t at) {
        return Load(at) ? buf[static_cast<size_t>(at - start)] : 0;
    }
    bool Fill(uint64_t offset, uint32_t count, uint8_t* out) {
        while (count) {
            if (!Load(offset)) return false;
            const auto index = static_cast<uint32_t>(offset - start);
            const auto chunk = (std::min)(count, length - index);
            std::memcpy(out, buf.data() + index, chunk);
            offset += chunk;
            out += chunk;
            count -= chunk;
        }
        return true;
    }
};
bool PushOp(std::vector<ByteOp>& v, ByteOp::Kind kind,
            uint64_t dest, uint64_t source, uint64_t len) {
    const uint32_t cap = kind == ByteOp::Copy ? kCopyMax : kLiteralMax;
    while (len) {
        if (!v.empty()) {
            auto& tail = v.back();
            if (tail.kind == kind && tail.destination + tail.length == dest &&
                (kind == ByteOp::Literal || tail.source + tail.length == source) &&
                tail.length < cap) {
                uint32_t more = (uint32_t)(std::min)(len, uint64_t(cap - tail.length));
                tail.length += more;
                len -= more; dest += more; source += more;
                continue;
            }
        }
        if (v.size() == kMaxOps) return false;
        const auto part = static_cast<uint32_t>((std::min)(len, uint64_t(cap)));
        v.push_back({kind, dest, source, part});
        dest += part; source += part; len -= part;
    }
    return true;
}
}
uint32_t SelectDeltaBlockSize(uint64_t baseSize) {
    // Bound signature memory to ~250k entries (~6MB), including large BIN files.
    uint32_t block = 64;
    while (block < kMaxBlockSize && baseSize / block > 250000u) block *= 2;
    return block;
}
uint32_t RollingWeak(const uint8_t* p, uint32_t n) {
    uint32_t a = 0, b = 0;
    for (uint32_t i = 0; i < n; ++i) {
        a = (a + p[i]) & mask;
        b = (b + (n - i) * (uint32_t)p[i]) & mask;
    }
    return (b << 16) | a;
}
uint32_t RollingNext(uint32_t value, uint8_t leaving, uint8_t entering, uint32_t n) {
    uint32_t a = ((value & mask) - leaving + entering) & mask;
    uint32_t b = (((value >> 16) & mask) - n * (uint32_t)leaving + a) & mask;
    return (b << 16) | a;
}
uint64_t Strong64(const uint8_t* bytes, uint32_t n) {
    return ExtendStrong64(kStrongSeed, bytes, n);
}
bool BuildByteSignatures(uint64_t baseSize, const ByteRead& read,
                         uint32_t blockSize, std::vector<ByteSignature>& result) {
    result.clear();
    if (!blockSize || blockSize > kMaxBlockSize) return false;
    const uint64_t count = baseSize / blockSize + (baseSize % blockSize != 0);
    if (count > kMaxSignatures) return false;
    result.reserve(static_cast<size_t>(count));
    // Keep block boundaries aligned while amortizing seeks and ReadFile calls.
    const uint32_t batchSize = blockSize * (std::max)(1u, kReadBufferSize / blockSize);
    std::vector<uint8_t> buf(batchSize);
    for (uint64_t off = 0; off < baseSize;) {
        const auto bytes = static_cast<uint32_t>((std::min)(uint64_t(batchSize), baseSize - off));
        if (read(off, buf.data(), bytes) != bytes) return false;
        for (uint32_t start = 0; start < bytes;) {
            const auto length = (std::min)(blockSize, bytes - start);
            const auto* data = buf.data() + start;
            result.push_back({off + start, length, RollingWeak(data, length), Strong64(data, length)});
            start += length;
        }
        off += bytes;
    }
    return true;
}
bool BuildBytePlan(uint64_t newSize, const ByteRead& read,
                   uint32_t blockSize, const std::vector<ByteSignature>& signatures,
                   const std::vector<uint8_t>& prefix, std::vector<ByteOp>& result) {
    result.clear();
    if (!blockSize || blockSize > kMaxBlockSize || signatures.size() > kMaxSignatures)
        return false;
    if (newSize == 0) return true;
    ReaderCache src(newSize, read);
    std::unordered_map<uint32_t, size_t> index;
    std::unordered_map<SignatureKey, size_t, SignatureKeyHash> collisions;
    index.reserve(signatures.size());
    for (size_t i = 0; i < signatures.size(); ++i) {
        const auto& sig = signatures[i];
        if (sig.length != blockSize) continue;
        const auto [first, inserted] = index.try_emplace(sig.weak, i);
        if (!inserted && signatures[first->second].strong != sig.strong)
            collisions.try_emplace(SignatureKey{sig.weak, sig.strong}, i);
    }
    uint64_t pos = 0, literalStart = 0;
    // Byte-accurate prefix handling: particularly useful for a one-byte insertion
    // in a short text header ("Barcode" -> "Barcodee").
    if (!prefix.empty() && newSize) {
        uint64_t k = 0;
        const uint64_t common = (std::min)(newSize, uint64_t(prefix.size()));
        while (k < common && src.Get(k) == prefix[static_cast<size_t>(k)] && !src.failed) ++k;
        if (src.failed) return false;
        if (!PushOp(result, ByteOp::Copy, 0, 0, k)) return false;
        pos = literalStart = k;
        if (k < common) {
            unsigned bestCost = 1000; uint32_t bestNew = 0, bestOld = 0;
            // Discover small insertions/deletions/replacements within the prefix.
            for (uint32_t skipNew = 0; skipNew <= 8; ++skipNew) {
                for (uint32_t skipOld = 0; skipOld <= 8; ++skipOld) {
                    if (!skipNew && !skipOld) continue;
                    if (skipNew >= newSize - k || skipOld >= prefix.size() - k) continue;
                    const uint64_t ni = k + skipNew, oi = k + skipOld;
                    uint32_t check = (uint32_t)(std::min)(uint64_t(8),
                        (std::min)(newSize - ni, uint64_t(prefix.size()) - oi));
                    if (check < 4) continue;
                    bool matches = true;
                    for (uint32_t j = 0; j < check; ++j) {
                        if (src.Get(ni+j) != prefix[(size_t)(oi+j)]) { matches = false; break; }
                    }
                    if (matches && skipNew + skipOld < bestCost) {
                        bestCost = skipNew + skipOld; bestNew = skipNew; bestOld = skipOld;
                    }
                }
            }
            if (src.failed) return false;
            if (bestCost != 1000) {
                const uint64_t newOffset = pos + bestNew, oldOffset = pos + bestOld;
                const uint64_t available = (std::min)(newSize - newOffset,
                                                        uint64_t(prefix.size()) - oldOffset);
                uint64_t copyLen = 0;
                while (copyLen < available &&
                       src.Get(newOffset + copyLen) == prefix[static_cast<size_t>(oldOffset + copyLen)] &&
                       !src.failed) ++copyLen;
                if (src.failed ||
                    !PushOp(result, ByteOp::Literal, pos, 0, bestNew) ||
                    !PushOp(result, ByteOp::Copy, newOffset, oldOffset, copyLen)) return false;
                pos += bestNew + copyLen;
                literalStart = pos;
            }
        }
    }
    // Advance the checksum window in place. Hash its two spans in file order
    // only when the weak checksum finds a possible match.
    std::vector<uint8_t> window;
    uint32_t head = 0;
    uint32_t weak = 0;
    bool haveWeak = false;
    while (!index.empty() && newSize - pos >= blockSize) {
        if (!haveWeak) {
            window.resize(blockSize);
            if (!src.Fill(pos, blockSize, window.data())) return false;
            weak = RollingWeak(window.data(), blockSize);
            head = 0;
            haveWeak = true;
        }
        size_t chosen = signatures.size();
        const auto candidate = index.find(weak);
        if (candidate != index.end()) {
            const auto strong = ExtendStrong64(
                Strong64(window.data() + head, blockSize - head), window.data(), head);
            if (signatures[candidate->second].strong == strong) {
                chosen = candidate->second;
            } else {
                const auto match = collisions.find(SignatureKey{weak, strong});
                if (match != collisions.end()) chosen = match->second;
            }
            // Prefer a contiguous source range for repeated blocks.
            if (!result.empty() && result.back().kind == ByteOp::Copy &&
                result.back().destination + result.back().length == pos) {
                const uint64_t contiguous = result.back().source + result.back().length;
                const uint64_t next = contiguous / blockSize;
                if (contiguous % blockSize == 0 && next < signatures.size()) {
                    const auto& sig = signatures[static_cast<size_t>(next)];
                    if (sig.sourceOffset == contiguous && sig.length == blockSize &&
                        sig.weak == weak && sig.strong == strong) chosen = static_cast<size_t>(next);
                }
            }
        }
        if (chosen != signatures.size()) {
            if (!PushOp(result, ByteOp::Literal, literalStart, 0, pos - literalStart) ||
                !PushOp(result, ByteOp::Copy, pos, signatures[chosen].sourceOffset, blockSize))
                return false;
            pos += blockSize;
            literalStart = pos;
            haveWeak = false;
        } else {
            ++pos;
            if (newSize - pos >= blockSize) {
                const uint8_t next = src.Get(pos + blockSize - 1);
                if (src.failed) return false;
                weak = RollingNext(weak, window[head], next, blockSize);
                window[head] = next;
                if (++head == blockSize) head = 0;
            }
        }
    }
    // Reuse an unchanged short final base block even after an insertion shifts
    // all offsets. Without this, up to blockSize-1 tail bytes are retransmitted.
    if (index.empty() && newSize - pos >= blockSize)
        pos = newSize - (blockSize - 1);
    const uint64_t remain = newSize - pos;
    if (remain != 0) {
        const auto tail = std::find_if(signatures.begin(), signatures.end(),
            [remain](const ByteSignature& sig) { return sig.length == remain; });
        if (tail != signatures.end()) {
            const auto count = static_cast<uint32_t>(remain);
            window.resize(count);
            if (!src.Fill(pos, count, window.data())) return false;
            const auto weakTail = RollingWeak(window.data(), count);
            const auto strongTail = Strong64(window.data(), count);
            const auto match = std::find_if(tail, signatures.end(), [&](const ByteSignature& sig) {
                return sig.length == count && sig.weak == weakTail && sig.strong == strongTail;
            });
            if (match != signatures.end()) {
                if (!PushOp(result, ByteOp::Literal, literalStart, 0, pos - literalStart) ||
                    !PushOp(result, ByteOp::Copy, pos, match->sourceOffset, remain)) return false;
                literalStart = newSize;
            }
        }
    }
    return PushOp(result, ByteOp::Literal, literalStart, 0, newSize - literalStart);
}
} // namespace fsyn
