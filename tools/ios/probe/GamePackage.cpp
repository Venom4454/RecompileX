#include "GamePackage.hpp"
#include "IpaArchive.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <zlib.h>

namespace RxIpa {

namespace {

constexpr std::size_t ChunkBytes = 1u << 20;
constexpr std::uint32_t MinimumOSLimit = 18u << 16;

constexpr std::array<std::uint32_t, 64> RoundConstants{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

std::uint32_t Rotate(std::uint32_t value, unsigned count) {
    return (value >> count) | (value << (32u - count));
}

using Bytes = std::span<const std::uint8_t>;

std::uint16_t Get16(Bytes bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 2) throw std::runtime_error("truncated archive or Mach-O field");
    return static_cast<std::uint16_t>(bytes[offset] | bytes[offset + 1] << 8);
}

std::uint32_t Get32(Bytes bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4) throw std::runtime_error("truncated archive or Mach-O field");
    return std::uint32_t(bytes[offset]) | std::uint32_t(bytes[offset + 1]) << 8 |
           std::uint32_t(bytes[offset + 2]) << 16 | std::uint32_t(bytes[offset + 3]) << 24;
}

void Put16(std::vector<std::uint8_t>& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>(value));
    output.push_back(static_cast<std::uint8_t>(value >> 8));
}

void Put32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) output.push_back(static_cast<std::uint8_t>(value >> shift));
}

std::uint16_t Narrow16(std::uint64_t value, const char* field) {
    if (value > std::numeric_limits<std::uint16_t>::max()) throw std::runtime_error(field);
    return static_cast<std::uint16_t>(value);
}

std::uint32_t Narrow32(std::uint64_t value, const char* field) {
    if (value > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error(field);
    return static_cast<std::uint32_t>(value);
}

std::size_t NarrowSize(std::uint64_t value, const char* field) {
    if (value > std::numeric_limits<std::size_t>::max()) throw std::runtime_error(field);
    return static_cast<std::size_t>(value);
}

void CheckCancelled(const StreamLimits& limits) {
    if (limits.cancelled && limits.cancelled->load(std::memory_order_relaxed))
        throw std::runtime_error("IPA operation cancelled");
}

class Progress {
public:
    Progress(const StreamLimits& limits, std::uint64_t total) : limits_(limits), total_(std::max<std::uint64_t>(total, 1)) {}
    void Advance(std::uint64_t bytes) {
        done_ = std::min(total_, done_ + bytes);
        CheckCancelled(limits_);
        if (limits_.progress) limits_.progress(done_, total_);
    }

private:
    const StreamLimits& limits_;
    std::uint64_t total_;
    std::uint64_t done_ = 0;
};

class Input {
public:
    explicit Input(const std::filesystem::path& path) {
        std::error_code error;
        const auto status = std::filesystem::symlink_status(path, error);
        if (error) throw std::runtime_error("cannot open input " + path.filename().string() + ": " + error.message());
        if (!std::filesystem::is_regular_file(status))
            throw std::runtime_error("input must be a regular file, not a symlink or special file: " + path.filename().string());
        size_ = std::filesystem::file_size(path);
        file_.open(path, std::ios::binary);
        if (!file_) throw std::runtime_error("cannot open input: " + path.filename().string());
    }

    std::uint64_t Size() const { return size_; }

    void ReadInto(std::uint64_t offset, std::uint8_t* destination, std::size_t length) {
        if (offset > size_ || size_ - offset < length) throw std::runtime_error("read beyond the end of the input file");
        if (offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()) ||
            length > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()))
            throw std::runtime_error("input offset is too large");
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(offset));
        if (!file_.read(reinterpret_cast<char*>(destination), static_cast<std::streamsize>(length)))
            throw std::runtime_error("cannot read the input file");
    }

    std::vector<std::uint8_t> Read(std::uint64_t offset, std::size_t length) {
        std::vector<std::uint8_t> bytes(length);
        if (length) ReadInto(offset, bytes.data(), length);
        return bytes;
    }

private:
    std::ifstream file_;
    std::uint64_t size_ = 0;
};

class Output {
public:
    explicit Output(const std::filesystem::path& path) : file_(path, std::ios::binary | std::ios::trunc) {
        if (!file_) throw std::runtime_error("cannot create the temporary archive");
    }

    std::uint64_t Offset() const { return offset_; }

    void Write(Bytes bytes, const StreamLimits& limits) {
        if (bytes.empty()) return;
        if (offset_ > limits.archiveBytes || limits.archiveBytes - offset_ < bytes.size())
            throw std::runtime_error("archive output exceeds the ZIP32 or configured size limit");
        file_.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!file_) throw std::runtime_error("cannot write the temporary archive");
        offset_ += bytes.size();
    }

    void Patch(std::uint64_t offset, Bytes bytes) {
        if (offset > offset_ || offset_ - offset < bytes.size()) throw std::runtime_error("archive patch is out of range");
        file_.seekp(static_cast<std::streamoff>(offset));
        file_.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file_.seekp(static_cast<std::streamoff>(offset_));
        if (!file_) throw std::runtime_error("cannot update the temporary archive");
    }

    void Close() {
        file_.flush();
        if (!file_) throw std::runtime_error("cannot finish the temporary archive");
        file_.close();
    }

private:
    std::ofstream file_;
    std::uint64_t offset_ = 0;
};

struct Member {
    std::string path;
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
    std::uint16_t time = 0;
    std::uint16_t date = 0;
    std::uint32_t crc = 0;
    std::uint32_t compressed = 0;
    std::uint32_t expanded = 0;
    std::uint64_t dataOffset = 0;
    std::uint32_t mode = 0;
    bool directory = false;
};

struct Directory {
    std::vector<Member> members;
    std::uint64_t expanded = 0;
    std::uint64_t compressed = 0;
};

std::string Fold(std::string path) {
    std::transform(path.begin(), path.end(), path.begin(), [](unsigned char character) {
        return static_cast<char>(character >= 'A' && character <= 'Z' ? character + 32 : character);
    });
    if (!path.empty() && path.back() == '/') path.pop_back();
    return path;
}

void ValidatePaths(const std::vector<Member>& members) {
    std::set<std::string> exact;
    std::map<std::string, bool> folded;
    for (const auto& member : members) {
        if (!SafePath(member.path) || !exact.insert(member.path).second)
            throw std::runtime_error("unsafe or duplicate ZIP path: " + member.path);
        if (!folded.emplace(Fold(member.path), member.directory).second)
            throw std::runtime_error("case-insensitive ZIP path collision: " + member.path);
    }
    for (const auto& [path, directory] : folded) {
        for (auto separator = path.find('/'); separator != std::string::npos; separator = path.find('/', separator + 1)) {
            const auto parent = folded.find(path.substr(0, separator));
            if (parent != folded.end() && !parent->second)
                throw std::runtime_error("ZIP file is also used as a parent directory: " + path);
        }
    }
}

void ValidateExtra(Bytes bytes, std::size_t offset, std::size_t length) {
    if (offset > bytes.size() || bytes.size() - offset < length) throw std::runtime_error("truncated ZIP extra field");
    const auto end = offset + length;
    while (offset < end) {
        if (end - offset < 4) throw std::runtime_error("truncated ZIP extra field header");
        const auto identifier = Get16(bytes, offset);
        const std::size_t fieldLength = Get16(bytes, offset + 2);
        offset += 4;
        if (fieldLength > end - offset) throw std::runtime_error("truncated ZIP extra field data");
        if (identifier == 0x0001) throw std::runtime_error("ZIP64 archives are not supported");
        offset += fieldLength;
    }
}

