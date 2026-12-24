#ifndef CORE_RECOMPILER_SRC_GUESTIMAGE_HPP
#define CORE_RECOMPILER_SRC_GUESTIMAGE_HPP

#include "Translator.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rx {

enum class ObjectFormat {
    Elf,
    MachO,
};

enum class FixupKind {
    Image,
    Symbol,
};

struct ImageFixup {
    std::uint64_t offset = 0;
    FixupKind kind = FixupKind::Image;
    std::string symbol;
    std::int64_t addend = 0;
    bool weak = false;
};

struct ImageTls {
    std::uint64_t address = 0;
    std::uint64_t fileSize = 0;
    std::uint64_t memorySize = 0;
    std::uint64_t alignment = 0;
};

struct GuestFileSegment {
    std::uint64_t address = 0;
    std::uint64_t fileOffset = 0;
    std::uint64_t fileSize = 0;
    std::uint64_t memorySize = 0;
};

struct GuestImageLayout {
    std::uint64_t low = 0;
    std::uint64_t entry = 0;
    std::uint64_t virtualSize = 0;
    std::vector<std::uint8_t> bytes;
    std::vector<GuestFileSegment> segments;
    std::vector<ImageFixup> fixups;
    std::optional<ImageTls> tls;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> processParameters;
    std::size_t skippedRelocations = 0;
};

GuestImageLayout ReadGuestImage(const std::filesystem::path& input);
GuestImageLayout ReadGuestImageMetadata(const std::filesystem::path& input);
void WriteGuestImageFromFile(const std::filesystem::path& input, const std::filesystem::path& directory, ObjectFormat format, std::uint64_t entry);
JumpImports ReadJumpImports(const std::filesystem::path& input, const std::function<void(std::uint64_t)>& imagePointer = {});
JumpImports FindJumpImports(const GuestImageLayout& layout);
void WriteGuestImage(const GuestImageLayout& layout, const std::filesystem::path& directory, ObjectFormat format, std::uint64_t entry);

}

#endif
