#ifndef TOOLS_IOS_CONVERT_NATIVEOBJECT_HPP
#define TOOLS_IOS_CONVERT_NATIVEOBJECT_HPP

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>

namespace RxConvert {

inline std::uint32_t LittleEndian32(const std::array<unsigned char, 32>& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

inline bool IsArm64MachObject(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error || !std::filesystem::is_regular_file(status)) return false;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size < 32) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::array<unsigned char, 32> header{};
    input.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (input.gcount() != static_cast<std::streamsize>(header.size())) return false;
    constexpr std::uint32_t MachO64LittleEndian = 0xfeedfacfu;
    constexpr std::uint32_t CpuArm64 = 0x0100000cu;
    constexpr std::uint32_t FileTypeObject = 1u;
    if (LittleEndian32(header, 0) != MachO64LittleEndian || LittleEndian32(header, 4) != CpuArm64 ||
        LittleEndian32(header, 12) != FileTypeObject) return false;
    const auto commandCount = LittleEndian32(header, 16);
    const auto commandBytes = LittleEndian32(header, 20);
    if (commandCount == 0 || commandBytes < 8 || commandBytes > size - header.size() || commandCount > commandBytes / 8)
        return false;
    std::uint64_t remaining = commandBytes;
    for (std::uint32_t index = 0; index < commandCount; ++index) {
        std::array<unsigned char, 8> command{};
        input.read(reinterpret_cast<char*>(command.data()), static_cast<std::streamsize>(command.size()));
        if (input.gcount() != static_cast<std::streamsize>(command.size())) return false;
        const auto length = static_cast<std::uint32_t>(command[4]) |
            (static_cast<std::uint32_t>(command[5]) << 8) |
            (static_cast<std::uint32_t>(command[6]) << 16) |
            (static_cast<std::uint32_t>(command[7]) << 24);
        if (length < command.size() || length > remaining) return false;
        remaining -= length;
        input.seekg(static_cast<std::streamoff>(length - command.size()), std::ios::cur);
        if (!input) return false;
    }
    return remaining == 0;
}

}

#endif
