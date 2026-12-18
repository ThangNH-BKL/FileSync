#include "pch.h"
#include "ManagedUpdateTrust.h"
#include "ExeCopyWin.h"
#include <softpub.h>
#include <wintrust.h>
#include <mssip.h>
#include <cstring>
#include <new>

#pragma comment(lib, "Wintrust.lib")

namespace fsyn::managed_update {
namespace {

int HexValue(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

DWORD ReadApprovalList(const std::wstring& path, std::vector<exe_copy::Digest>& records) {
    if (path.empty()) return ERROR_SUCCESS;
    exe_copy::Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : error;
    }
    if (!exe_copy::PlainHandle(file.h)) return ERROR_INVALID_DATA;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.h, &size)) return GetLastError();
    constexpr DWORD MaxApprovalBytes = 64 * 1024;
    if (size.QuadPart < 0 || size.QuadPart > MaxApprovalBytes) return ERROR_INVALID_DATA;
    std::string content(static_cast<size_t>(size.QuadPart), '\0');
    DWORD count = 0;
    if (!ReadFile(file.h, content.data(), static_cast<DWORD>(content.size()), &count, nullptr))
        return GetLastError();
    if (count != content.size()) return ERROR_READ_FAULT;

    std::string_view remaining(content);
    if (remaining.substr(0, 3) == "\xEF\xBB\xBF") remaining.remove_prefix(3);
    while (!remaining.empty()) {
        const size_t newline = remaining.find('\n');
        auto line = remaining.substr(0, newline);
        remaining.remove_prefix(newline == std::string_view::npos ? remaining.size() : newline + 1);
        const size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) continue;
        const size_t last = line.find_last_not_of(" \t\r");
        exe_copy::Digest record{};
        if (!HexDigestFromText(line.substr(first, last - first + 1), record)) return ERROR_INVALID_DATA;
        records.push_back(record);
    }
    return ERROR_SUCCESS;
}

bool ReadAt(HANDLE file, LONGLONG position, void* data, DWORD length) {
    LARGE_INTEGER offset{};
    offset.QuadPart = position;
    DWORD read = 0;
    return SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) &&
           ReadFile(file, data, length, &read, nullptr) && read == length;
}

bool CheckImage(HANDLE file, IMAGE_NT_HEADERS64& headers, LONGLONG& length) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < static_cast<LONGLONG>(sizeof(IMAGE_DOS_HEADER)) ||
        static_cast<ULONGLONG>(size.QuadPart) > exe_copy::MaxExeBytes) return false;
    IMAGE_DOS_HEADER dos{};
    if (!ReadAt(file, 0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(dos)) ||
        dos.e_lfanew > size.QuadPart - static_cast<LONGLONG>(sizeof(headers)) ||
        !ReadAt(file, dos.e_lfanew, &headers, sizeof(headers))) return false;
    const auto& header = headers.FileHeader;
    const auto& optional = headers.OptionalHeader;
    if (headers.Signature != IMAGE_NT_SIGNATURE || header.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        header.SizeOfOptionalHeader != sizeof(optional) || optional.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        !(header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) || (header.Characteristics & IMAGE_FILE_DLL) ||
        !header.NumberOfSections || header.NumberOfSections > 96) return false;
    length = size.QuadPart;
    return true;
}

bool StrongDigest(const char* oid) {
    return oid && (std::strcmp(oid, szOID_NIST_sha256) == 0 || std::strcmp(oid, szOID_NIST_sha384) == 0 ||
                   std::strcmp(oid, szOID_NIST_sha512) == 0);
}

template<class Procedure>
Procedure TrustHelper(HMODULE module, const char* name) {
    const FARPROC address = GetProcAddress(module, name);
    Procedure procedure = nullptr;
    static_assert(sizeof(address) == sizeof(procedure));
    std::memcpy(&procedure, &address, sizeof(procedure));
    return procedure;
}