Directory ReadDirectory(Input& input, const StreamLimits& limits) {
    CheckCancelled(limits);
    const auto size = input.Size();
    if (size < 22 || size > limits.archiveBytes)
        throw std::runtime_error("ZIP archive size " + std::to_string(size) + " bytes is outside the configured archive limit of " +
            std::to_string(limits.archiveBytes) + " bytes (ZIP32 archive maximum 4294967294 bytes)");
    const auto tailLength = static_cast<std::size_t>(std::min<std::uint64_t>(size, 65557));
    const auto tailStart = size - tailLength;
    const auto tail = input.Read(tailStart, tailLength);
    std::optional<std::size_t> eocd;
    for (std::size_t position = tail.size() - 22;; --position) {
        if (Get32(tail, position) == 0x06054b50 && position + 22u + Get16(tail, position + 20) == tail.size()) {
            eocd = position;
            break;
        }
        if (position == 0) break;
    }
    if (!eocd) throw std::runtime_error("ZIP end-of-directory record is missing");
    const auto end = *eocd;
    if (Get16(tail, end + 4) || Get16(tail, end + 6) || Get16(tail, end + 8) != Get16(tail, end + 10))
        throw std::runtime_error("multi-disk ZIP archives are not supported");
    const auto count = Get16(tail, end + 10);
    const auto centralSize = Get32(tail, end + 12);
    const auto centralOffset = Get32(tail, end + 16);
    if (count == 0xffff || centralSize == 0xffffffffu || centralOffset == 0xffffffffu)
        throw std::runtime_error("ZIP64 archives are not supported");
    if (count > limits.entries || centralSize > limits.metadataBytes ||
        std::uint64_t(centralOffset) + centralSize > tailStart + end)
        throw std::runtime_error("ZIP central directory is outside the supported bounds");
    const auto central = input.Read(centralOffset, centralSize);
    Directory directory;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
    std::size_t cursor = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        CheckCancelled(limits);
        if (Get32(central, cursor) != 0x02014b50) throw std::runtime_error("invalid ZIP central directory record");
        Member member;
        member.flags = Get16(central, cursor + 8);
        member.method = Get16(central, cursor + 10);
        member.time = Get16(central, cursor + 12);
        member.date = Get16(central, cursor + 14);
        member.crc = Get32(central, cursor + 16);
        member.compressed = Get32(central, cursor + 20);
        member.expanded = Get32(central, cursor + 24);
        const std::size_t nameLength = Get16(central, cursor + 28);
        const std::size_t extraLength = Get16(central, cursor + 30);
        const std::size_t commentLength = Get16(central, cursor + 32);
        const auto diskStart = Get16(central, cursor + 34);
        const auto external = Get32(central, cursor + 38);
        const auto local = Get32(central, cursor + 42);
        const auto recordEnd = cursor + 46 + nameLength + extraLength + commentLength;
        if (recordEnd > central.size()) throw std::runtime_error("truncated ZIP central directory record");
        member.path.assign(reinterpret_cast<const char*>(central.data() + cursor + 46), nameLength);
        member.directory = !member.path.empty() && member.path.back() == '/';
        if (diskStart) throw std::runtime_error("multi-disk ZIP entry: " + member.path);
        ValidateExtra(central, cursor + 46 + nameLength, extraLength);
        const auto mode = external >> 16;
        const auto type = mode & 0170000u;
        if (type && type != 0100000u && type != 0040000u)
            throw std::runtime_error("ZIP symlinks and special files are rejected: " + member.path);
        if ((type == 0040000u && !member.directory) || (type == 0100000u && member.directory))
            throw std::runtime_error("ZIP entry path and file type disagree: " + member.path);
        member.mode = (member.directory ? 0040000u : 0100000u) | (mode & 0777u ? mode & 0777u : (member.directory ? 0755u : 0644u));
        const auto allowedFlags = static_cast<std::uint16_t>(0x0808u | (member.method == 8 ? 0x0006u : 0u));
        if ((member.flags & 1u) || (member.flags & ~allowedFlags) || (member.method != 0 && member.method != 8))
            throw std::runtime_error("encrypted, flagged or unsupported ZIP entry: " + member.path);
        if (member.directory && member.expanded) throw std::runtime_error("ZIP directory contains data: " + member.path);
        if (member.method == 0 && member.compressed != member.expanded) throw std::runtime_error("stored ZIP sizes disagree: " + member.path);
        if (member.expanded > limits.entryBytes || member.expanded > limits.expandedBytes ||
            directory.expanded > limits.expandedBytes - member.expanded)
            throw std::runtime_error("ZIP member " + member.path + " expands to " + std::to_string(member.expanded) +
                " bytes; accumulated expanded size " + std::to_string(directory.expanded) + " bytes exceeds configured per-member limit " +
                std::to_string(limits.entryBytes) + " or aggregate expanded limit " + std::to_string(limits.expandedBytes) + " bytes");
        directory.expanded += member.expanded;
        directory.compressed += member.compressed;
        if (std::uint64_t(local) + 30 > centralOffset) throw std::runtime_error("ZIP local header overlaps the central directory");
        const auto header = input.Read(local, 30);
        if (Get32(header, 0) != 0x04034b50) throw std::runtime_error("invalid ZIP local header: " + member.path);
        const std::size_t localNameLength = Get16(header, 26);
        const std::size_t localExtraLength = Get16(header, 28);
        if (std::uint64_t(local) + 30 + localNameLength + localExtraLength > centralOffset)
            throw std::runtime_error("ZIP local header exceeds the archive: " + member.path);
        const auto variable = input.Read(local + 30ull, localNameLength + localExtraLength);
        const std::string localName(reinterpret_cast<const char*>(variable.data()), localNameLength);
        ValidateExtra(variable, localNameLength, localExtraLength);
        if (localName != member.path || Get16(header, 6) != member.flags || Get16(header, 8) != member.method)
            throw std::runtime_error("ZIP local and central records disagree: " + member.path);
        const auto localCrc = Get32(header, 14);
        const auto localCompressed = Get32(header, 18);
        const auto localExpanded = Get32(header, 22);
        const bool descriptor = member.flags & 8u;
        if (localCompressed == 0xffffffffu || localExpanded == 0xffffffffu ||
            (!descriptor && (localCrc != member.crc || localCompressed != member.compressed || localExpanded != member.expanded)) ||
            (descriptor && ((localCrc && localCrc != member.crc) || (localCompressed && localCompressed != member.compressed) ||
                            (localExpanded && localExpanded != member.expanded))))
            throw std::runtime_error("ZIP local sizes disagree with the central directory: " + member.path);
        member.dataOffset = std::uint64_t(local) + 30 + localNameLength + localExtraLength;
        if (member.dataOffset + member.compressed > centralOffset) throw std::runtime_error("ZIP data exceeds the archive: " + member.path);
        auto rangeEnd = member.dataOffset + member.compressed;
        if (descriptor) {
            const auto available = static_cast<std::size_t>(std::min<std::uint64_t>(16, centralOffset - rangeEnd));
            const auto bytes = input.Read(rangeEnd, available);
            std::size_t skip = available >= 16 && Get32(bytes, 0) == 0x08074b50 ? 4 : 0;
            if (available < skip + 12 || Get32(bytes, skip) != member.crc || Get32(bytes, skip + 4) != member.compressed ||
                Get32(bytes, skip + 8) != member.expanded)
                throw std::runtime_error("invalid ZIP data descriptor: " + member.path);
            rangeEnd += skip + 12;
        }
        ranges.emplace_back(local, rangeEnd);
        directory.members.push_back(std::move(member));
        cursor = recordEnd;
    }
    if (cursor != central.size()) throw std::runtime_error("unexpected bytes in the ZIP central directory");
    ValidatePaths(directory.members);
    std::sort(ranges.begin(), ranges.end());
    for (std::size_t index = 1; index < ranges.size(); ++index)
        if (ranges[index].first < ranges[index - 1].second) throw std::runtime_error("overlapping ZIP entry records");
    return directory;
}

