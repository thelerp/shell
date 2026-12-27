#include "plugins/PluginElfAbi.hpp"

#include <QByteArray>
#include <QFile>
#include <QtGlobal>

#include <bit>
#include <cstddef>
#include <cstring>
#include <elf.h>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

namespace lerp::shell::plugin {

using namespace Qt::StringLiterals;

namespace {

constexpr std::uint64_t kMaxElfSectionReadBytes = 4u * 1024u * 1024u;
constexpr std::uint64_t kMaxElfNoteReadBytes = 64u * 1024u;
constexpr std::uint64_t kMaxElfSectionCount = 65535u;
constexpr std::uint64_t kMaxElfProgramHeaderCount = 1024u;

constexpr std::uint16_t kExpectedElfMachine =
#if defined(__x86_64__)
    EM_X86_64;
#elif defined(__aarch64__)
    EM_AARCH64;
#elif defined(__riscv) && (__riscv_xlen == 64)
    EM_RISCV;
#else
    EM_NONE;
#endif

[[nodiscard]] bool checkedElfRange(std::uint64_t offset, std::uint64_t size, std::uint64_t totalSize) noexcept {
    return offset <= totalSize && size <= totalSize - offset;
}

[[nodiscard]] bool readElfExactAt(QFile& file,
                                  std::uint64_t fileSize,
                                  std::uint64_t offset,
                                  void* dst,
                                  std::size_t size) {
    if (!checkedElfRange(offset, size, fileSize)) return false;
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<qint64>::max())) return false;
    if (!file.seek(static_cast<qint64>(offset))) return false;
    std::size_t total = 0;
    auto* out = static_cast<char*>(dst);
    while (total < size) {
        const qint64 n = file.read(out + total, static_cast<qint64>(size - total));
        if (n <= 0) return false;
        total += static_cast<std::size_t>(n);
    }
    return true;
}

[[nodiscard]] std::optional<QByteArray> readElfBytesAt(QFile& file,
                                                       std::uint64_t fileSize,
                                                       std::uint64_t offset,
                                                       std::uint64_t size,
                                                       std::uint64_t maxBytes) {
    if (size > maxBytes || !checkedElfRange(offset, size, fileSize)) return std::nullopt;
    QByteArray buffer;
    buffer.resize(static_cast<qsizetype>(size));
    if (size > 0 && !readElfExactAt(file, fileSize, offset, buffer.data(), static_cast<std::size_t>(size))) {
        return std::nullopt;
    }
    return buffer;
}

[[nodiscard]] std::string_view elfSectionName(const QByteArray& shstrtab, std::uint32_t nameOffset) noexcept {
    if (nameOffset >= static_cast<std::uint64_t>(shstrtab.size())) return {};
    const char* start = shstrtab.constData() + nameOffset;
    const std::size_t maxLen = static_cast<std::size_t>(shstrtab.size()) - nameOffset;
    const void* nul = std::memchr(start, '\0', maxLen);
    if (!nul) return {};
    return std::string_view(start, static_cast<std::size_t>(static_cast<const char*>(nul) - start));
}