DWORD CheckSignedPublisher(const std::wstring& path, HANDLE file, const IMAGE_NT_HEADERS64& image,
                           LONGLONG length, const std::vector<exe_copy::Digest>& pins) {
    // Only an embedded signature for this PE can authorize an update. A
    // catalog installed by another product does not establish release intent.
    const auto& optional = image.OptionalHeader;
    const auto& signature = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY];
    if (optional.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_SECURITY ||
        signature.VirtualAddress < optional.SizeOfHeaders || signature.Size < 8 ||
        static_cast<LONGLONG>(signature.VirtualAddress) + signature.Size != length)
        return ERROR_INVALID_IMAGE_HASH;

    WINTRUST_FILE_INFO item{};
    item.cbStruct = sizeof(item);
    item.pcwszFilePath = path.c_str();
    item.hFile = file;
    WINTRUST_DATA request{};
    request.cbStruct = sizeof(request);
    request.dwUIChoice = WTD_UI_NONE;
    request.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    request.dwUnionChoice = WTD_CHOICE_FILE;
    request.pFile = &item;
    request.dwStateAction = WTD_STATEACTION_VERIFY;
    // Keep a job from inducing outbound certificate retrieval as SYSTEM.
    // Windows must have the chain and revocation information it needs cached.
    request.dwProvFlags = WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT | WTD_CACHE_ONLY_URL_RETRIEVAL |
                          WTD_DISABLE_MD2_MD4;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    if (!exe_copy::Rewind(file)) return GetLastError();
    const auto noWindow = reinterpret_cast<HWND>(INVALID_HANDLE_VALUE);
    const LONG outcome = WinVerifyTrust(noWindow, &action, &request);
    DWORD result = static_cast<DWORD>(outcome);
    if (outcome == ERROR_SUCCESS) {
        result = ERROR_INVALID_IMAGE_HASH;
        const HMODULE module = GetModuleHandleW(L"wintrust.dll");
        const auto providerFromState = module ? TrustHelper<decltype(&WTHelperProvDataFromStateData)>(
            module, "WTHelperProvDataFromStateData") : nullptr;
        const auto signerFromProvider = module ? TrustHelper<decltype(&WTHelperGetProvSignerFromChain)>(
            module, "WTHelperGetProvSignerFromChain") : nullptr;
        auto* provider = providerFromState ? providerFromState(request.hWVTStateData) : nullptr;
        auto* signer = provider && signerFromProvider ? signerFromProvider(provider, 0, FALSE, 0) : nullptr;
        const auto* signedData = provider && provider->pPDSip ? provider->pPDSip->psIndirectData : nullptr;
        if (signer && signer->dwError == ERROR_SUCCESS && signer->psSigner &&
            StrongDigest(signer->psSigner->HashAlgorithm.pszObjId) && signedData &&
            StrongDigest(signedData->DigestAlgorithm.pszObjId) && signer->csCertChain && signer->pasCertChain) {
            const auto* leaf = signer->pasCertChain[0].pCert;
            exe_copy::Digest pin{};
            if (leaf && leaf->pbCertEncoded && leaf->cbCertEncoded &&
                Sha256::HashBuffer(leaf->pbCertEncoded, leaf->cbCertEncoded, pin.data()) &&
                std::find(pins.begin(), pins.end(), pin) != pins.end())
                result = ERROR_SUCCESS;
        }
    }
    request.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(noWindow, &action, &request);
    return result;
}

} // namespace

bool HexDigestFromText(std::string_view text, exe_copy::Digest& digest) noexcept {
    if (text.size() != digest.size() * 2) return false;
    exe_copy::Digest parsed{};
    for (size_t i = 0; i < parsed.size(); ++i) {
        const int upper = HexValue(text[i * 2]);
        const int lower = HexValue(text[i * 2 + 1]);
        if (upper < 0 || lower < 0) return false;
        parsed[i] = static_cast<uint8_t>((upper << 4) | lower);
    }
    digest = parsed;
    return true;
}

DWORD CheckPackageTrust(const std::wstring& stagedPath, const exe_copy::Digest& expected,
                        const std::wstring& approvedHashesPath, const std::wstring& signerPinsPath) noexcept {
    try {
        exe_copy::Handle file(CreateFileW(stagedPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file) return GetLastError();
        if (!exe_copy::PlainHandle(file.h)) return ERROR_INVALID_DATA;
        IMAGE_NT_HEADERS64 image{};
        LONGLONG length = 0;
        if (!CheckImage(file.h, image, length)) return ERROR_BAD_EXE_FORMAT;
        exe_copy::Digest actual{};
        if (!exe_copy::Hash(file.h, actual)) return ERROR_READ_FAULT;
        if (actual != expected) return ERROR_CRC;

        std::vector<exe_copy::Digest> approvals;
        if (const DWORD error = ReadApprovalList(approvedHashesPath, approvals)) return error;
        if (std::find(approvals.begin(), approvals.end(), actual) != approvals.end()) return ERROR_SUCCESS;
        std::vector<exe_copy::Digest> pins;
        if (const DWORD error = ReadApprovalList(signerPinsPath, pins)) return error;
        if (pins.empty()) return ERROR_ACCESS_DENIED;
        return CheckSignedPublisher(stagedPath, file.h, image, length, pins);
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    } catch (...) {
        return ERROR_GEN_FAILURE;
    }
}

} // namespace fsyn::managed_update