using Sink = std::function<void(Bytes)>;

void StreamMember(Input& input, const Member& member, const StreamLimits& limits, Progress* progress,
                  const Sink& raw, const Sink& plain) {
    std::vector<std::uint8_t> inputBuffer(std::min<std::size_t>(ChunkBytes, std::max<std::size_t>(member.compressed, 1)));
    std::vector<std::uint8_t> outputBuffer(member.method == 8 ? ChunkBytes : 0);
    z_stream stream{};
    if (member.method == 8 && inflateInit2(&stream, -MAX_WBITS) != Z_OK) throw std::runtime_error("cannot initialize the ZIP inflater");
    uLong crc = crc32(0, nullptr, 0);
    std::uint64_t produced = 0;
    std::uint64_t consumed = 0;
    bool finished = member.method == 0;
    try {
        while (consumed < member.compressed) {
            CheckCancelled(limits);
            const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(inputBuffer.size(), member.compressed - consumed));
            input.ReadInto(member.dataOffset + consumed, inputBuffer.data(), length);
            consumed += length;
            const Bytes chunk(inputBuffer.data(), length);
            if (raw) raw(chunk);
            if (member.method == 0) {
                crc = crc32(crc, chunk.data(), static_cast<uInt>(chunk.size()));
                produced += chunk.size();
                if (plain) plain(chunk);
            } else {
                stream.next_in = inputBuffer.data();
                stream.avail_in = static_cast<uInt>(length);
                while (stream.avail_in > 0 || (consumed == member.compressed && !finished)) {
                    stream.next_out = outputBuffer.data();
                    stream.avail_out = static_cast<uInt>(outputBuffer.size());
                    const auto status = inflate(&stream, Z_NO_FLUSH);
                    if (status != Z_OK && status != Z_STREAM_END && status != Z_BUF_ERROR)
                        throw std::runtime_error("invalid deflate stream in ZIP entry " + member.path);
                    const auto written = outputBuffer.size() - stream.avail_out;
                    if (produced + written > member.expanded) throw std::runtime_error("ZIP entry expands beyond its recorded size: " + member.path);
                    if (written) {
                        crc = crc32(crc, outputBuffer.data(), static_cast<uInt>(written));
                        produced += written;
                        if (plain) plain(Bytes(outputBuffer.data(), written));
                    }
                    if (status == Z_STREAM_END) {
                        finished = true;
                        if (stream.avail_in) throw std::runtime_error("trailing data after the deflate stream in " + member.path);
                        break;
                    }
                    if (status == Z_BUF_ERROR && written == 0) break;
                }
            }
            if (progress) progress->Advance(length);
        }
        if (member.method == 8 && !finished) {
            stream.next_in = nullptr;
            stream.avail_in = 0;
            stream.next_out = outputBuffer.data();
            stream.avail_out = static_cast<uInt>(outputBuffer.size());
            if (inflate(&stream, Z_FINISH) != Z_STREAM_END || outputBuffer.size() != stream.avail_out)
                throw std::runtime_error("truncated deflate stream in ZIP entry " + member.path);
            finished = true;
        }
    } catch (...) {
        if (member.method == 8) inflateEnd(&stream);
        throw;
    }
    if (member.method == 8) inflateEnd(&stream);
    if (produced != member.expanded) throw std::runtime_error("ZIP entry size mismatch: " + member.path);
    if (static_cast<std::uint32_t>(crc) != member.crc) throw std::runtime_error("CRC mismatch in ZIP entry " + member.path);
}

std::vector<std::uint8_t> InflateMember(Input& input, const Member& member, const StreamLimits& limits) {
    if (member.expanded > limits.metadataBytes) throw std::runtime_error("ZIP entry is too large to inspect: " + member.path);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(member.expanded);
    StreamMember(input, member, limits, nullptr, {}, [&](Bytes chunk) { bytes.insert(bytes.end(), chunk.begin(), chunk.end()); });
    return bytes;
}

struct MachInfo {
    std::uint32_t fileType = 0;
    std::uint32_t minimumOS = 0;
    std::uint32_t sdk = 0;
    bool ios = false;
    bool signature = false;
    bool encrypted = false;
    std::string installName;
    std::vector<std::string> dependencies;
    std::uint32_t exportOffset = 0;
    std::uint32_t exportSize = 0;
};

std::string CommandString(Bytes commands, std::size_t command, std::size_t size) {
    const auto offset = Get32(commands, command + 8);
    if (offset < 12 || offset >= size) throw std::runtime_error("invalid Mach-O string offset");
    const auto begin = command + offset;
    const auto end = command + size;
    const auto terminator = std::find(commands.begin() + static_cast<std::ptrdiff_t>(begin), commands.begin() + static_cast<std::ptrdiff_t>(end), std::uint8_t{0});
    if (terminator == commands.begin() + static_cast<std::ptrdiff_t>(end)) throw std::runtime_error("unterminated Mach-O string");
    return std::string(reinterpret_cast<const char*>(commands.data() + begin), static_cast<std::size_t>(terminator - (commands.begin() + static_cast<std::ptrdiff_t>(begin))));
}