[[nodiscard]] std::optional<ElfAbiCheckResult> parseLerpAbiNoteBlock(const QByteArray& bytes,
                                                                     std::uint64_t noteAlign,
                                                                     bool dedicatedLerpSection,
                                                                     std::uint32_t expectedApiSignature) {
    using Status = ElfAbiCheckResult::Status;
    const std::uint64_t alignMask = (noteAlign == 8u) ? 7u : 3u;
    const std::size_t total = static_cast<std::size_t>(bytes.size());
    std::size_t pos = 0;

    while (pos + sizeof(Elf64_Nhdr) <= total) {
        Elf64_Nhdr nhdr{};
        std::memcpy(&nhdr, bytes.constData() + pos, sizeof(nhdr));
        pos += sizeof(nhdr);

        const std::uint64_t nameSz = nhdr.n_namesz;
        const std::uint64_t descSz = nhdr.n_descsz;
        if (nameSz > std::numeric_limits<std::uint64_t>::max() - alignMask
            || descSz > std::numeric_limits<std::uint64_t>::max() - alignMask) {
            return dedicatedLerpSection
                ? std::optional<ElfAbiCheckResult>{{Status::InvalidElf, u"corrupt .note.lerp.abi note size"_s, false, {}}}
                : std::nullopt;
        }
        const std::uint64_t namePadded = (nameSz + alignMask) & ~alignMask;
        const std::uint64_t descPadded = (descSz + alignMask) & ~alignMask;
        if (namePadded > total - pos) {
            return dedicatedLerpSection
                ? std::optional<ElfAbiCheckResult>{{Status::InvalidElf, u"truncated .note.lerp.abi note name"_s, false, {}}}
                : std::nullopt;
        }
        const std::size_t nameOffset = pos;
        pos += static_cast<std::size_t>(namePadded);
        if (descPadded > total - pos) {
            return dedicatedLerpSection
                ? std::optional<ElfAbiCheckResult>{{Status::InvalidElf, u"truncated .note.lerp.abi note payload"_s, false, {}}}
                : std::nullopt;
        }
        const std::size_t descOffset = pos;
        pos += static_cast<std::size_t>(descPadded);

        if (nhdr.n_type == kPluginElfAbiNoteType && nhdr.n_namesz == kPluginElfAbiNoteNameSize
            && std::memcmp(bytes.constData() + nameOffset, "LERP_ABI\0", kPluginElfAbiNoteNameSize) == 0) {
            if (nhdr.n_descsz != sizeof(ElfAbiInfo)) {
                return ElfAbiCheckResult{
                    Status::Mismatch,
                    u"plugin ELF ABI note payload size mismatch (%1 != %2)"_s
                        .arg(nhdr.n_descsz).arg(sizeof(ElfAbiInfo)),
                    false,
                    {},
                };
            }
            ElfAbiInfo info{};
            std::memcpy(&info, bytes.constData() + descOffset, sizeof(info));
            if (info.abiVersion != kPluginElfAbiVersion) {
                return ElfAbiCheckResult{
                    Status::Mismatch,
                    u"plugin ABI version mismatch (plugin=%1, host=%2)"_s
                        .arg(info.abiVersion).arg(kPluginElfAbiVersion),
                    true,
                    info,
                };
            }
            if (info.qtMajor != static_cast<std::uint32_t>(QT_VERSION_MAJOR)
                || info.qtMinor > static_cast<std::uint32_t>(QT_VERSION_MINOR)) {
                return ElfAbiCheckResult{
                    Status::Mismatch,
                    u"plugin Qt ABI mismatch (plugin requires Qt %1.%2+, host has Qt %3.%4)"_s
                        .arg(info.qtMajor).arg(info.qtMinor)
                        .arg(QT_VERSION_MAJOR).arg(QT_VERSION_MINOR),
                    true,
                    info,
                };
            }
            if (info.apiSignature != expectedApiSignature) {
                return ElfAbiCheckResult{
                    Status::Mismatch,
                    u"plugin IPluginContext API signature mismatch (plugin=0x%1, host=0x%2)"_s
                        .arg(info.apiSignature, 8, 16, QLatin1Char('0'))
                        .arg(expectedApiSignature, 8, 16, QLatin1Char('0')),
                    true,
                    info,
                };
            }
            return ElfAbiCheckResult{Status::Valid, {}, true, info};
        }
    }

    if (dedicatedLerpSection) {
        return ElfAbiCheckResult{Status::InvalidElf, u"malformed .note.lerp.abi section"_s, false, {}};
    }
    return std::nullopt;
}

} // namespace

