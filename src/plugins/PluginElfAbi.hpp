#pragma once

#include "plugins/PluginAbiHash.hpp"

#include <QString>

#include <cstdint>
#include <type_traits>

namespace lerp::shell::plugin {

inline constexpr std::uint32_t kPluginElfAbiVersion = 1u;
inline constexpr std::uint32_t kPluginElfAbiNoteType = 1u;
inline constexpr std::uint32_t kPluginElfAbiNoteNameSize = 9u; // "LERP_ABI\0"

// Build-time SHA-256 signature of PluginTypes.hpp + PluginApi.hpp + SDK.hpp + LERPKIT_ABI_TAG.
inline constexpr std::uint32_t kPluginElfApiSignature = kGeneratedPluginApiSignature;

// QtCore-only mirror of PluginAbiInfo (identical binary layout) so CLI tools
// can inspect .note.lerp.abi without pulling in QtGui or QtQuick.
struct ElfAbiInfo {
    std::uint32_t abiVersion = 0;
    std::uint32_t qtMajor = 0;
    std::uint32_t qtMinor = 0;
    std::uint32_t apiSignature = 0;
};
static_assert(std::is_standard_layout_v<ElfAbiInfo> && std::is_trivially_copyable_v<ElfAbiInfo>,
              "ElfAbiInfo must remain a C-compatible ABI struct");
static_assert(sizeof(ElfAbiInfo) == 16u, "ElfAbiInfo must remain 16 bytes");

struct ElfAbiCheckResult {
    enum class Status : std::uint8_t {
        Valid = 0,
        MissingNote,
        Mismatch,
        InvalidElf,
    };

    Status status = Status::InvalidElf;
    QString error;
    bool hasInfo = false;
    ElfAbiInfo info{};
};

// Pure-C++ pre-dlopen ELF64 .note.lerp.abi verification (QtCore only).
[[nodiscard]] ElfAbiCheckResult inspectPluginElfAbi(
    const QString& path,
    std::uint32_t expectedApiSignature = kPluginElfApiSignature);

} // namespace lerp::shell::plugin