MachInfo ParseMach(Bytes image, std::uint64_t fileSize, const std::string& label) {
    if (image.size() < 32 || Get32(image, 0) != 0xfeedfacfu || Get32(image, 4) != 0x0100000cu || (Get32(image, 8) & 0x00ffffffu) != 0)
        throw std::runtime_error(label + " is not a thin ARM64 Mach-O image");
    MachInfo info;
    info.fileType = Get32(image, 12);
    const auto count = Get32(image, 16);
    const std::size_t commandsSize = Get32(image, 20);
    if (commandsSize > image.size() - 32) throw std::runtime_error(label + " load commands exceed the file");
    std::size_t offset = 32;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (commandsSize - (offset - 32) < 8) throw std::runtime_error(label + " has a truncated load command");
        const auto command = Get32(image, offset);
        const std::size_t size = Get32(image, offset + 4);
        if (size < 8 || size % 8 || size > commandsSize - (offset - 32)) throw std::runtime_error(label + " has an invalid load command size");
        switch (command) {
        case 0x32:
            if (info.ios || size < 24) throw std::runtime_error(label + " has an invalid build version");
            if (Get32(image, offset + 8) != 2) throw std::runtime_error(label + " is not built for iPhoneOS");
            info.ios = true;
            info.minimumOS = Get32(image, offset + 12);
            info.sdk = Get32(image, offset + 16);
            break;
        case 0x24: case 0x25: case 0x2f: case 0x30:
            throw std::runtime_error(label + " uses a legacy platform version command");
        case 0x1d:
            info.signature = true;
            break;
        case 0x2c:
            if (size < 24) throw std::runtime_error(label + " has an invalid encryption command");
            if (Get32(image, offset + 16) != 0) info.encrypted = true;
            break;
        case 0x0d:
            info.installName = CommandString(image, offset, size);
            break;
        case 0x0c: case 0x80000018u: case 0x8000001fu: case 0x20: case 0x80000023u:
            info.dependencies.push_back(CommandString(image, offset, size));
            break;
        case 0x80000033u:
            info.exportOffset = Get32(image, offset + 8);
            info.exportSize = Get32(image, offset + 12);
            break;
        case 0x22: case 0x80000022u:
            if (size < 48) throw std::runtime_error(label + " has an invalid dyld info command");
            if (Get32(image, offset + 44)) {
                info.exportOffset = Get32(image, offset + 40);
                info.exportSize = Get32(image, offset + 44);
            }
            break;
        default:
            break;
        }
        offset += size;
    }
    if (offset != 32 + commandsSize) throw std::runtime_error(label + " load command count and size disagree");
    if (!info.ios) throw std::runtime_error(label + " lacks an iPhoneOS build version");
    if (info.minimumOS > MinimumOSLimit) throw std::runtime_error(label + " requires a newer iOS than 18.0");
    if (info.encrypted) throw std::runtime_error(label + " is encrypted");
    if (info.exportSize && (info.exportOffset > fileSize || fileSize - info.exportOffset < info.exportSize))
        throw std::runtime_error(label + " export information exceeds the file");
    return info;
}

std::uint64_t Uleb(Bytes bytes, std::size_t& offset) {
    std::uint64_t value = 0;
    for (unsigned shift = 0;; shift += 7) {
        if (offset >= bytes.size() || shift > 63) throw std::runtime_error("invalid export trie number");
        const auto byte = bytes[offset++];
        value |= std::uint64_t(byte & 0x7fu) << shift;
        if (!(byte & 0x80u)) return value;
    }
}

bool TrieExports(Bytes trie, std::string_view symbol) {
    std::size_t node = 0;
    std::size_t matched = 0;
    for (unsigned steps = 0; steps < 4096; ++steps) {
        if (node >= trie.size()) throw std::runtime_error("export trie node is out of range");
        auto cursor = node;
        const auto terminal = Uleb(trie, cursor);
        if (matched == symbol.size()) return terminal != 0;
        if (terminal > trie.size() - cursor) throw std::runtime_error("export trie terminal data is out of range");
        cursor += static_cast<std::size_t>(terminal);
        if (cursor >= trie.size()) throw std::runtime_error("export trie children are out of range");
        const auto children = trie[cursor++];
        std::optional<std::size_t> next;
        for (unsigned child = 0; child < children; ++child) {
            const auto start = cursor;
            while (cursor < trie.size() && trie[cursor]) ++cursor;
            if (cursor >= trie.size()) throw std::runtime_error("unterminated export trie edge");
            const std::string_view edge(reinterpret_cast<const char*>(trie.data() + start), cursor - start);
            ++cursor;
            const auto childOffset = Uleb(trie, cursor);
            if (!next && !edge.empty() && edge.size() <= symbol.size() - matched && symbol.substr(matched, edge.size()) == edge) {
                if (childOffset >= trie.size()) throw std::runtime_error("export trie child is out of range");
                next = static_cast<std::size_t>(childOffset);
                matched += edge.size();
            }
        }
        if (!next) return false;
        node = *next;
    }
    throw std::runtime_error("export trie is too deep");
}

std::filesystem::path PrivateDirectory(const std::filesystem::path& output) {
    const auto parent = output.has_parent_path() ? output.parent_path() : std::filesystem::current_path();
    std::random_device random;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const auto directory = parent / (".recompilex-tmp-" + std::to_string(random()) + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code error;
        if (std::filesystem::create_directory(directory, error)) {
            std::filesystem::permissions(directory, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace, error);
            if (error) {
                std::error_code ignored;
                std::filesystem::remove_all(directory, ignored);
                throw std::runtime_error("cannot restrict the temporary archive directory");
            }
            return directory;
        }
        if (error && error != std::errc::file_exists) break;
    }
    throw std::runtime_error("cannot create a private temporary archive directory");
}

template <typename Build>
void Transact(const std::filesystem::path& output, Build build) {
    std::error_code existsError;
    if (std::filesystem::exists(std::filesystem::symlink_status(output, existsError)))
        throw std::runtime_error("refusing to overwrite an existing output: " + output.filename().string());
    const auto directory = PrivateDirectory(output);
    try {
        const auto temporary = directory / "archive.tmp";
        build(temporary);
        std::filesystem::create_hard_link(temporary, output);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
        throw;
    }
    std::error_code removeError;
    std::filesystem::remove_all(directory, removeError);
    if (removeError) {
        std::error_code rollbackError;
        std::filesystem::remove(output, rollbackError);
        throw std::runtime_error("cannot clean the temporary archive directory: " + removeError.message());
    }
}

std::vector<std::uint8_t> LocalHeader(const std::string& path, std::uint16_t flags, std::uint16_t method, std::uint16_t time,
                                      std::uint16_t date, std::uint32_t crc, std::uint32_t compressed, std::uint32_t expanded) {
    std::vector<std::uint8_t> header;
    header.reserve(30 + path.size());
    Put32(header, 0x04034b50); Put16(header, 20); Put16(header, flags); Put16(header, method);
    Put16(header, time); Put16(header, date); Put32(header, crc); Put32(header, compressed); Put32(header, expanded);
    Put16(header, Narrow16(path.size(), "ZIP entry name is too long")); Put16(header, 0);
    header.insert(header.end(), path.begin(), path.end());
    return header;
}

struct Written {
    Member member;
    std::uint32_t local = 0;
};

void WriteCentral(Output& output, const std::vector<Written>& written, const StreamLimits& limits) {
    if (written.size() > 65534) throw std::runtime_error("too many entries for a ZIP32 archive");
    const auto centralOffset = output.Offset();
    std::vector<std::uint8_t> central;
    for (const auto& entry : written) {
        const auto& member = entry.member;
        Put32(central, 0x02014b50); Put16(central, 0x0314); Put16(central, 20); Put16(central, member.flags);
        Put16(central, member.method); Put16(central, member.time); Put16(central, member.date);
        Put32(central, member.crc); Put32(central, member.compressed); Put32(central, member.expanded);
        Put16(central, Narrow16(member.path.size(), "ZIP entry name is too long")); Put16(central, 0); Put16(central, 0);
        Put16(central, 0); Put16(central, 0); Put32(central, member.mode << 16); Put32(central, entry.local);
        central.insert(central.end(), member.path.begin(), member.path.end());
        if (central.size() > limits.metadataBytes) throw std::runtime_error("ZIP central directory exceeds the supported bounds");
    }
    output.Write(central, limits);
    std::vector<std::uint8_t> end;
    const auto count = Narrow16(written.size(), "too many entries for a ZIP32 archive");
    Put32(end, 0x06054b50); Put16(end, 0); Put16(end, 0); Put16(end, count); Put16(end, count);
    Put32(end, Narrow32(central.size(), "ZIP central directory is too large"));
    Put32(end, Narrow32(centralOffset, "ZIP central directory offset exceeds ZIP32"));
    Put16(end, 0);
    output.Write(end, limits);
}