ElfAbiCheckResult inspectPluginElfAbi(const QString& path, std::uint32_t expectedApiSignature) {
    using Status = ElfAbiCheckResult::Status;
    QFile file(path);
    if (!file.exists()) {
        return {Status::InvalidElf, u"file not found: "_s + path, false, {}};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return {Status::InvalidElf, u"unable to open plugin binary: "_s + file.errorString(), false, {}};
    }
    const qint64 rawSize = file.size();
    if (rawSize < static_cast<qint64>(sizeof(Elf64_Ehdr))) {
        return {Status::InvalidElf, u"plugin binary is truncated or not a valid ELF64 file"_s, false, {}};
    }
    const auto fileSize = static_cast<std::uint64_t>(rawSize);

    Elf64_Ehdr ehdr{};
    if (!readElfExactAt(file, fileSize, 0, &ehdr, sizeof(ehdr))) {
        return {Status::InvalidElf, u"failed to read ELF64 header"_s, false, {}};
    }
    if (ehdr.e_ident[EI_MAG0] != ELFMAG0 || ehdr.e_ident[EI_MAG1] != ELFMAG1
        || ehdr.e_ident[EI_MAG2] != ELFMAG2 || ehdr.e_ident[EI_MAG3] != ELFMAG3) {
        return {Status::InvalidElf, u"plugin binary is not an ELF file"_s, false, {}};
    }
    if (ehdr.e_ident[EI_CLASS] != ELFCLASS64) {
        return {Status::InvalidElf, u"plugin binary is not a 64-bit ELF shared object"_s, false, {}};
    }
    constexpr unsigned char kExpectedData =
        (std::endian::native == std::endian::little) ? ELFDATA2LSB : ELFDATA2MSB;
    if (ehdr.e_ident[EI_DATA] != kExpectedData) {
        return {Status::InvalidElf, u"plugin ELF endianness does not match host"_s, false, {}};
    }
    if (ehdr.e_ident[EI_VERSION] != EV_CURRENT || ehdr.e_version != EV_CURRENT) {
        return {Status::InvalidElf, u"unsupported ELF version"_s, false, {}};
    }
    if (ehdr.e_type != ET_DYN) {
        return {Status::InvalidElf, u"plugin ELF binary is not a shared object (ET_DYN)"_s, false, {}};
    }
    if (kExpectedElfMachine != EM_NONE && ehdr.e_machine != kExpectedElfMachine) {
        return {Status::InvalidElf, u"plugin ELF architecture does not match host"_s, false, {}};
    }
    if (ehdr.e_ehsize < sizeof(Elf64_Ehdr)) {
        return {Status::InvalidElf, u"corrupt ELF64 header size"_s, false, {}};
    }

    if (ehdr.e_shoff != 0) {
        if (ehdr.e_shentsize != sizeof(Elf64_Shdr)) {
            return {Status::InvalidElf, u"corrupt ELF64 section header entry size"_s, false, {}};
        }
        std::uint64_t shnum = ehdr.e_shnum;
        if (shnum == 0) {
            Elf64_Shdr sh0{};
            if (!readElfExactAt(file, fileSize, ehdr.e_shoff, &sh0, sizeof(sh0))) {
                return {Status::InvalidElf, u"truncated ELF64 section header table"_s, false, {}};
            }
            shnum = sh0.sh_size;
        }
        if (shnum == 0 || shnum > kMaxElfSectionCount) {
            return {Status::InvalidElf, u"invalid ELF64 section header count"_s, false, {}};
        }
        const std::uint64_t shTableBytes = shnum * sizeof(Elf64_Shdr);
        if (!checkedElfRange(ehdr.e_shoff, shTableBytes, fileSize)) {
            return {Status::InvalidElf, u"ELF64 section header table extends past end of file"_s, false, {}};
        }
        std::vector<Elf64_Shdr> shdrs(static_cast<std::size_t>(shnum));
        if (!readElfExactAt(file, fileSize, ehdr.e_shoff, shdrs.data(), static_cast<std::size_t>(shTableBytes))) {
            return {Status::InvalidElf, u"failed to read ELF64 section headers"_s, false, {}};
        }

        QByteArray shstrtab;
        std::uint32_t shstrndx = ehdr.e_shstrndx;
        if (shstrndx == SHN_XINDEX) {
            shstrndx = shdrs[0].sh_link;
        }
        if (shstrndx != SHN_UNDEF) {
            if (shstrndx >= shdrs.size()) {
                return {Status::InvalidElf, u"invalid ELF64 section string table index"_s, false, {}};
            }
            const auto& strSh = shdrs[shstrndx];
            const auto strBytes = readElfBytesAt(file, fileSize, strSh.sh_offset, strSh.sh_size, kMaxElfSectionReadBytes);
            if (!strBytes) {
                return {Status::InvalidElf, u"truncated or oversized ELF64 section string table"_s, false, {}};
            }
            shstrtab = *strBytes;
        }

        if (!shstrtab.isEmpty()) {
            for (const auto& sh : shdrs) {
                if (sh.sh_type != SHT_NOTE && sh.sh_type != SHT_PROGBITS) continue;
                if (elfSectionName(shstrtab, sh.sh_name) != ".note.lerp.abi") continue;
                const auto noteBytes = readElfBytesAt(file, fileSize, sh.sh_offset, sh.sh_size, kMaxElfNoteReadBytes);
                if (!noteBytes) {
                    return {Status::InvalidElf, u"truncated or oversized .note.lerp.abi section"_s, false, {}};
                }
                if (auto res = parseLerpAbiNoteBlock(*noteBytes, 4u, true, expectedApiSignature)) return *res;
            }
        }

        for (const auto& sh : shdrs) {
            if (sh.sh_type != SHT_NOTE || sh.sh_size == 0) continue;
            const auto noteBytes = readElfBytesAt(file, fileSize, sh.sh_offset, sh.sh_size, kMaxElfNoteReadBytes);
            if (!noteBytes) {
                return {Status::InvalidElf, u"truncated or oversized ELF64 SHT_NOTE section"_s, false, {}};
            }
            if (auto res = parseLerpAbiNoteBlock(*noteBytes, sh.sh_addralign == 8u ? 8u : 4u, false, expectedApiSignature)) {
                return *res;
            }
        }
    }

    if (ehdr.e_phoff != 0 && ehdr.e_phnum != 0) {
        if (ehdr.e_phentsize != sizeof(Elf64_Phdr) || ehdr.e_phnum > kMaxElfProgramHeaderCount) {
            return {Status::InvalidElf, u"corrupt ELF64 program header table"_s, false, {}};
        }
        const std::uint64_t phTableBytes = static_cast<std::uint64_t>(ehdr.e_phnum) * sizeof(Elf64_Phdr);
        if (!checkedElfRange(ehdr.e_phoff, phTableBytes, fileSize)) {
            return {Status::InvalidElf, u"ELF64 program header table extends past end of file"_s, false, {}};
        }
        std::vector<Elf64_Phdr> phdrs(ehdr.e_phnum);
        if (!readElfExactAt(file, fileSize, ehdr.e_phoff, phdrs.data(), static_cast<std::size_t>(phTableBytes))) {
            return {Status::InvalidElf, u"failed to read ELF64 program headers"_s, false, {}};
        }
        for (const auto& ph : phdrs) {
            if (ph.p_type != PT_NOTE || ph.p_filesz == 0) continue;
            const auto noteBytes = readElfBytesAt(file, fileSize, ph.p_offset, ph.p_filesz, kMaxElfNoteReadBytes);
            if (!noteBytes) {
                return {Status::InvalidElf, u"truncated or oversized ELF64 PT_NOTE segment"_s, false, {}};
            }
            if (auto res = parseLerpAbiNoteBlock(*noteBytes, ph.p_align == 8u ? 8u : 4u, false, expectedApiSignature)) {
                return *res;
            }
        }
    }

    return {Status::MissingNote,
            u"no .note.lerp.abi section found (plugin will fall back to runtime symbol check)"_s,
            false,
            {}};
}

} // namespace lerp::shell::plugin
