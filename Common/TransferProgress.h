#pragma once
// Server-side, per-session file *verification* progress (not a byte counter).
// Pending includes candidate files in the initial snapshot and watcher events.
// A file counts as completed only after FILE_COMMITTED or the verified
// snapshot-only VERIFY_BATCH_ACK was successfully sent. Skip reasons are tracked separately.
// Pure C++17 to allow testing without Windows/MFC.
#include <cstdint>

namespace fsyn {
struct TransferProgress {
    enum class SkipReason {
        ClientDeletedBeforeTransfer,
        ClientDeletedDuringTransfer,
        RetentionPolicy
    };

    uint64_t completed = 0; // Server-verified and ACKed, including unchanged
    uint64_t updated = 0;   // Server-committed changed files
    uint64_t unchanged = 0; // Server-verified unchanged files
    uint64_t failed = 0;    // Rejected invalid queue entries; not completed
    uint64_t active = 0;    // In flight (0/1 per ClientSession)
    uint64_t pending = 0;   // Waiting, including deferred candidates
    uint64_t skipped = 0;   // All terminal skips; categories below explain why
    uint64_t skippedClientBeforeTransfer = 0;
    uint64_t skippedClientDuringTransfer = 0;
    uint64_t skippedByRetentionPolicy = 0;

    void RecordSkip(SkipReason reason) {
        ++skipped;
        switch (reason) {
        case SkipReason::ClientDeletedBeforeTransfer:
            ++skippedClientBeforeTransfer;
            break;
        case SkipReason::ClientDeletedDuringTransfer:
            ++skippedClientDuringTransfer;
            break;
        case SkipReason::RetentionPolicy:
            ++skippedByRetentionPolicy;
            break;
        }
    }

    uint64_t Processed() const { return completed + skipped; }
    uint64_t Total() const { return Processed() + failed + active + pending; }
    unsigned Percent() const {
        const uint64_t total = Total();
        return total ? static_cast<unsigned>((100.0L * Processed()) / total) : 0u;
    }
    unsigned Permille() const {
        const uint64_t total = Total();
        return total ? static_cast<unsigned>((1000.0L * Processed()) / total) : 0u;
    }
    void Accumulate(const TransferProgress& other) {
        completed += other.completed;
        updated += other.updated;
        unchanged += other.unchanged;
        failed += other.failed;
        active += other.active;
        pending += other.pending;
        skipped += other.skipped;
        skippedClientBeforeTransfer += other.skippedClientBeforeTransfer;
        skippedClientDuringTransfer += other.skippedClientDuringTransfer;
        skippedByRetentionPolicy += other.skippedByRetentionPolicy;
    }
    bool operator==(const TransferProgress& other) const {
        return completed == other.completed && updated == other.updated &&
               unchanged == other.unchanged && failed == other.failed &&
               active == other.active && pending == other.pending && skipped == other.skipped &&
               skippedClientBeforeTransfer == other.skippedClientBeforeTransfer &&
               skippedClientDuringTransfer == other.skippedClientDuringTransfer &&
               skippedByRetentionPolicy == other.skippedByRetentionPolicy;
    }
    bool operator!=(const TransferProgress& other) const { return !(*this == other); }
};
} // namespace fsyn