Written DeflateFile(Input& input, Output& output, const std::string& path, std::uint32_t mode, Sha256& hash,
                    const StreamLimits& limits, Progress& progress) {
    const auto maximumBytes = std::min({limits.entryBytes, limits.expandedBytes, std::uint64_t{0xfffffffeu}});
    if (input.Size() > maximumBytes)
        throw std::runtime_error("archive member " + path + " is " + std::to_string(input.Size()) +
            " bytes; configured maximum is " + std::to_string(maximumBytes) +
            " bytes (ZIP32 member maximum 4294967294 bytes; expanded archive limit " +
            std::to_string(limits.expandedBytes) + " bytes)");
    Written written;
    written.member.path = path;
    written.member.method = 8;
    written.member.flags = 0x0800;
    written.member.date = 0x0021;
    written.member.mode = mode;
    written.member.expanded = static_cast<std::uint32_t>(input.Size());
    written.local = Narrow32(output.Offset(), "ZIP entry offset exceeds ZIP32");
    output.Write(LocalHeader(path, written.member.flags, 8, 0, written.member.date, 0, 0, written.member.expanded), limits);
    const auto dataStart = output.Offset();
    z_stream stream{};
    if (deflateInit2(&stream, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw std::runtime_error("cannot initialize the ZIP deflater");
    std::vector<std::uint8_t> in(ChunkBytes);
    std::vector<std::uint8_t> out(ChunkBytes);
    uLong crc = crc32(0, nullptr, 0);
    std::uint64_t consumed = 0;
    try {
        int flush = Z_NO_FLUSH;
        do {
            CheckCancelled(limits);
            const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(in.size(), input.Size() - consumed));
            if (length) input.ReadInto(consumed, in.data(), length);
            consumed += length;
            crc = crc32(crc, in.data(), static_cast<uInt>(length));
            hash.Update(Bytes(in.data(), length));
            flush = consumed == input.Size() ? Z_FINISH : Z_NO_FLUSH;
            stream.next_in = in.data();
            stream.avail_in = static_cast<uInt>(length);
            do {
                stream.next_out = out.data();
                stream.avail_out = static_cast<uInt>(out.size());
                if (deflate(&stream, flush) == Z_STREAM_ERROR) throw std::runtime_error("ZIP deflate failed for " + path);
                output.Write(Bytes(out.data(), out.size() - stream.avail_out), limits);
            } while (stream.avail_out == 0);
            progress.Advance(length);
        } while (flush != Z_FINISH);
    } catch (...) {
        deflateEnd(&stream);
        throw;
    }
    deflateEnd(&stream);
    written.member.crc = static_cast<std::uint32_t>(crc);
    written.member.compressed = Narrow32(output.Offset() - dataStart, "compressed entry exceeds ZIP32");
    std::vector<std::uint8_t> patch;
    Put32(patch, written.member.crc);
    Put32(patch, written.member.compressed);
    output.Patch(written.local + 14ull, patch);
    return written;
}

const std::vector<std::string> PlayerRequiredFrameworks{"libkernel.prx", "libc.prx", "librx_runtime.dylib", "libMoltenVK.dylib"};

struct Replacement {
    std::string member;
    std::filesystem::path source;
    std::uint32_t mode = 0;
};

std::string LibraryGameTitle(const std::string& name) {
    constexpr std::string_view prefix = "Game-";
    constexpr std::string_view suffix = ".dylib";
    if (name.size() <= prefix.size() + suffix.size() || !name.starts_with(prefix) || !name.ends_with(suffix)) return {};
    auto titleId = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    return LibraryTitleId(titleId) ? titleId : std::string();
}

void WriteText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.close();
    if (!stream) throw std::runtime_error("cannot write " + path.filename().string());
}

std::string JsonString(const std::string& value) {
    std::string out = "\"";
    for (const char raw : value) {
        const auto character = static_cast<unsigned char>(raw);
        switch (character) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (character < 0x20) {
                const char* digits = "0123456789abcdef";
                out += "\\u00";
                out += digits[character >> 4];
                out += digits[character & 15];
            } else {
                out += static_cast<char>(character);
            }
        }
    }
    return out + "\"";
}

void ExtractPlayerUpdate(const std::filesystem::path& archive, const std::filesystem::path& directory, const std::string& executableName,
                         const StreamLimits& limits) {
    std::error_code statusError;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(archive, statusError)) || statusError)
        throw std::runtime_error("player update is not a regular file: " + archive.filename().string());
    Input input(archive);
    const auto update = ReadDirectory(input, limits);
    std::set<std::string> names;
    for (const auto& member : update.members) {
        if (member.directory || (member.path != executableName && member.path != LibraryMarkerName))
            throw std::runtime_error("player update has an unexpected entry: " + member.path);
        names.insert(member.path);
    }
    if (names.size() != 2) throw std::runtime_error("player update must hold " + executableName + " and " + LibraryMarkerName);
    std::filesystem::create_directory(directory);
    for (const auto& member : update.members) {
        std::ofstream stream(directory / member.path, std::ios::binary | std::ios::trunc);
        StreamMember(input, member, limits, nullptr, {}, [&](Bytes chunk) {
            stream.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        });
        stream.close();
        if (!stream) throw std::runtime_error("cannot extract the player update entry " + member.path);
    }
}

std::string CheckPlayerUpdate(const std::filesystem::path& directory, const std::string& executableName, const StreamLimits& limits) {
    Input input(directory / executableName);
    if (input.Size() < 32 || input.Size() > limits.entryBytes) throw std::runtime_error("player update executable size is outside the supported bounds");
    const auto header = input.Read(0, 32);
    const std::uint64_t commandsSize = Get32(header, 20);
    if (commandsSize > input.Size() - 32 || commandsSize > limits.metadataBytes) throw std::runtime_error("player update load commands exceed the file");
    const auto mach = ParseMach(input.Read(0, NarrowSize(32 + commandsSize, "player update header is too large")), input.Size(), "player update");
    if (mach.fileType != 2) throw std::runtime_error("player update is not an MH_EXECUTE image");
    if (mach.signature) throw std::runtime_error("player update is signed");
    return FileSha256(directory / executableName, limits);
}

}

