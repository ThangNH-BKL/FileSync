#pragma once

#include "ExeCopyPolicy.h"
#include <windows.h>
#include <string>
#include <string_view>

namespace fsyn::managed_update {

struct TransactionPaths {
    std::wstring worker;
    std::wstring staged;
    std::wstring backup;
    std::wstring journal;
    std::wstring controller;
    std::wstring controllerStaged;
    std::wstring controllerBackup;
};

enum class State { NoTransaction, Updated, RolledBack, Rejected, RecoveryRequired };

struct Outcome {
    State state = State::NoTransaction;
    std::wstring job;
    DWORD error = ERROR_SUCCESS;
};

using WorkerControl = DWORD (*)(std::wstring_view);

// The caller validates the protected paths, authorizes the candidate, and
// holds the enrollment mutex for staging, transaction, and result publication.
Outcome ApplyTransaction(const TransactionPaths& paths, std::wstring_view job,
                         std::wstring_view sourceId, const exe_copy::Digest& stagedDigest,
                         bool updateController = true);
// The local caller must authorize its maintenance callback before invoking this entry point.
Outcome ApplyLocalTransaction(const TransactionPaths& paths, std::wstring_view job,
                              const exe_copy::Digest& stagedDigest, WorkerControl control);
Outcome RecoverTransaction(const TransactionPaths& paths, WorkerControl control = nullptr);

// Call after reporting the completed transaction's result.
DWORD AcknowledgeTransaction(const TransactionPaths& paths);

}
