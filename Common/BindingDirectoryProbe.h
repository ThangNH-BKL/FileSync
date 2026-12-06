#pragma once
// Portable classifier for GetFileAttributesW on the HostKey binding parent.
// On Windows a not-yet-created directory is EXPECTED for the very first
// client of a newly initialized ServerRoot. Never treat ACCESS_DENIED,
// reparse points or ordinary files as an empty / missing directory.
#include <cstdint>
namespace fsyn { namespace binding_directory_probe {
enum class State : std::uint8_t {
    Missing,        // ERROR_FILE_NOT_FOUND / ERROR_PATH_NOT_FOUND only
    Directory,      // real existing directory, enumerate for collisions
    Unsafe,         // regular file or reparse point
    Inaccessible    // e.g. ACCESS_DENIED, network/disk error
};
constexpr std::uint32_t kInvalidAttributes = 0xFFFFFFFFu;
constexpr std::uint32_t kDirectoryAttribute = 0x10u;
constexpr std::uint32_t kReparseAttribute = 0x400u;
constexpr std::uint32_t kFileNotFound = 2u;
constexpr std::uint32_t kPathNotFound = 3u;
inline constexpr State Classify(std::uint32_t attributes,
                                std::uint32_t win32Error = 0u) noexcept {
    if (attributes == kInvalidAttributes) {
        if (win32Error == kFileNotFound || win32Error == kPathNotFound)
            return State::Missing;
        return State::Inaccessible;
    }
    if ((attributes & kReparseAttribute) != 0u ||
        (attributes & kDirectoryAttribute) == 0u)
        return State::Unsafe;
    return State::Directory;
}
}} // namespace fsyn::binding_directory_probe