Sha256::Sha256() : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Sha256::Block(const std::uint8_t* block) {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t index = 0; index < 16; ++index)
        words[index] = std::uint32_t(block[index * 4]) << 24 | std::uint32_t(block[index * 4 + 1]) << 16 |
                       std::uint32_t(block[index * 4 + 2]) << 8 | std::uint32_t(block[index * 4 + 3]);
    for (std::size_t index = 16; index < 64; ++index) {
        const auto s0 = Rotate(words[index - 15], 7) ^ Rotate(words[index - 15], 18) ^ (words[index - 15] >> 3);
        const auto s1 = Rotate(words[index - 2], 17) ^ Rotate(words[index - 2], 19) ^ (words[index - 2] >> 10);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = state_;
    for (std::size_t index = 0; index < 64; ++index) {
        const auto t1 = h + (Rotate(e, 6) ^ Rotate(e, 11) ^ Rotate(e, 25)) + ((e & f) ^ (~e & g)) + RoundConstants[index] + words[index];
        const auto t2 = (Rotate(a, 2) ^ Rotate(a, 13) ^ Rotate(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
    state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}

void Sha256::Update(std::span<const std::uint8_t> bytes) {
    if (finished_) throw std::logic_error("SHA-256 digest is already finished");
    length_ += bytes.size();
    std::size_t offset = 0;
    if (buffered_) {
        const auto take = std::min(bytes.size(), buffer_.size() - buffered_);
        std::copy_n(bytes.data(), take, buffer_.data() + buffered_);
        buffered_ += take;
        offset = take;
        if (buffered_ < buffer_.size()) return;
        Block(buffer_.data());
        buffered_ = 0;
    }
    for (; bytes.size() - offset >= 64; offset += 64) Block(bytes.data() + offset);
    std::copy_n(bytes.data() + offset, bytes.size() - offset, buffer_.data());
    buffered_ = bytes.size() - offset;
}

std::string Sha256::HexDigest() {
    if (!finished_) {
        const auto bits = length_ * 8;
        buffer_[buffered_++] = 0x80;
        if (buffered_ > 56) {
            std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(buffered_), buffer_.end(), std::uint8_t{0});
            Block(buffer_.data());
            buffered_ = 0;
        }
        std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(buffered_), buffer_.begin() + 56, std::uint8_t{0});
        for (unsigned index = 0; index < 8; ++index) buffer_[56 + index] = static_cast<std::uint8_t>(bits >> (56 - 8 * index));
        Block(buffer_.data());
        finished_ = true;
    }
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto word : state_)
        for (int shift = 28; shift >= 0; shift -= 4) text.push_back(digits[(word >> shift) & 0xfu]);
    return text;
}

std::string FileSha256(const std::filesystem::path& path, const StreamLimits& limits) {
    Input input(path);
    Sha256 hash;
    std::vector<std::uint8_t> buffer(ChunkBytes);
    for (std::uint64_t offset = 0; offset < input.Size();) {
        CheckCancelled(limits);
        const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), input.Size() - offset));
        input.ReadInto(offset, buffer.data(), length);
        hash.Update(Bytes(buffer.data(), length));
        offset += length;
    }
    return hash.HexDigest();
}

bool LibraryTitleId(const std::string& titleId) {
    return !titleId.empty() && titleId.size() <= 16 && titleId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == std::string::npos;
}

std::string LibraryGameName(const std::string& titleId) {
    if (!LibraryTitleId(titleId)) throw std::runtime_error("title ID is not usable in a game library: " + titleId);
    return "Game-" + titleId + ".dylib";
}

std::string LibraryMetadataName(const std::string& titleId) {
    if (!LibraryTitleId(titleId)) throw std::runtime_error("title ID is not usable in a game library: " + titleId);
    return "RxGame-" + titleId + ".json";
}

std::string LibraryMetadata(const LibraryGame& game) {
    return "{\"titleId\":" + JsonString(game.titleId) + ",\"title\":" + JsonString(game.title) + ",\"library\":" +
        JsonString(LibraryGameName(game.titleId)) + "}\n";
}

std::string FileGameName(const std::string& titleId) {
    if (!LibraryTitleId(titleId)) throw std::runtime_error("title ID is not usable in a game library: " + titleId);
    return "RecompileX-Game-" + titleId + ".dylib.disabled";
}

std::string FileMetadataName(const std::string& titleId) {
    if (!LibraryTitleId(titleId)) throw std::runtime_error("title ID is not usable in a game library: " + titleId);
    return "RecompileX-Game-" + titleId + ".json";
}

InstalledGame InstallGameFile(const std::filesystem::path& library, const LibraryGame& game, const std::filesystem::path& folder,
                              const std::vector<std::string>& frameworks, const StreamLimits& limits) {
    const auto name = FileGameName(game.titleId);
    if (!std::filesystem::is_directory(folder)) throw std::runtime_error("the game folder does not exist: " + folder.string());
    const auto inspected = InspectGameLibrary(library, frameworks, limits);
    InstalledGame installed;
    installed.library = folder / name;
    installed.metadata = folder / FileMetadataName(game.titleId);
    const auto libraryPart = folder / (".rx-" + name + ".part");
    const auto metadataPart = folder / (".rx-" + installed.metadata.filename().string() + ".part");
    try {
        std::filesystem::remove(libraryPart);
        std::filesystem::copy_file(library, libraryPart);
        if (FileSha256(libraryPart, limits) != inspected.sha256) throw std::runtime_error("the copied game library does not match the converted one");
        WriteText(metadataPart, LibraryMetadata(game));
        std::filesystem::rename(libraryPart, installed.library);
        std::filesystem::rename(metadataPart, installed.metadata);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(libraryPart, ignored);
        std::filesystem::remove(metadataPart, ignored);
        throw;
    }
    installed.sha256 = inspected.sha256;
    installed.bytes = inspected.bytes;
    return installed;
}

BaseApplication InspectBase(const std::filesystem::path& ipa, const std::string& executableName, const StreamLimits& limits) {
    if (!SafePath(executableName) || executableName.find('/') != std::string::npos)
        throw std::runtime_error("base executable name is invalid");
    Input input(ipa);
    const auto directory = ReadDirectory(input, limits);
    BaseApplication base;
    base.entries = static_cast<std::uint32_t>(directory.members.size());
    base.archiveBytes = input.Size();
    base.expandedBytes = directory.expanded;
    std::vector<std::string> roots;
    for (const auto& member : directory.members) {
        if (!member.path.starts_with("Payload/")) throw std::runtime_error("base IPA has a member outside Payload: " + member.path);
        const auto rest = std::string_view(member.path).substr(8);
        const auto slash = rest.find('/');
        if (slash != std::string_view::npos && rest.substr(slash + 1) == "Info.plist" && rest.substr(0, slash).ends_with(".app"))
            roots.push_back(member.path.substr(0, 8 + slash + 1));
    }
    if (roots.size() != 1) throw std::runtime_error("base IPA must contain exactly one application in Payload");
    base.appRoot = roots.front();
    const auto frameworksRoot = base.appRoot + "Frameworks/";
    const Member* info = nullptr;
    const Member* executable = nullptr;
    std::set<std::string> files;
    for (const auto& member : directory.members) {
        if (member.path != "Payload/" && !member.path.starts_with(base.appRoot))
            throw std::runtime_error("base IPA has a member outside its application: " + member.path);
        if (member.path.find("/_CodeSignature/") != std::string::npos || member.path.ends_with("/_CodeSignature/") ||
            member.path == base.appRoot + "embedded.mobileprovision")
            throw std::runtime_error("base IPA is signed or provisioned; use the unsigned RxPlayer base");
        if (member.path == base.appRoot + "Info.plist") info = &member;
        if (member.path == base.appRoot + executableName) executable = &member;
        if (!member.directory && member.path.starts_with(frameworksRoot)) {
            const auto name = member.path.substr(frameworksRoot.size());
            files.insert(name);
            base.frameworks.push_back(name);
        }
    }
    if (!info || !executable || executable->directory) throw std::runtime_error("base IPA lacks Info.plist or the " + executableName + " executable");
    if ((executable->mode & 0111u) == 0) throw std::runtime_error("base executable lacks executable permissions");
    for (const auto& required : PlayerRequiredFrameworks)
        if (!files.contains(required)) throw std::runtime_error("base IPA lacks Frameworks/" + required);
    base.hasGameLibrary = files.contains(GameLibraryName);
    std::erase(base.frameworks, std::string(GameLibraryName));
    std::erase_if(base.frameworks, [&](const std::string& name) {
        const auto titleId = LibraryGameTitle(name);
        if (titleId.empty()) return false;
        base.games.push_back(titleId);
        return true;
    });
    std::sort(base.games.begin(), base.games.end());
    for (const auto& member : directory.members)
        if (!member.directory && member.path == base.appRoot + LibraryMarkerName) base.libraryPlayer = true;
    base.infoPlist = InflateMember(input, *info, limits);
    const auto executableBytes = InflateMember(input, *executable, limits);
    const auto mach = ParseMach(executableBytes, executableBytes.size(), "base executable");
    if (mach.fileType != 2) throw std::runtime_error("base executable is not an MH_EXECUTE image");
    if (mach.signature) throw std::runtime_error("base executable is signed; use the unsigned RxPlayer base");
    return base;
}

BaseApplication ReadBaseFrameworks(const std::filesystem::path& ipa, const std::string& executableName, const FrameworkFilter& wanted,
                                   const FrameworkVisitor& visit, const StreamLimits& limits) {
    auto base = InspectBase(ipa, executableName, limits);
    Input input(ipa);
    const auto directory = ReadDirectory(input, limits);
    const auto root = base.appRoot + "Frameworks/";
    std::vector<const Member*> selected;
    std::uint64_t total = 0;
    for (const auto& member : directory.members) {
        if (member.directory || !member.path.starts_with(root)) continue;
        const auto name = member.path.substr(root.size());
        if (name.find('/') != std::string::npos || !wanted(name)) continue;
        selected.push_back(&member);
        total += member.compressed;
    }
    Progress progress(limits, total);
    for (const auto* member : selected) {
        const auto bytes = InflateMember(input, *member, limits);
        visit(member->path.substr(root.size()), bytes);
        progress.Advance(member->compressed);
    }
    return base;
}

GameLibrary InspectGameLibrary(const std::filesystem::path& path, const std::vector<std::string>& frameworks, const StreamLimits& limits) {
    Input input(path);
    const auto maximumBytes = std::min({limits.entryBytes, limits.expandedBytes, std::uint64_t{0xfffffffeu}});
    if (input.Size() < 32 || input.Size() > maximumBytes)
        throw std::runtime_error("game library size " + std::to_string(input.Size()) +
            " bytes is outside the configured member limit of " + std::to_string(maximumBytes) +
            " bytes (ZIP32 member maximum 4294967294 bytes; expanded archive limit " +
            std::to_string(limits.expandedBytes) + " bytes)");
    const auto header = input.Read(0, 32);
    const std::uint64_t commandsSize = Get32(header, 20);
    if (commandsSize > input.Size() - 32 || commandsSize > limits.metadataBytes) throw std::runtime_error("game library load commands exceed the file");
    const auto image = input.Read(0, NarrowSize(32 + commandsSize, "game library header is too large"));
    const auto mach = ParseMach(image, input.Size(), "game library");
    if (mach.fileType != 6) throw std::runtime_error("game library is not an MH_DYLIB image");
    if (mach.installName != "@rpath/Game.dylib") throw std::runtime_error("game library install name must be @rpath/Game.dylib, not " + mach.installName);
    const std::set<std::string> available(frameworks.begin(), frameworks.end());
    for (const auto& dependency : mach.dependencies) {
        std::string_view name(dependency);
        if (name.starts_with("@rpath/")) name.remove_prefix(7);
        else if (name.starts_with("@loader_path/")) name.remove_prefix(13);
        else if (name.starts_with("/usr/lib/") || name.starts_with("/System/Library/")) continue;
        else throw std::runtime_error("game library has an unsupported dependency path: " + dependency);
        if (!SafePath(std::string(name)) || !available.contains(std::string(name)))
            throw std::runtime_error("game library needs " + dependency + ", which the base IPA does not provide");
    }
    if (!mach.exportSize || mach.exportSize > limits.metadataBytes) throw std::runtime_error("game library has no usable export information");
    const auto trie = input.Read(mach.exportOffset, mach.exportSize);
    for (const auto* symbol : {"_rx_module_base", "_rx_guest_entry"})
        if (!TrieExports(trie, symbol)) throw std::runtime_error(std::string("game library does not export ") + symbol);
    GameLibrary library;
    library.sha256 = FileSha256(path, limits);
    library.bytes = input.Size();
    library.installName = mach.installName;
    library.dependencies = mach.dependencies;
    library.minimumOS = mach.minimumOS;
    library.sdk = mach.sdk;
    library.codeSignature = mach.signature;
    return library;
}

StreamLimits GameArtifactStreamLimits(StreamLimits limits) {
    limits.entryBytes = std::min(limits.expandedBytes, std::uint64_t{0xfffffffeu});
    return limits;
}

GamePackage PackageGame(const std::filesystem::path& baseIpa, const std::filesystem::path& libraryPath,
                        const std::filesystem::path& outputIpa, const std::string& executableName, const StreamLimits& limits) {
    return PackageGame(baseIpa, libraryPath, outputIpa, executableName, PackageOptions{}, limits);
}

GamePackage PackageGame(const std::filesystem::path& baseIpa, const std::filesystem::path& libraryPath,
                        const std::filesystem::path& outputIpa, const std::string& executableName,
                        const PackageOptions& options, const StreamLimits& limits) {
    GamePackage package;
    package.base = InspectBase(baseIpa, executableName, limits);
    const bool withGame = !libraryPath.empty();
    const bool update = !options.playerUpdate.empty();
    if (!withGame && !update) throw std::runtime_error("nothing to package: no game library and no player update");
    if (withGame) package.library = InspectGameLibrary(libraryPath, package.base.frameworks, limits);
    std::string updateSHA256;
    package.playerUpdated = update;
    package.libraryLayout = withGame ? LibraryTitleId(options.game.titleId) && (update || package.base.libraryPlayer) : true;
    const auto& root = package.base.appRoot;
    if (withGame)
        package.gameMember = root + "Frameworks/" + (package.libraryLayout ? LibraryGameName(options.game.titleId) : std::string(GameLibraryName));
    package.games = package.base.games;
    if (withGame && package.libraryLayout && std::find(package.games.begin(), package.games.end(), options.game.titleId) == package.games.end()) {
        package.games.push_back(options.game.titleId);
        std::sort(package.games.begin(), package.games.end());
    }
    Transact(outputIpa, [&](const std::filesystem::path& temporary) {
        std::vector<Replacement> replacements;
        if (withGame) replacements.push_back({package.gameMember, libraryPath, 0100755u});
        if (withGame && package.libraryLayout) {
            const auto metadata = temporary.parent_path() / "game.json";
            WriteText(metadata, LibraryMetadata(options.game));
            replacements.push_back({root + LibraryMetadataName(options.game.titleId), metadata, 0100644u});
        }
        const auto playerIndex = replacements.size();
        if (update) {
            const auto player = temporary.parent_path() / "player";
            ExtractPlayerUpdate(options.playerUpdate, player, executableName, limits);
            updateSHA256 = CheckPlayerUpdate(player, executableName, limits);
            replacements.push_back({root + executableName, player / executableName, 0100755u});
            replacements.push_back({root + LibraryMarkerName, player / LibraryMarkerName, 0100644u});
        }
        Input base(baseIpa);
        const auto directory = ReadDirectory(base, limits);
        std::uint64_t replacementBytes = 0;
        std::vector<std::unique_ptr<Input>> sources;
        for (const auto& replacement : replacements) {
            sources.push_back(std::make_unique<Input>(replacement.source));
            replacementBytes += sources.back()->Size();
        }
        Progress progress(limits, directory.compressed * 2 + replacementBytes * 2);
        Output output(temporary);
        std::vector<Written> written;
        std::vector<bool> placed(replacements.size(), false);
        std::vector<Sha256> hashes(replacements.size());
        const auto place = [&](std::size_t index) {
            written.push_back(DeflateFile(*sources[index], output, replacements[index].member, replacements[index].mode, hashes[index], limits, progress));
            placed[index] = true;
        };
        for (const auto& member : directory.members) {
            const auto match = std::find_if(replacements.begin(), replacements.end(), [&](const Replacement& replacement) { return replacement.member == member.path; });
            if (match != replacements.end()) {
                place(static_cast<std::size_t>(match - replacements.begin()));
                continue;
            }
            Written entry{member, Narrow32(output.Offset(), "ZIP entry offset exceeds ZIP32")};
            entry.member.flags = static_cast<std::uint16_t>(member.flags & ~8u);
            output.Write(LocalHeader(member.path, entry.member.flags, member.method, member.time, member.date,
                                     member.crc, member.compressed, member.expanded), limits);
            StreamMember(base, member, limits, &progress, [&](Bytes chunk) { output.Write(chunk, limits); }, {});
            written.push_back(std::move(entry));
        }
        for (std::size_t index = 0; index < replacements.size(); ++index)
            if (!placed[index]) place(index);
        if (withGame && hashes[0].HexDigest() != package.library.sha256) throw std::runtime_error("game library changed while it was being packaged");
        if (update && hashes[playerIndex].HexDigest() != updateSHA256)
            throw std::runtime_error("player update changed while it was being packaged");
        WriteCentral(output, written, limits);
        output.Close();
        Input check(temporary);
        const auto verified = ReadDirectory(check, limits);
        if (verified.members.size() != written.size()) throw std::runtime_error("packaged IPA entry count differs from what was written");
        Sha256 packagedLibrary;
        Sha256 packagedPlayer;
        bool found = false;
        bool foundPlayer = false;
        for (std::size_t index = 0; index < verified.members.size(); ++index) {
            const auto& member = verified.members[index];
            if (member.path != written[index].member.path || member.mode != written[index].member.mode)
                throw std::runtime_error("packaged IPA member differs from what was written: " + member.path);
            const bool game = withGame && member.path == package.gameMember;
            const bool player = update && member.path == root + executableName;
            found = found || game;
            foundPlayer = foundPlayer || player;
            Sink sink{};
            if (game) sink = [&](Bytes chunk) { packagedLibrary.Update(chunk); };
            if (player) sink = [&](Bytes chunk) { packagedPlayer.Update(chunk); };
            StreamMember(check, member, limits, &progress, {}, sink);
        }
        if (withGame && (!found || packagedLibrary.HexDigest() != package.library.sha256))
            throw std::runtime_error("packaged game library differs from the source library");
        if (update && (!foundPlayer || packagedPlayer.HexDigest() != updateSHA256))
            throw std::runtime_error("packaged player differs from the player update");
        package.ipaEntries = static_cast<std::uint32_t>(verified.members.size());
        package.ipaBytes = check.Size();
        package.ipaSHA256 = FileSha256(temporary, limits);
    });
    return package;
}

GamePackage UpdatePlayer(const std::filesystem::path& baseIpa, const std::filesystem::path& outputIpa, const std::string& executableName,
                         const std::filesystem::path& playerUpdate, const StreamLimits& limits) {
    if (playerUpdate.empty()) throw std::runtime_error("no player update to apply");
    PackageOptions options;
    options.playerUpdate = playerUpdate;
    return PackageGame(baseIpa, {}, outputIpa, executableName, options, limits);
}

StoredArchive WrapStored(const std::filesystem::path& inputPath, const std::string& memberName,
                         const std::filesystem::path& outputZip, const StreamLimits& limits) {
    if (!SafePath(memberName) || memberName.find('/') != std::string::npos) throw std::runtime_error("ZIP member name is invalid");
    StoredArchive result;
    Transact(outputZip, [&](const std::filesystem::path& temporary) {
        Input input(inputPath);
        const auto maximumBytes = std::min({limits.entryBytes, limits.expandedBytes, std::uint64_t{0xfffffffeu}});
        if (input.Size() > maximumBytes)
            throw std::runtime_error("file size " + std::to_string(input.Size()) + " bytes is outside the configured ZIP32 wrapper member limit of " +
                std::to_string(maximumBytes) + " bytes (ZIP32 member maximum 4294967294 bytes; expanded archive limit " +
                std::to_string(limits.expandedBytes) + " bytes)");
        Progress progress(limits, input.Size() * 2);
        Output output(temporary);
        Written written;
        written.member.path = memberName;
        written.member.flags = 0x0800;
        written.member.date = 0x0021;
        written.member.mode = 0100644u;
        written.member.compressed = static_cast<std::uint32_t>(input.Size());
        written.member.expanded = written.member.compressed;
        output.Write(LocalHeader(memberName, written.member.flags, 0, 0, written.member.date, 0, written.member.compressed, written.member.expanded), limits);
        std::vector<std::uint8_t> buffer(ChunkBytes);
        uLong crc = crc32(0, nullptr, 0);
        Sha256 inner;
        for (std::uint64_t offset = 0; offset < input.Size();) {
            const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), input.Size() - offset));
            input.ReadInto(offset, buffer.data(), length);
            crc = crc32(crc, buffer.data(), static_cast<uInt>(length));
            inner.Update(Bytes(buffer.data(), length));
            output.Write(Bytes(buffer.data(), length), limits);
            offset += length;
            progress.Advance(length);
        }
        written.member.crc = static_cast<std::uint32_t>(crc);
        std::vector<std::uint8_t> patch;
        Put32(patch, written.member.crc);
        output.Patch(14, patch);
        WriteCentral(output, {written}, limits);
        output.Close();
        result.innerSHA256 = inner.HexDigest();
        Input check(temporary);
        const auto verified = ReadDirectory(check, limits);
        if (verified.members.size() != 1 || verified.members.front().path != memberName) throw std::runtime_error("wrapped ZIP has unexpected members");
        Sha256 reread;
        StreamMember(check, verified.members.front(), limits, &progress, {}, [&](Bytes chunk) { reread.Update(chunk); });
        if (reread.HexDigest() != result.innerSHA256) throw std::runtime_error("wrapped ZIP content differs from its input");
        result.bytes = check.Size();
        result.sha256 = FileSha256(temporary, limits);
    });
    return result;
}

}
