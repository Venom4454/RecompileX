#include "PkgInspector.hpp"
#include "SandboxPath.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/statvfs.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <utility>
#if defined(__APPLE__)
#include <stdio.h>
#include <sys/attr.h>
#else
#include <linux/fs.h>
#include <sys/syscall.h>
#endif

namespace RxPkg {

namespace {

class ScopedDescriptor {
public:
    explicit ScopedDescriptor(int descriptor = -1) : descriptor_(descriptor) {}
    ~ScopedDescriptor() { if (descriptor_ >= 0) ::close(descriptor_); }
    ScopedDescriptor(const ScopedDescriptor&) = delete;
    ScopedDescriptor& operator=(const ScopedDescriptor&) = delete;
    ScopedDescriptor(ScopedDescriptor&& other) noexcept : descriptor_(other.Release()) {}
    ScopedDescriptor& operator=(ScopedDescriptor&& other) noexcept {
        if (this != &other) {
            if (descriptor_ >= 0) ::close(descriptor_);
            descriptor_ = other.Release();
        }
        return *this;
    }
    int Get() const { return descriptor_; }
    int Release() { const int value = descriptor_; descriptor_ = -1; return value; }
private:
    int descriptor_;
};

}

struct PackageSource::State {
    std::filesystem::path path;
    ScopedDescriptor descriptor;
    std::uint64_t device = 0;
    std::uint64_t inode = 0;
    std::uint64_t size = 0;
    std::int64_t modificationSeconds = 0;
    std::int64_t modificationNanoseconds = 0;
    std::int64_t changeSeconds = 0;
    std::int64_t changeNanoseconds = 0;
};

namespace {

constexpr std::uint64_t CntHeaderBytes = 0x5a0;
constexpr std::uint64_t FihHeaderBytes = 0x10000;
constexpr std::uint64_t CntEntryBytes = 0x20;
constexpr std::uint32_t CntNameEntryId = 0x0200;
constexpr std::uint32_t CntMetasEntryId = 0x0100;
constexpr std::uint32_t MaxEntryCount = 65536;
constexpr std::uint64_t MaxMetadataBytes = 64ull << 20;
constexpr std::uint32_t MaxExtractChunkBytes = 4u << 20;

class IncompleteInput final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class CancelledInput final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class IndeterminateContainerSemantics final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::string HexValue(std::uint64_t value) {
    std::ostringstream output;
    output << "0x" << std::uppercase << std::hex << value;
    return output.str();
}

std::string ContainerRecordClass(std::uint32_t id) {
    if (id == 0x0200) return "CNT entry-name table (record ID 0x0200)";
    if (id == CntMetasEntryId) return "CNT metadata-table descriptor (record ID 0x0100)";
    if (id == 0x0001 || id == 0x0010 || id == 0x0020 || id == 0x0080 || id == 0x040a)
        return "recognized CNT system-record ID " + HexValue(id) + " (record-specific semantics unverified)";
    return "CNT record with unverified structural semantics";
}

std::string FormatEntryDiagnostic(const ContainerEntryDiagnostic& entry) {
    std::ostringstream output;
    output << "CNT entry validation failed: rule=\"" << entry.rule << "\""
           << "; declared_entries=" << entry.declaredCount
           << "; successfully_parsed_entries=" << entry.parsedCount
           << "; failing_index_0_based=" << entry.index
           << "; entry_id=" << HexValue(entry.id)
           << "; flags1=" << HexValue(entry.flags1)
           << "; flags2=" << HexValue(entry.flags2)
           << "; name_offset=" << entry.nameOffset
           << "; record_class=\"" << entry.classification << "\""
           << "; cnt_base=" << HexValue(entry.cntOffset) << " (" << entry.cntOffset << ")"
           << "; table=[" << HexValue(entry.tableStart) << "," << HexValue(entry.tableEnd) << ") decimal=["
           << entry.tableStart << "," << entry.tableEnd << ")"
           << "; entry_offset_from_cnt=" << HexValue(entry.entryOffset) << " (" << entry.entryOffset << ")"
           << "; entry_size=" << HexValue(entry.entrySize) << " (" << entry.entrySize << ")"
           << "; stored_size=" << HexValue(entry.storedSize) << " (" << entry.storedSize << ")";
    if (entry.absoluteRangeValid)
        output << "; absolute_entry_range=[" << HexValue(entry.absoluteStart) << "," << HexValue(entry.absoluteEnd) << ")";
    else
        output << "; absolute_entry_range=overflow_or_unavailable";
    if (entry.bodyDeclared)
        output << "; declared_body=[" << HexValue(entry.bodyStart) << "," << HexValue(entry.bodyEnd) << ") decimal=["
               << entry.bodyStart << "," << entry.bodyEnd << ")";
    else
        output << "; declared_body=not_present";
    return output.str();
}

bool Add(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) return false;
    result = left + right;
    return true;
}

bool Multiply(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
    if (left && right > std::numeric_limits<std::uint64_t>::max() / left) return false;
    result = left * right;
    return true;
}

std::uint32_t Be32(const std::uint8_t* bytes) {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
}

std::uint64_t Be64(const std::uint8_t* bytes) {
    return (static_cast<std::uint64_t>(Be32(bytes)) << 32) | Be32(bytes + 4);
}

std::uint32_t Le32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::uint64_t Le64(const std::uint8_t* bytes) {
    return static_cast<std::uint64_t>(Le32(bytes)) | (static_cast<std::uint64_t>(Le32(bytes + 4)) << 32);
}

void CheckCancelled(const std::atomic_bool* cancelled) {
    if (cancelled && cancelled->load(std::memory_order_acquire)) throw CancelledInput("package operation cancelled");
}

void ReadAt(PackageSource& input, std::uint64_t offset, std::uint8_t* bytes, std::size_t size,
            const std::atomic_bool* cancelled) {
    input.ReadAt(offset, bytes, size, cancelled);
}

std::string FixedAscii(const std::uint8_t* bytes, std::size_t size) {
    std::string result;
    for (std::size_t index = 0; index < size && bytes[index]; ++index) {
        if (bytes[index] < 0x20 || bytes[index] > 0x7e) throw std::runtime_error("package content ID contains non-ASCII bytes");
        result.push_back(static_cast<char>(bytes[index]));
    }
    return result;
}

std::string TitleIdFromContentId(const std::string& contentId) {
    const auto first = contentId.find('-');
    if (first == std::string::npos) return {};
    const auto second = contentId.find('-', first + 1);
    if (second == std::string::npos) return {};
    const auto underscore = contentId.find('_', first + 1);
    if (underscore == std::string::npos || underscore >= second) return {};
    const std::string titleId = contentId.substr(first + 1, underscore - first - 1);
    if (titleId.empty() || titleId.size() > 16 ||
        titleId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos) return {};
    return titleId;
}

bool Ps4ContentType(std::uint32_t value) {
    return value == 0x1a || value == 0x1b || value == 0x1c || value == 0x1e;
}

ContentClass ClassFor(std::uint32_t type, std::uint32_t flags) {
    if (flags & (0x00100000u | 0x00200000u | 0x40000000u)) return ContentClass::Update;
    if (type == 0x20) return ContentClass::BaseGame;
    if (type == 0x21 || type == 0x22) return ContentClass::Dlc;
    return ContentClass::Unknown;
}

class JsonReader {
public:
    explicit JsonReader(const std::string& source) : source_(source) {}

    std::string StringField(const std::string& wanted) {
        Space();
        Require('{');
        Space();
        std::set<std::string> keys;
        std::string found;
        bool present = false;
        if (Take('}')) return Finish(found);
        for (;;) {
            Space();
            const std::string key = String();
            if (!keys.insert(key).second) Fail("JSON object contains a duplicate key");
            Space();
            Require(':');
            Space();
            if (key == wanted) {
                if (position_ == source_.size() || source_[position_] != '"') Fail("JSON metadata field is not a string");
                found = String();
                present = true;
            } else {
                Value(0);
            }
            Space();
            if (Take('}')) break;
            Require(',');
        }
        Space();
        if (position_ != source_.size()) Fail("JSON metadata contains trailing data");
        if (!present) return {};
        if (found.find_first_of("\r\n\t\0", 0, 4) != std::string::npos) Fail("JSON metadata string contains a control character");
        return found;
    }

private:
    const std::string& source_;
    std::size_t position_ = 0;

    [[noreturn]] void Fail(const char* message) const { throw std::runtime_error(message); }

    void Space() {
        while (position_ < source_.size() && (source_[position_] == ' ' || source_[position_] == '\t' ||
               source_[position_] == '\r' || source_[position_] == '\n')) ++position_;
    }

    bool Take(char value) {
        if (position_ < source_.size() && source_[position_] == value) {
            ++position_;
            return true;
        }
        return false;
    }

    void Require(char value) {
        if (!Take(value)) Fail("JSON metadata syntax is malformed");
    }

    std::uint16_t Hex4() {
        if (source_.size() - position_ < 4) Fail("JSON unicode escape is truncated");
        std::uint16_t value = 0;
        for (unsigned index = 0; index < 4; ++index) {
            const char digit = source_[position_++];
            unsigned nibble = 0;
            if (digit >= '0' && digit <= '9') nibble = static_cast<unsigned>(digit - '0');
            else if (digit >= 'a' && digit <= 'f') nibble = static_cast<unsigned>(digit - 'a') + 10;
            else if (digit >= 'A' && digit <= 'F') nibble = static_cast<unsigned>(digit - 'A') + 10;
            else Fail("JSON unicode escape contains a non-hex digit");
            value = static_cast<std::uint16_t>((static_cast<std::uint32_t>(value) << 4) | nibble);
        }
        return value;
    }

    static void Utf8(std::string& target, std::uint32_t value) {
        if (value <= 0x7f) target.push_back(static_cast<char>(value));
        else if (value <= 0x7ff) {
            target.push_back(static_cast<char>(0xc0 | (value >> 6)));
            target.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        } else if (value <= 0xffff) {
            target.push_back(static_cast<char>(0xe0 | (value >> 12)));
            target.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
            target.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        } else {
            target.push_back(static_cast<char>(0xf0 | (value >> 18)));
            target.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
            target.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
            target.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        }
    }

    std::string String() {
        Require('"');
        std::string result;
        while (position_ < source_.size()) {
            const auto value = static_cast<unsigned char>(source_[position_++]);
            if (value == '"') return result;
            if (value < 0x20) Fail("JSON string contains an unescaped control character");
            if (value != '\\') {
                result.push_back(static_cast<char>(value));
                continue;
            }
            if (position_ == source_.size()) Fail("JSON string escape is truncated");
            const char escape = source_[position_++];
            switch (escape) {
                case '"': result.push_back('"'); break;
                case '\\': result.push_back('\\'); break;
                case '/': result.push_back('/'); break;
                case 'b': result.push_back('\b'); break;
                case 'f': result.push_back('\f'); break;
                case 'n': result.push_back('\n'); break;
                case 'r': result.push_back('\r'); break;
                case 't': result.push_back('\t'); break;
                case 'u': {
                    std::uint32_t codepoint = Hex4();
                    if (codepoint >= 0xd800 && codepoint <= 0xdbff) {
                        if (source_.size() - position_ < 6 || source_[position_] != '\\' || source_[position_ + 1] != 'u')
                            Fail("JSON high surrogate has no low surrogate");
                        position_ += 2;
                        const std::uint32_t low = Hex4();
                        if (low < 0xdc00 || low > 0xdfff) Fail("JSON surrogate pair is invalid");
                        codepoint = 0x10000 + ((codepoint - 0xd800) << 10) + (low - 0xdc00);
                    } else if (codepoint >= 0xdc00 && codepoint <= 0xdfff) {
                        Fail("JSON string contains an unpaired low surrogate");
                    }
                    Utf8(result, codepoint);
                    break;
                }
                default: Fail("JSON string escape is invalid");
            }
        }
        Fail("JSON string is unterminated");
    }

    void Value(unsigned depth) {
        if (depth > 64) Fail("JSON nesting exceeds the supported depth");
        Space();
        if (position_ == source_.size()) Fail("JSON value is truncated");
        if (Take('"')) {
            --position_;
            static_cast<void>(String());
            return;
        }
        if (Take('{')) {
            Space();
            std::set<std::string> keys;
            if (Take('}')) return;
            for (;;) {
                Space();
                const std::string key = String();
                if (!keys.insert(key).second) Fail("JSON object contains a duplicate key");
                Space();
                Require(':');
                Value(depth + 1);
                Space();
                if (Take('}')) return;
                Require(',');
            }
        }
        if (Take('[')) {
            Space();
            if (Take(']')) return;
            for (;;) {
                Value(depth + 1);
                Space();
                if (Take(']')) return;
                Require(',');
            }
        }
        for (const std::string literal : {"true", "false", "null"}) {
            if (source_.compare(position_, literal.size(), literal) == 0) {
                position_ += literal.size();
                return;
            }
        }
        const std::size_t start = position_;
        Take('-');
        if (Take('0')) {
            if (position_ < source_.size() && std::isdigit(static_cast<unsigned char>(source_[position_]))) Fail("JSON number has a leading zero");
        } else {
            if (position_ == source_.size() || source_[position_] < '1' || source_[position_] > '9') Fail("JSON value syntax is invalid");
            while (position_ < source_.size() && std::isdigit(static_cast<unsigned char>(source_[position_]))) ++position_;
        }
        if (Take('.')) {
            const std::size_t fraction = position_;
            while (position_ < source_.size() && std::isdigit(static_cast<unsigned char>(source_[position_]))) ++position_;
            if (fraction == position_) Fail("JSON number fraction is empty");
        }
        if (Take('e') || Take('E')) {
            if (!Take('+')) Take('-');
            const std::size_t exponent = position_;
            while (position_ < source_.size() && std::isdigit(static_cast<unsigned char>(source_[position_]))) ++position_;
            if (exponent == position_) Fail("JSON number exponent is empty");
        }
        if (start == position_) Fail("JSON value syntax is invalid");
    }

    std::string Finish(const std::string& value) {
        Space();
        if (position_ != source_.size()) Fail("JSON metadata contains trailing data");
        return value;
    }
};

std::string JsonStringField(const std::string& json, const std::string& wanted) {
    return JsonReader(json).StringField(wanted);
}

bool IsOrdinaryArchive(const std::array<std::uint8_t, 512>& prefix, std::size_t count) {
    if (count >= 4 && prefix[0] == 'P' && prefix[1] == 'K' &&
        ((prefix[2] == 3 && prefix[3] == 4) || (prefix[2] == 5 && prefix[3] == 6) ||
         (prefix[2] == 7 && prefix[3] == 8))) return true;
    if (count >= 6 && prefix[0] == 0x37 && prefix[1] == 0x7a && prefix[2] == 0xbc && prefix[3] == 0xaf &&
        prefix[4] == 0x27 && prefix[5] == 0x1c) return true;
    if (count >= 7 && prefix[0] == 'R' && prefix[1] == 'a' && prefix[2] == 'r' && prefix[3] == '!' &&
        prefix[4] == 0x1a && prefix[5] == 0x07 && (prefix[6] == 0x00 || prefix[6] == 0x01)) return true;
    if (count >= 6 && prefix[0] == 0xfd && prefix[1] == '7' && prefix[2] == 'z' && prefix[3] == 'X' &&
        prefix[4] == 'Z' && prefix[5] == 0x00) return true;
    if (count >= 4 && prefix[0] == 0x28 && prefix[1] == 0xb5 && prefix[2] == 0x2f && prefix[3] == 0xfd) return true;
    if (count >= 3 && prefix[0] == 'B' && prefix[1] == 'Z' && prefix[2] == 'h') return true;
    if (count >= 2 && prefix[0] == 0x1f && prefix[1] == 0x8b) return true;
    return count >= 262 && std::equal(prefix.begin() + 257, prefix.begin() + 262, "ustar");
}

std::uint64_t ParseContainer(PackageSource& input, std::uint64_t fileBytes, std::uint64_t cntOffset, const InspectLimits& limits,
                             Inspection& result) {
    std::array<std::uint8_t, CntHeaderBytes> header{};
    ReadAt(input, cntOffset, header.data(), header.size(), limits.cancelled);
    if (!(header[0] == 0x7f && header[1] == 'C' && header[2] == 'N' && header[3] == 'T'))
        throw std::runtime_error("metadata container signature is invalid");
    const std::uint32_t count = Be32(header.data() + 0x10);
    result.declaredEntryCount = count;
    result.parsedEntryCount = 0;
    const std::uint32_t tableOffset = Be32(header.data() + 0x18);
    const std::uint64_t contentType = Be32(header.data() + 0x74);
    const std::uint64_t contentFlags = Be32(header.data() + 0x78);
    result.contentType = static_cast<std::uint32_t>(contentType);
    result.contentFlags = static_cast<std::uint32_t>(contentFlags);
    result.contentId = FixedAscii(header.data() + 0x40, 0x30);
    result.titleId = TitleIdFromContentId(result.contentId);
    if (result.contentId.empty() || result.titleId.empty()) throw std::runtime_error("metadata content ID is missing or malformed");
    result.publicHeaderMetadataReadable = true;
    result.contentClass = ClassFor(result.contentType, result.contentFlags);
    std::uint64_t containerEnd = 0;
    if (!Add(cntOffset, CntHeaderBytes, containerEnd)) throw std::runtime_error("metadata container header range overflows");
    if (Ps4ContentType(result.contentType)) {
        result.format = PackageFormat::Ps4Package;
        result.state = AccessState::Unsupported;
        result.metadata = AccessState::Accessible;
        result.payload = AccessState::Unsupported;
        result.diagnostic = "recognized PS4 PKG metadata; PS4 package conversion is not supported";
        return containerEnd;
    }
    const std::uint32_t entryLimit = std::min(limits.entries, MaxEntryCount);
    const std::uint64_t metadataLimit = std::min(limits.metadataBytes, MaxMetadataBytes);
    if (count > entryLimit) throw std::runtime_error("metadata entry count exceeds the configured limit");
    if (tableOffset < CntHeaderBytes) throw std::runtime_error("metadata entry table overlaps its header");
    std::uint64_t tableBytes = 0;
    std::uint64_t tableStart = 0;
    std::uint64_t tableEnd = 0;
    if (!Multiply(count, CntEntryBytes, tableBytes) || !Add(cntOffset, tableOffset, tableStart) || !Add(tableStart, tableBytes, tableEnd))
        throw std::runtime_error("metadata entry table range overflows 64-bit offsets");
    if (tableEnd > fileBytes) throw IncompleteInput("metadata entry table is truncated");
    containerEnd = std::max(containerEnd, tableEnd);
    std::uint64_t maxMetadataEnd = 0;
    if (!Add(cntOffset, metadataLimit, maxMetadataEnd)) maxMetadataEnd = std::numeric_limits<std::uint64_t>::max();
    if (tableEnd > maxMetadataEnd) throw std::runtime_error("metadata entry table exceeds the metadata byte limit");
    const std::uint64_t bodyOffset = Be64(header.data() + 0x20);
    const std::uint64_t bodySize = Be64(header.data() + 0x28);
    std::uint64_t bodyStart = 0;
    std::uint64_t bodyEnd = 0;
    if (bodySize) {
        if (!Add(cntOffset, bodyOffset, bodyStart) || !Add(bodyStart, bodySize, bodyEnd))
            throw std::runtime_error("metadata body range overflows");
        if (bodyEnd > fileBytes) throw IncompleteInput("metadata body is truncated");
        containerEnd = std::max(containerEnd, bodyEnd);
    }
    std::vector<std::array<std::uint8_t, CntEntryBytes>> records(count);
    for (std::uint32_t index = 0; index < count; ++index)
        ReadAt(input, tableStart + static_cast<std::uint64_t>(index) * CntEntryBytes, records[index].data(), records[index].size(), limits.cancelled);
    struct EntryRange {
        std::uint64_t start;
        std::uint64_t end;
        std::uint32_t index;
        std::uint64_t storedSize;
    };
    std::vector<EntryRange> ranges;
    result.entries.reserve(count);
    bool metadataTableDescriptorSeen = false;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& record = records[index];
        PackageEntry entry;
        entry.id = Be32(record.data());
        const std::uint32_t nameOffset = Be32(record.data() + 4);
        const std::uint32_t flags1 = Be32(record.data() + 8);
        const std::uint32_t flags2 = Be32(record.data() + 12);
        entry.encrypted = (flags1 & 0x80000000u) != 0;
        entry.offset = Be32(record.data() + 16);
        entry.size = Be32(record.data() + 20);
        std::uint64_t stored = entry.size;
        auto fail = [&](const std::string& rule) {
            auto& detail = result.entryDiagnostic;
            detail.present = true;
            detail.bodyDeclared = bodySize != 0;
            detail.declaredCount = count;
            detail.parsedCount = static_cast<std::uint32_t>(result.entries.size());
            detail.index = index;
            detail.id = entry.id;
            detail.nameOffset = nameOffset;
            detail.flags1 = flags1;
            detail.flags2 = flags2;
            detail.cntOffset = cntOffset;
            detail.tableStart = tableStart;
            detail.tableEnd = tableEnd;
            detail.entryOffset = entry.offset;
            detail.entrySize = entry.size;
            detail.storedSize = stored;
            detail.bodyStart = bodyStart;
            detail.bodyEnd = bodyEnd;
            detail.classification = ContainerRecordClass(entry.id);
            detail.rule = rule;
            std::uint64_t detailStart = 0;
            std::uint64_t detailEnd = 0;
            if (Add(cntOffset, entry.offset, detailStart) && Add(detailStart, stored, detailEnd)) {
                detail.absoluteRangeValid = true;
                detail.absoluteStart = detailStart;
                detail.absoluteEnd = detailEnd;
            }
            return FormatEntryDiagnostic(detail);
        };
        if (entry.encrypted) {
            if (stored > std::numeric_limits<std::uint64_t>::max() - 15)
                throw std::runtime_error(fail("encrypted entry size cannot be padded without unsigned overflow"));
            stored = (stored + 15) & ~std::uint64_t(15);
        }
        std::uint64_t absolute = 0;
        std::uint64_t end = 0;
        if (!Add(cntOffset, entry.offset, absolute) || !Add(absolute, stored, end))
            throw std::runtime_error(fail("CNT-relative entry range overflows checked 64-bit addition"));
        if (entry.id == CntMetasEntryId) {
            if (metadataTableDescriptorSeen)
                throw std::runtime_error(fail("duplicate CNT metadata-table descriptor is invalid"));
            metadataTableDescriptorSeen = true;
            if (entry.encrypted || entry.offset != tableOffset || entry.size != tableBytes)
                throw std::runtime_error(fail("CNT metadata-table descriptor must be unprotected and reference the complete entry table at the header-declared offset"));
            entry.structural = true;
        }
        if (end > fileBytes)
            throw IncompleteInput(fail("computed entry range extends beyond the selected package file"));
        containerEnd = std::max(containerEnd, end);
        if (entry.size && bodySize && (absolute < bodyStart || end > bodyEnd))
            throw std::runtime_error(fail("non-empty entry range is outside the declared CNT body range"));
        std::uint64_t headerEnd = 0;
        if (!Add(cntOffset, CntHeaderBytes, headerEnd) || (entry.size && absolute < headerEnd))
            throw std::runtime_error(fail("non-empty entry range overlaps the fixed CNT header"));
        if (entry.size && (absolute < tableEnd && end > tableStart) && !entry.structural)
            throw IndeterminateContainerSemantics(fail("non-structural CNT entry data range intersects the CNT entry table"));
        if (entry.size && !entry.structural) ranges.push_back(EntryRange{absolute, end, index, stored});
        if (nameOffset != 0 && nameOffset > metadataLimit)
            throw std::runtime_error(fail("entry name offset exceeds the configured metadata limit"));
        result.entries.push_back(std::move(entry));
        result.parsedEntryCount = static_cast<std::uint32_t>(result.entries.size());
        if (result.entries.back().encrypted && !result.entries.back().structural) ++result.parsedProtectedEntryCount;
    }
    std::sort(ranges.begin(), ranges.end(), [](const EntryRange& left, const EntryRange& right) {
        return left.start < right.start;
    });
    for (std::size_t index = 1; index < ranges.size(); ++index)
        if (ranges[index].start < ranges[index - 1].end) {
            const auto recordIndex = ranges[index].index;
            const auto& record = records[recordIndex];
            const std::uint64_t entryOffsetFromCnt = Be32(record.data() + 16);
            const std::uint64_t entrySize = Be32(record.data() + 20);
            const std::uint32_t flags1 = Be32(record.data() + 8);
            const std::uint32_t flags2 = Be32(record.data() + 12);
            result.entryDiagnostic = ContainerEntryDiagnostic{};
            result.entryDiagnostic.present = true;
            result.entryDiagnostic.bodyDeclared = bodySize != 0;
            result.entryDiagnostic.absoluteRangeValid = true;
            result.entryDiagnostic.declaredCount = count;
            result.entryDiagnostic.parsedCount = result.parsedEntryCount;
            result.entryDiagnostic.index = recordIndex;
            result.entryDiagnostic.id = Be32(record.data());
            result.entryDiagnostic.nameOffset = Be32(record.data() + 4);
            result.entryDiagnostic.flags1 = flags1;
            result.entryDiagnostic.flags2 = flags2;
            result.entryDiagnostic.cntOffset = cntOffset;
            result.entryDiagnostic.tableStart = tableStart;
            result.entryDiagnostic.tableEnd = tableEnd;
            result.entryDiagnostic.entryOffset = entryOffsetFromCnt;
            result.entryDiagnostic.entrySize = entrySize;
            result.entryDiagnostic.storedSize = ranges[index].storedSize;
            result.entryDiagnostic.absoluteStart = ranges[index].start;
            result.entryDiagnostic.absoluteEnd = ranges[index].end;
            result.entryDiagnostic.bodyStart = bodyStart;
            result.entryDiagnostic.bodyEnd = bodyEnd;
            result.entryDiagnostic.classification = ContainerRecordClass(result.entryDiagnostic.id);
            result.entryDiagnostic.rule = "non-empty CNT entry ranges must not overlap one another";
            throw std::runtime_error(FormatEntryDiagnostic(result.entryDiagnostic));
        }
    const auto names = std::find_if(result.entries.begin(), result.entries.end(), [](const PackageEntry& entry) { return entry.id == CntNameEntryId; });
    if (names != result.entries.end()) {
        if (std::find_if(std::next(names), result.entries.end(), [](const PackageEntry& entry) { return entry.id == CntNameEntryId; }) != result.entries.end())
            throw std::runtime_error("metadata contains duplicate entry-name tables");
        if (names->encrypted) throw std::runtime_error("metadata entry-name table is protected");
        if (names->size > metadataLimit) throw std::runtime_error("metadata entry-name table exceeds the configured limit");
        std::vector<std::uint8_t> namesBytes(static_cast<std::size_t>(names->size));
        ReadAt(input, cntOffset + names->offset, namesBytes.data(), namesBytes.size(), limits.cancelled);
        for (auto& entry : result.entries) {
            if (entry.id == CntNameEntryId || entry.structural) continue;
            const auto& record = records[static_cast<std::size_t>(&entry - result.entries.data())];
            const std::uint32_t nameOffset = Be32(record.data() + 4);
            if (nameOffset == 0) continue;
            if (nameOffset >= namesBytes.size()) throw std::runtime_error("metadata entry name points outside its name table");
            auto end = std::find(namesBytes.begin() + nameOffset, namesBytes.end(), 0);
            if (end == namesBytes.end()) throw std::runtime_error("metadata entry name is not terminated");
            entry.name.assign(namesBytes.begin() + nameOffset, end);
        }
    }
    result.entryTableValidated = true;
    if (result.format == PackageFormat::Unknown) result.format = PackageFormat::Ps5MetadataContainer;
    if (result.version.empty()) {
        for (const auto& entry : result.entries) {
            const auto slash = entry.name.find_last_of('/');
            const std::string base = slash == std::string::npos ? entry.name : entry.name.substr(slash + 1);
            if (entry.structural || base != "param.json" || entry.encrypted || entry.size > metadataLimit) continue;
            std::vector<std::uint8_t> bytes(static_cast<std::size_t>(entry.size));
            ReadAt(input, cntOffset + entry.offset, bytes.data(), bytes.size(), limits.cancelled);
            const std::string json(bytes.begin(), bytes.end());
            result.version = JsonStringField(json, "contentVersion");
            if (result.version.empty()) result.version = JsonStringField(json, "version");
            break;
        }
    }
    const bool protectedEntries = result.parsedProtectedEntryCount != 0;
    result.metadata = protectedEntries ? AccessState::Protected : AccessState::Accessible;
    if (result.format == PackageFormat::Ps5MetadataContainer) {
        result.payload = AccessState::NotPresent;
        result.state = result.metadata;
        result.diagnostic = "metadata-only container; no game payload is present; CNT entry table validated; public header metadata is readable; " +
            std::to_string(result.parsedProtectedEntryCount) + (result.parsedProtectedEntryCount == 1 ? " parsed entry is marked protected" : " parsed entries are marked protected");
    }
    return containerEnd;
}

bool SafeRelativePath(const std::string& name) {
    if (name.empty() || name.front() == '/' || name.back() == '/' || name.find('\\') != std::string::npos ||
        name.find(':') != std::string::npos || name.find('\0') != std::string::npos) return false;
    if (name.find_first_of("\r\n") != std::string::npos) return false;
    for (const char character : name) if (static_cast<unsigned char>(character) >= 0x80) return false;
    std::size_t start = 0;
    while (start <= name.size()) {
        const std::size_t end = name.find('/', start);
        const std::string part = name.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

std::string JsonTitleId(const std::filesystem::path& path) {
    const auto parameters = path / "sce_sys" / "param.json";
    PackageSource input(parameters);
    if (input.Size() > (1ull << 20)) throw std::runtime_error("game param.json exceeds the 1 MiB validation limit");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(input.Size()));
    input.ReadAt(0, bytes.data(), bytes.size());
    input.VerifyUnchanged();
    std::string json(bytes.begin(), bytes.end());
    return JsonStringField(json, "titleId");
}

}

PackageSource::PackageSource(const std::filesystem::path& path) : state_(std::make_unique<State>()) {
    std::error_code error;
    state_->path = std::filesystem::absolute(path, error).lexically_normal();
    if (error) throw std::runtime_error("cannot resolve package input path: " + error.message());
    state_->descriptor = ScopedDescriptor(::open(state_->path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (state_->descriptor.Get() < 0) throw std::runtime_error("cannot open package input without following symlinks: " + std::string(std::strerror(errno)));
    struct stat status {};
    if (::fstat(state_->descriptor.Get(), &status) != 0) {
        const int saved = errno;
        throw std::runtime_error("cannot inspect opened package input: " + std::string(std::strerror(saved)));
    }
    if (!S_ISREG(status.st_mode) || status.st_size < 0) {
        throw std::runtime_error("package input must be a readable regular file");
    }
    state_->device = static_cast<std::uint64_t>(status.st_dev);
    state_->inode = static_cast<std::uint64_t>(status.st_ino);
    state_->size = static_cast<std::uint64_t>(status.st_size);
#if defined(__APPLE__)
    state_->modificationSeconds = status.st_mtimespec.tv_sec;
    state_->modificationNanoseconds = status.st_mtimespec.tv_nsec;
    state_->changeSeconds = status.st_ctimespec.tv_sec;
    state_->changeNanoseconds = status.st_ctimespec.tv_nsec;
#else
    state_->modificationSeconds = status.st_mtim.tv_sec;
    state_->modificationNanoseconds = status.st_mtim.tv_nsec;
    state_->changeSeconds = status.st_ctim.tv_sec;
    state_->changeNanoseconds = status.st_ctim.tv_nsec;
#endif
    VerifyUnchanged();
}

PackageSource::~PackageSource() = default;

PackageSource::PackageSource(PackageSource&&) noexcept = default;

PackageSource& PackageSource::operator=(PackageSource&&) noexcept = default;

std::uint64_t PackageSource::Size() const {
    if (!state_) throw std::runtime_error("package source is not open");
    return state_->size;
}

void PackageSource::VerifyUnchanged() const {
    if (!state_ || state_->descriptor.Get() < 0) throw std::runtime_error("package source is not open");
    struct stat descriptorStatus {};
    struct stat pathStatus {};
    if (::fstat(state_->descriptor.Get(), &descriptorStatus) != 0)
        throw std::runtime_error("cannot revalidate the open package source: " + std::string(std::strerror(errno)));
    if (!S_ISREG(descriptorStatus.st_mode) || descriptorStatus.st_size < 0 ||
        ::fstatat(AT_FDCWD, state_->path.c_str(), &pathStatus, AT_SYMLINK_NOFOLLOW) != 0)
        throw std::runtime_error("package source path was removed or replaced during inspection");
#if defined(__APPLE__)
    const auto modSeconds = descriptorStatus.st_mtimespec.tv_sec;
    const auto modNanos = descriptorStatus.st_mtimespec.tv_nsec;
    const auto changeSeconds = descriptorStatus.st_ctimespec.tv_sec;
    const auto changeNanos = descriptorStatus.st_ctimespec.tv_nsec;
#else
    const auto modSeconds = descriptorStatus.st_mtim.tv_sec;
    const auto modNanos = descriptorStatus.st_mtim.tv_nsec;
    const auto changeSeconds = descriptorStatus.st_ctim.tv_sec;
    const auto changeNanos = descriptorStatus.st_ctim.tv_nsec;
#endif
    const bool descriptorChanged = static_cast<std::uint64_t>(descriptorStatus.st_dev) != state_->device ||
        static_cast<std::uint64_t>(descriptorStatus.st_ino) != state_->inode ||
        static_cast<std::uint64_t>(descriptorStatus.st_size) != state_->size ||
        modSeconds != state_->modificationSeconds || modNanos != state_->modificationNanoseconds ||
        changeSeconds != state_->changeSeconds || changeNanos != state_->changeNanoseconds;
    const bool pathChanged = !S_ISREG(pathStatus.st_mode) || pathStatus.st_dev != descriptorStatus.st_dev ||
        pathStatus.st_ino != descriptorStatus.st_ino;
    if (descriptorChanged || pathChanged) throw std::runtime_error("package source changed or was replaced after it was opened");
}

void PackageSource::ReadAt(std::uint64_t offset, std::uint8_t* bytes, std::size_t size,
                           const std::atomic_bool* cancelled) const {
    CheckCancelled(cancelled);
    std::uint64_t end = 0;
    if (!state_ || !Add(offset, size, end) || end > state_->size ||
        offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()))
        throw std::runtime_error("package range is outside the opened source file");
    VerifyUnchanged();
    std::size_t completed = 0;
    while (completed < size) {
        CheckCancelled(cancelled);
        const auto remaining = size - completed;
        const auto request = std::min<std::size_t>(remaining, static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        const auto absolute = offset + completed;
        const ssize_t amount = ::pread(state_->descriptor.Get(), bytes + completed, request, static_cast<off_t>(absolute));
        if (amount < 0 && errno == EINTR) continue;
        if (amount < 0) throw std::runtime_error("package source read failed: " + std::string(std::strerror(errno)));
        if (amount == 0) throw std::runtime_error("package source was truncated inside a declared range");
        completed += static_cast<std::size_t>(amount);
    }
    VerifyUnchanged();
}

namespace {

Inspection InspectOpened(PackageSource& source, const InspectLimits& limits) {
    Inspection result;
    result.fileBytes = source.Size();
    std::array<std::uint8_t, 512> prefix{};
    const auto prefixBytes = static_cast<std::size_t>(std::min<std::uint64_t>(prefix.size(), result.fileBytes));
    try {
        if (prefixBytes) ReadAt(source, 0, prefix.data(), prefixBytes, limits.cancelled);
    } catch (const CancelledInput& exception) {
        result.state = result.metadata = AccessState::Cancelled;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    } catch (const std::exception& exception) {
        result.state = result.metadata = AccessState::Unavailable;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    }
    if (IsOrdinaryArchive(prefix, prefixBytes)) {
        result.format = PackageFormat::OrdinaryArchive;
        result.state = result.metadata = result.payload = AccessState::Unsupported;
        result.diagnostic = "ordinary archive detected; not a PS5 package";
        return result;
    }
    if (prefixBytes < 4) {
        result.state = result.metadata = AccessState::Incomplete;
        result.payload = AccessState::Unavailable;
        result.diagnostic = "input is shorter than a package signature";
        return result;
    }
    if (prefix[0] == 0x7f && prefix[1] == 'C' && prefix[2] == 'N' && prefix[3] == 'T') {
        if (result.fileBytes < CntHeaderBytes) {
            result.format = PackageFormat::Ps5MetadataContainer;
            result.state = result.metadata = AccessState::Incomplete;
            result.payload = AccessState::Unavailable;
            result.diagnostic = "recognized CNT metadata container has a truncated header";
            return result;
        }
        try {
            result.metadataOffset = 0;
            static_cast<void>(ParseContainer(source, result.fileBytes, 0, limits, result));
            if (result.format == PackageFormat::Ps4Package) return result;
            result.state = result.metadata;
            return result;
        } catch (const CancelledInput& exception) {
            result.format = PackageFormat::Ps5MetadataContainer;
            result.state = result.metadata = AccessState::Cancelled;
            result.payload = AccessState::Unavailable;
            result.diagnostic = exception.what();
            return result;
        } catch (const IncompleteInput& exception) {
            result.format = PackageFormat::Ps5MetadataContainer;
            result.state = result.metadata = AccessState::Incomplete;
            result.payload = AccessState::Unavailable;
            result.diagnostic = exception.what();
            return result;
        } catch (const IndeterminateContainerSemantics& exception) {
            result.format = PackageFormat::Ps5MetadataContainer;
            result.state = result.metadata = AccessState::Unsupported;
            result.payload = AccessState::Unavailable;
            result.diagnostic = exception.what();
            return result;
        } catch (const std::exception& exception) {
            result.format = PackageFormat::Ps5MetadataContainer;
            result.state = result.metadata = AccessState::Malformed;
            result.payload = AccessState::Unavailable;
            result.diagnostic = exception.what();
            return result;
        }
    }
    const bool lih = prefix[0] == 0x7f && prefix[1] == 'L' && prefix[2] == 'I' && prefix[3] == 'H';
    const bool fih = prefix[0] == 0x7f && prefix[1] == 'F' && prefix[2] == 'I' && prefix[3] == 'H';
    if (!fih && !lih) {
        result.state = result.metadata = AccessState::Unsupported;
        result.payload = AccessState::Unavailable;
        result.diagnostic = "unrecognized package signature; no filename extension was used";
        return result;
    }
    result.format = lih ? PackageFormat::Ps5Patch : PackageFormat::Ps5Finalized;
    const std::uint64_t minimumHeader = lih ? 80 : FihHeaderBytes;
    if (result.fileBytes < minimumHeader) {
        result.state = result.metadata = AccessState::Incomplete;
        result.payload = AccessState::Unavailable;
        result.diagnostic = "recognized PS5 package has a truncated outer header";
        return result;
    }
    try {
        std::array<std::uint8_t, 0x100> header{};
        std::uint64_t cntOffset = 0;
        std::uint64_t cntSize = result.fileBytes;
        std::uint64_t fihOffset = 0;
        std::uint64_t fihSegmentEnd = FihHeaderBytes;
        std::uint64_t cntSegmentEnd = result.fileBytes;
        std::uint64_t siOffset = 0;
        std::uint64_t siEnd = 0;
        bool hasSiSegment = false;
        if (lih) {
            std::array<std::uint8_t, 80> patch{};
            ReadAt(source, 0, patch.data(), patch.size(), limits.cancelled);
            fihOffset = Le32(patch.data() + 16);
            const std::uint64_t fihSize = Le64(patch.data() + 40);
            cntOffset = Le64(patch.data() + 48);
            cntSize = Le64(patch.data() + 56);
            siOffset = Le64(patch.data() + 64);
            const std::uint64_t siSize = Le64(patch.data() + 72);
            std::uint64_t fihEnd = 0;
            std::uint64_t cntEnd = 0;
            if (!Add(fihOffset, fihSize, fihEnd) || !Add(cntOffset, cntSize, cntEnd) || !Add(siOffset, siSize, siEnd))
                throw std::runtime_error("patch package segment range overflows");
            if (fihSize < 0x100 || cntSize < CntHeaderBytes) throw std::runtime_error("patch package segment sizes are invalid");
            if (fihOffset < patch.size() || cntOffset < patch.size() || (siSize && siOffset < patch.size()))
                throw std::runtime_error("patch package segment overlaps its LIH header");
            if (fihEnd > result.fileBytes || cntEnd > result.fileBytes || siEnd > result.fileBytes)
                throw IncompleteInput("patch package segment extends beyond the file");
            fihSegmentEnd = fihEnd;
            cntSegmentEnd = cntEnd;
            hasSiSegment = siSize != 0;
        } else {
            fihOffset = 0;
            ReadAt(source, 0, header.data(), header.size(), limits.cancelled);
            cntOffset = Le64(header.data() + 0x58);
        }
        if (fihOffset > result.fileBytes || result.fileBytes - fihOffset < 0x100) throw std::runtime_error("finalized header range is truncated");
        ReadAt(source, fihOffset, header.data(), header.size(), limits.cancelled);
        if (!(header[0] == 0x7f && header[1] == 'F' && header[2] == 'I' && header[3] == 'H'))
            throw std::runtime_error("patch package does not reference a valid finalized header");
        result.signatureMode = header[5];
        result.formatVersion = static_cast<std::uint16_t>(header[6] | (static_cast<std::uint16_t>(header[7]) << 8));
        const std::uint64_t pfsOffset = Le64(header.data() + 0x10);
        const std::uint64_t pfsSize = Le64(header.data() + 0x18);
        std::uint64_t pfsEnd = 0;
        if (pfsSize == 0 || !Add(pfsOffset, pfsSize, pfsEnd) || pfsOffset < FihHeaderBytes)
            throw std::runtime_error("finalized package payload range is invalid or overflows");
        if (pfsEnd > result.fileBytes) throw IncompleteInput("finalized package payload range extends beyond the file");
        result.payloadOffset = pfsOffset;
        result.payloadBytes = pfsSize;
        if (result.signatureMode != 0 && result.signatureMode != 0x80) {
            result.state = result.metadata = AccessState::Unsupported;
            result.payload = AccessState::Unsupported;
            result.diagnostic = "recognized PS5 package uses an unsupported finalized-header mode";
            return result;
        }
        if (cntOffset >= result.fileBytes) {
            result.metadataOffset = cntOffset;
            result.metadata = AccessState::Unavailable;
            result.payload = AccessState::Unsupported;
            result.state = AccessState::Incomplete;
            result.diagnostic = "finalized package CNT metadata is missing; signature mode does not establish payload encryption; input may be incomplete or split";
            return result;
        }
        std::uint64_t cntEnd = 0;
        if (!Add(cntOffset, CntHeaderBytes, cntEnd)) throw std::runtime_error("metadata container offset overflows");
        if (cntEnd > result.fileBytes) throw IncompleteInput("recognized PS5 package metadata container is truncated");
        result.metadataOffset = cntOffset;
        const std::uint64_t containerEnd = ParseContainer(source, result.fileBytes, cntOffset, limits, result);
        if (result.format == PackageFormat::Ps4Package) throw std::runtime_error("PS4 content metadata is embedded in a PS5 header");
        const std::uint64_t finalizedEnd = lih ? fihSegmentEnd : FihHeaderBytes;
        const auto overlaps = [](std::uint64_t firstStart, std::uint64_t firstEnd, std::uint64_t secondStart, std::uint64_t secondEnd) {
            return firstStart < secondEnd && secondStart < firstEnd;
        };
        if (lih && overlaps(fihOffset, fihSegmentEnd, 0, 80))
            throw std::runtime_error("finalized header segment overlaps the LIH header");
        if (lih && overlaps(cntOffset, cntSegmentEnd, 0, 80))
            throw std::runtime_error("metadata segment overlaps the LIH header");
        if (overlaps(pfsOffset, pfsEnd, fihOffset, finalizedEnd))
            throw std::runtime_error("PFS payload overlaps the finalized header segment");
        if (lih && containerEnd > cntSegmentEnd)
            throw std::runtime_error("metadata container extends beyond the declared patch segment");
        if (lih && overlaps(fihOffset, fihSegmentEnd, cntOffset, cntSegmentEnd))
            throw std::runtime_error("declared finalized-header and metadata segments overlap");
        if (lih && overlaps(cntOffset, cntSegmentEnd, pfsOffset, pfsEnd))
            throw std::runtime_error("declared metadata and PFS segments overlap");
        if (overlaps(cntOffset, containerEnd, fihOffset, finalizedEnd))
            throw std::runtime_error("metadata container overlaps the finalized header segment");
        if (overlaps(cntOffset, containerEnd, pfsOffset, pfsEnd))
            throw std::runtime_error("metadata container overlaps the PFS payload segment");
        if (lih && hasSiSegment && (overlaps(siOffset, siEnd, fihOffset, finalizedEnd) ||
                                     overlaps(siOffset, siEnd, pfsOffset, pfsEnd) ||
                                     overlaps(siOffset, siEnd, cntOffset, cntSegmentEnd) ||
                                     overlaps(siOffset, siEnd, 0, 80)))
            throw std::runtime_error("patch SI segment overlaps another package segment");
        result.format = lih ? PackageFormat::Ps5Patch : PackageFormat::Ps5Finalized;
        result.payload = AccessState::Unsupported;
        result.state = result.metadata == AccessState::Protected ? AccessState::Protected : AccessState::Accessible;
        result.diagnostic = "public header metadata is readable; CNT entry table validated; " +
            std::to_string(result.parsedProtectedEntryCount) + (result.parsedProtectedEntryCount == 1 ? " parsed entry is marked protected; " : " parsed entries are marked protected; ") +
            (result.signatureMode == 0x80
                ? "signed header mode 0x80 does not prove PFS encryption; PFS layout is unsupported and no payload was extracted"
                : "PFS payload layout is unsupported and no payload was extracted");
        return result;
    } catch (const CancelledInput& exception) {
        result.state = result.metadata = AccessState::Cancelled;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    } catch (const IncompleteInput& exception) {
        result.state = result.metadata = AccessState::Incomplete;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    } catch (const IndeterminateContainerSemantics& exception) {
        result.state = result.metadata = AccessState::Unsupported;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    } catch (const std::exception& exception) {
        result.state = result.metadata = AccessState::Malformed;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    }
}

struct PinnedDirectory {
    ScopedDescriptor descriptor;
    std::filesystem::path path;
    std::uint64_t device = 0;
    std::uint64_t inode = 0;
    std::string outputName;
    bool trustedAliasResolved = false;
    bool applicationAnchor = false;
};

PinnedDirectory OpenOutputParent(const std::filesystem::path& output) {
    if (output.filename().empty() || output.filename() == "." || output.filename() == "..")
        throw std::runtime_error("extraction output must name a new directory inside an existing parent");
    std::error_code error;
    const auto parent = output.parent_path().empty() ? std::filesystem::current_path(error) : output.parent_path();
    if (error) throw std::runtime_error("cannot resolve extraction output parent: " + error.message());
    const auto absoluteParent = std::filesystem::absolute(parent, error).lexically_normal();
    if (error) throw std::runtime_error("cannot resolve extraction output parent: " + error.message());
    auto safeParent = absoluteParent;
    const auto relativeParent = absoluteParent.relative_path();
    ScopedDescriptor current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (current.Get() < 0) {
        const int openError = errno;
        throw std::runtime_error(Internal::FormatOutputTraversalDiagnostic(
            "cannot open filesystem root for output traversal", 0, "/", openError, false));
    }
    bool trustedAliasResolved = false;
#if defined(__APPLE__)
    const auto first = relativeParent.begin();
    if (first != relativeParent.end() && (*first == "var" || *first == "tmp")) {
        const std::string alias = first->string();
        std::array<char, 256> target{};
        const auto bytes = ::readlinkat(current.Get(), alias.c_str(), target.data(), target.size());
        if (bytes >= 0 && static_cast<std::size_t>(bytes) < target.size()) {
            const auto resolution = Internal::ResolveTrustedSystemAliasPath(
                absoluteParent, std::string_view(target.data(), static_cast<std::size_t>(bytes)));
            safeParent = resolution.path;
            trustedAliasResolved = resolution.trustedAliasResolved;
        }
    }
#endif
    std::size_t componentIndex = 0;
    for (const auto& part : safeParent.relative_path()) {
        if (part.empty() || part == ".") continue;
        const std::string component = part.string();
        ScopedDescriptor next(::openat(current.Get(), component.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (next.Get() < 0) {
            const int openError = errno;
            bool symbolicLink = openError == ELOOP;
            if (openError == ENOTDIR) {
                struct stat linkStatus {};
                symbolicLink = ::fstatat(current.Get(), component.c_str(), &linkStatus, AT_SYMLINK_NOFOLLOW) == 0 &&
                    S_ISLNK(linkStatus.st_mode);
            }
            throw std::runtime_error(Internal::FormatOutputTraversalDiagnostic(
                "extraction output parent traversal failed", componentIndex, component, openError,
                trustedAliasResolved, symbolicLink));
        }
        current = std::move(next);
        ++componentIndex;
    }
    struct stat status {};
    if (::fstat(current.Get(), &status) != 0) {
        const int statError = errno;
        throw std::runtime_error(Internal::FormatOutputTraversalDiagnostic(
            "cannot inspect extraction output parent", componentIndex, "<parent>", statError, trustedAliasResolved));
    }
    if (!S_ISDIR(status.st_mode))
        throw std::runtime_error("extraction output parent is not a directory; trusted sandbox alias resolved=" +
                                 std::string(trustedAliasResolved ? "yes" : "no"));
    PinnedDirectory result{ScopedDescriptor(current.Release()), safeParent, static_cast<std::uint64_t>(status.st_dev),
                           static_cast<std::uint64_t>(status.st_ino), output.filename().string(), trustedAliasResolved, false};
    return result;
}

PinnedDirectory OpenOutputParentDescriptor(int descriptor, const std::filesystem::path& identityPath,
                                           const std::string& outputName) {
    if (descriptor < 0 || identityPath.empty() || !identityPath.is_absolute() || outputName.empty() || outputName == "." ||
        outputName == ".." || outputName.find('/') != std::string::npos || outputName.find('\0') != std::string::npos)
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "invalid application-managed output root or child name", "<trusted root>", EINVAL, false));
    const int duplicate = ::dup(descriptor);
    if (duplicate < 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "duplicate application-managed directory descriptor", "<trusted root>", error, false));
    }
    ScopedDescriptor parent(duplicate);
    if (::fcntl(parent.Get(), F_SETFD, FD_CLOEXEC) != 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "mark application-managed directory descriptor close-on-exec", "<trusted root>", error, false));
    }
    struct stat descriptorStatus {};
    if (::fstat(parent.Get(), &descriptorStatus) != 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "inspect application-managed directory descriptor", "<trusted root>", error, false));
    }
    if (!S_ISDIR(descriptorStatus.st_mode))
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "application-managed descriptor is not a directory", "<trusted root>", ENOTDIR, false));
    ScopedDescriptor named(::open(identityPath.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (named.Get() < 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "open OS-provided application directory directly", "<trusted root>", error, false));
    }
    struct stat namedStatus {};
    if (::fstat(named.Get(), &namedStatus) != 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "inspect directly opened application directory", "<trusted root>", error, false));
    }
    if (!S_ISDIR(namedStatus.st_mode) || namedStatus.st_dev != descriptorStatus.st_dev ||
        namedStatus.st_ino != descriptorStatus.st_ino)
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "anchor establishment", "application directory descriptor identity does not match its OS-provided path", "<trusted root>",
            ESTALE, false));
    return PinnedDirectory{std::move(parent), identityPath, static_cast<std::uint64_t>(descriptorStatus.st_dev),
                           static_cast<std::uint64_t>(descriptorStatus.st_ino), outputName, false, true};
}

void VerifyOutputParent(const PinnedDirectory& parent) {
    if (parent.applicationAnchor) {
        struct stat opened {};
        if (::fstat(parent.descriptor.Get(), &opened) != 0) {
            const int error = errno;
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "anchor revalidation", "retained application directory identity changed", "<trusted root>", error, true));
        }
        if (!S_ISDIR(opened.st_mode) || static_cast<std::uint64_t>(opened.st_dev) != parent.device ||
            static_cast<std::uint64_t>(opened.st_ino) != parent.inode)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "anchor revalidation", "retained application directory identity changed", "<trusted root>", ESTALE, true));
        ScopedDescriptor named(::open(parent.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (named.Get() < 0) {
            const int error = errno;
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "anchor revalidation", "reopen OS-provided application directory directly", "<trusted root>", error, true));
        }
        struct stat current {};
        if (::fstat(named.Get(), &current) != 0) {
            const int error = errno;
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "anchor revalidation", "inspect reopened OS-provided application directory", "<trusted root>", error, true));
        }
        if (!S_ISDIR(current.st_mode) || current.st_dev != opened.st_dev || current.st_ino != opened.st_ino) {
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "anchor revalidation", "OS-provided application directory no longer names the retained directory",
                "<trusted root>", ESTALE, true));
        }
        return;
    }
    ScopedDescriptor current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (current.Get() < 0) {
        const int openError = errno;
        throw std::runtime_error(Internal::FormatOutputTraversalDiagnostic(
            "cannot re-open filesystem root for output validation", 0, "/", openError,
            parent.trustedAliasResolved));
    }
    std::size_t componentIndex = 0;
    for (const auto& part : parent.path.relative_path()) {
        if (part.empty() || part == ".") continue;
        const std::string component = part.string();
        ScopedDescriptor next(::openat(current.Get(), component.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (next.Get() < 0) {
            const int openError = errno;
            bool symbolicLink = openError == ELOOP;
            if (openError == ENOTDIR) {
                struct stat linkStatus {};
                symbolicLink = ::fstatat(current.Get(), component.c_str(), &linkStatus, AT_SYMLINK_NOFOLLOW) == 0 &&
                    S_ISLNK(linkStatus.st_mode);
            }
            throw std::runtime_error(Internal::FormatOutputTraversalDiagnostic(
                "extraction output parent revalidation failed", componentIndex, component, openError,
                parent.trustedAliasResolved, symbolicLink));
        }
        current = std::move(next);
        ++componentIndex;
    }
    struct stat opened {};
    struct stat named {};
    if (::fstat(parent.descriptor.Get(), &opened) != 0 || ::fstat(current.Get(), &named) != 0 || !S_ISDIR(named.st_mode) ||
        static_cast<std::uint64_t>(opened.st_dev) != parent.device || static_cast<std::uint64_t>(opened.st_ino) != parent.inode ||
        named.st_dev != opened.st_dev || named.st_ino != opened.st_ino)
        throw std::runtime_error("extraction output parent changed during the transaction");
}

std::uint64_t AvailableBytes(int descriptor) {
    struct statvfs status {};
    if (::fstatvfs(descriptor, &status) != 0) {
        const int error = errno;
        throw std::runtime_error("cannot estimate free storage for extraction (errno " + std::to_string(error) + ": " +
                                 std::strerror(error) + ")");
    }
    const auto blocks = static_cast<std::uint64_t>(status.f_bavail);
    const auto blockSize = static_cast<std::uint64_t>(status.f_frsize);
    if (blockSize && blocks > std::numeric_limits<std::uint64_t>::max() / blockSize)
        return std::numeric_limits<std::uint64_t>::max();
    return blocks * blockSize;
}

std::string FoldAscii(const std::string& value) {
    std::string result = value;
    for (char& character : result) if (character >= 'A' && character <= 'Z') character = static_cast<char>(character + ('a' - 'A'));
    return result;
}

std::vector<std::string> Components(const std::string& value) {
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start < value.size()) {
        const std::size_t end = value.find('/', start);
        result.push_back(value.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return result;
}

void ValidateOutputPaths(const std::vector<const PackageEntry*>& entries) {
    std::map<std::string, std::string> componentSpellings;
    std::set<std::string> filePaths;
    for (const PackageEntry* entry : entries) {
        if (!SafeRelativePath(entry->name)) throw std::runtime_error("metadata entry path is unsafe or uses unsupported Unicode: " + entry->name);
        const auto components = Components(entry->name);
        std::string actual;
        std::string folded;
        for (std::size_t index = 0; index < components.size(); ++index) {
            if (!actual.empty()) { actual.push_back('/'); folded.push_back('/'); }
            actual += components[index];
            folded += FoldAscii(components[index]);
            const auto [found, inserted] = componentSpellings.emplace(folded, actual);
            if (!inserted && found->second != actual)
                throw std::runtime_error("metadata output paths collide under case-insensitive filesystem rules");
            if (index + 1 < components.size() && filePaths.contains(folded))
                throw std::runtime_error("metadata file conflicts with a child path under case-insensitive filesystem rules");
        }
        if (!filePaths.insert(folded).second) throw std::runtime_error("metadata contains duplicate or case-colliding output paths");
    }
    for (const std::string& file : filePaths) {
        std::size_t slash = file.find('/');
        while (slash != std::string::npos) {
            if (filePaths.contains(file.substr(0, slash)))
                throw std::runtime_error("metadata file conflicts with a child path under case-insensitive filesystem rules");
            slash = file.find('/', slash + 1);
        }
    }
}

struct DirectoryCloser {
    void operator()(DIR* directory) const noexcept { if (directory) static_cast<void>(::closedir(directory)); }
};

DIR* OpenDirectoryStream(int descriptor) noexcept {
    const int duplicate = ::dup(descriptor);
    if (duplicate < 0) return nullptr;
    DIR* listing = ::fdopendir(duplicate);
    if (!listing) static_cast<void>(::close(duplicate));
    return listing;
}

bool RemoveTreeAt(int parentDescriptor, const char* name) noexcept {
    struct stat original {};
    if (::fstatat(parentDescriptor, name, &original, AT_SYMLINK_NOFOLLOW) != 0) return false;
    if (S_ISDIR(original.st_mode)) {
        ScopedDescriptor directory(::openat(parentDescriptor, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        struct stat opened {};
        if (directory.Get() < 0 || ::fstat(directory.Get(), &opened) != 0 || opened.st_dev != original.st_dev ||
            opened.st_ino != original.st_ino) return false;
        DIR* rawListing = OpenDirectoryStream(directory.Get());
        if (!rawListing) return false;
        std::unique_ptr<DIR, DirectoryCloser> listing(rawListing);
        bool success = true;
        for (;;) {
            errno = 0;
            dirent* item = ::readdir(listing.get());
            if (!item) {
                if (errno != 0) success = false;
                break;
            }
            if (std::strcmp(item->d_name, ".") == 0 || std::strcmp(item->d_name, "..") == 0) continue;
            if (!RemoveTreeAt(directory.Get(), item->d_name)) success = false;
        }
        listing.reset();
        struct stat current {};
        if (!success || ::fstatat(parentDescriptor, name, &current, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISDIR(current.st_mode) || current.st_dev != opened.st_dev || current.st_ino != opened.st_ino) return false;
        return ::unlinkat(parentDescriptor, name, AT_REMOVEDIR) == 0;
    }
    struct stat current {};
    if (::fstatat(parentDescriptor, name, &current, AT_SYMLINK_NOFOLLOW) != 0 || current.st_dev != original.st_dev ||
        current.st_ino != original.st_ino || S_ISDIR(current.st_mode)) return false;
    return ::unlinkat(parentDescriptor, name, 0) == 0;
}

void RemoveStageAt(int parentDescriptor, const char* name, std::uint64_t expectedDevice,
                   std::uint64_t expectedInode) noexcept {
    ScopedDescriptor directory(::openat(parentDescriptor, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (directory.Get() < 0) return;
    struct stat opened {};
    if (::fstat(directory.Get(), &opened) != 0 || static_cast<std::uint64_t>(opened.st_dev) != expectedDevice ||
        static_cast<std::uint64_t>(opened.st_ino) != expectedInode) return;
    DIR* rawListing = OpenDirectoryStream(directory.Get());
    if (rawListing) {
        std::unique_ptr<DIR, DirectoryCloser> listing(rawListing);
        while (dirent* item = ::readdir(listing.get())) {
            if (std::strcmp(item->d_name, ".") == 0 || std::strcmp(item->d_name, "..") == 0) continue;
            static_cast<void>(RemoveTreeAt(directory.Get(), item->d_name));
        }
    }
    struct stat named {};
    if (::fstatat(parentDescriptor, name, &named, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(named.st_mode) &&
        static_cast<std::uint64_t>(named.st_dev) == expectedDevice && static_cast<std::uint64_t>(named.st_ino) == expectedInode)
        static_cast<void>(::unlinkat(parentDescriptor, name, AT_REMOVEDIR));
}

void SyncDirectoryTree(int descriptor, const std::atomic_bool* cancelled, bool applicationAnchor) {
    CheckCancelled(cancelled);
    DIR* rawListing = OpenDirectoryStream(descriptor);
    if (!rawListing) {
        const int error = errno;
        if (applicationAnchor)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "directory synchronization", "enumerate staging directory", "<staging directory>", error, true));
        throw std::runtime_error("cannot enumerate extraction directories before publication: " + std::string(std::strerror(error)));
    }
    std::unique_ptr<DIR, DirectoryCloser> listing(rawListing);
    for (;;) {
        CheckCancelled(cancelled);
        errno = 0;
        dirent* item = ::readdir(listing.get());
        if (!item) {
            if (errno) {
                const int error = errno;
                if (applicationAnchor)
                    throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                        "directory synchronization", "finish enumerating staging directory", "<staging directory>", error, true));
                throw std::runtime_error("cannot finish enumerating extraction directories before publication: " + std::string(std::strerror(error)));
            }
            break;
        }
        if (std::strcmp(item->d_name, ".") == 0 || std::strcmp(item->d_name, "..") == 0) continue;
        struct stat named {};
        if (::fstatat(descriptor, item->d_name, &named, AT_SYMLINK_NOFOLLOW) != 0) {
            const int error = errno;
            if (applicationAnchor)
                throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                    "directory synchronization", "inspect staging entry without following symlinks", item->d_name, error, true));
            throw std::runtime_error("cannot inspect an extraction entry before publication: " + std::string(std::strerror(error)));
        }
        if (S_ISDIR(named.st_mode)) {
            ScopedDescriptor child(::openat(descriptor, item->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            struct stat opened {};
            if (child.Get() < 0) {
                const int error = errno;
                if (applicationAnchor)
                    throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                        "directory synchronization", "open staging subdirectory without following symlinks", item->d_name, error, true));
                throw std::runtime_error("cannot open extraction subdirectory: " + std::string(std::strerror(error)));
            }
            if (::fstat(child.Get(), &opened) != 0 || opened.st_dev != named.st_dev || opened.st_ino != named.st_ino)
                throw std::runtime_error("extraction directory changed before publication");
            SyncDirectoryTree(child.Get(), cancelled, applicationAnchor);
        } else if (S_ISREG(named.st_mode)) {
            ScopedDescriptor file(::openat(descriptor, item->d_name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
            struct stat opened {};
            if (file.Get() < 0) {
                const int error = errno;
                if (applicationAnchor)
                    throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                        "directory synchronization", "open staging file without following symlinks", item->d_name, error, true));
                throw std::runtime_error("cannot open extraction file: " + std::string(std::strerror(error)));
            }
            if (::fstat(file.Get(), &opened) != 0 || !S_ISREG(opened.st_mode) ||
                opened.st_dev != named.st_dev || opened.st_ino != named.st_ino)
                throw std::runtime_error("extraction file changed before publication");
        } else {
            throw std::runtime_error("extraction contains a symlink or unsupported filesystem entry");
        }
    }
    CheckCancelled(cancelled);
    if (::fsync(descriptor) != 0) {
        const int error = errno;
        if (applicationAnchor)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "directory synchronization", "flush staging directory entries", "<staging directory>", error, true));
        throw std::runtime_error("cannot flush extraction directory entries: " + std::string(std::strerror(error)));
    }
}

void VerifyStageDirectory(int parentDescriptor, const std::string& name, int descriptor,
                          std::uint64_t expectedDevice, std::uint64_t expectedInode, bool applicationAnchor) {
    struct stat opened {};
    struct stat named {};
    if (::fstat(descriptor, &opened) != 0) {
        const int error = errno;
        if (applicationAnchor)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "staging identity", "inspect retained staging directory", name, error, true));
        throw std::runtime_error("cannot inspect retained extraction staging directory: " + std::string(std::strerror(error)));
    }
    if (::fstatat(parentDescriptor, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0) {
        const int error = errno;
        if (applicationAnchor)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "staging identity", "revalidate staging directory without following symlinks", name, error, true));
        throw std::runtime_error("cannot revalidate extraction staging directory: " + std::string(std::strerror(error)));
    }
    if (!S_ISDIR(opened.st_mode) || !S_ISDIR(named.st_mode) ||
        static_cast<std::uint64_t>(opened.st_dev) != expectedDevice ||
        static_cast<std::uint64_t>(opened.st_ino) != expectedInode || named.st_dev != opened.st_dev || named.st_ino != opened.st_ino) {
        if (applicationAnchor) {
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "staging identity", "staging directory identity changed during the transaction", name, ESTALE, true));
        }
        throw std::runtime_error("extraction staging directory changed during the transaction");
    }
}

bool PreliminarySelfCandidate(PackageSource& source, bool& unsupported, std::string& diagnostic) {
    unsupported = false;
    if (source.Size() < 4) {
        diagnostic = "eboot.bin is truncated before its SELF signature";
        return false;
    }
    std::array<std::uint8_t, 4> selfMagic{};
    source.ReadAt(0, selfMagic.data(), selfMagic.size());
    if (selfMagic != std::array<std::uint8_t, 4>{0x4f, 0x15, 0x3d, 0x1d}) {
        diagnostic = "eboot.bin does not have the supported SELF header signature";
        return false;
    }
    constexpr std::size_t ChunkBytes = 64u << 10;
    constexpr std::uint64_t HeaderBytes = 64;
    std::array<std::uint8_t, ChunkBytes + 3> chunk{};
    std::uint64_t nextRead = 0;
    std::uint64_t lastScanned = 0;
    bool foundElf = false;
    std::string firstFailure;
    while (nextRead < source.Size()) {
        const std::uint64_t readStart = nextRead == 0 ? 0 : nextRead - std::min<std::uint64_t>(3, nextRead);
        const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), source.Size() - readStart));
        source.ReadAt(readStart, chunk.data(), amount);
        const std::uint64_t scanEnd = readStart + amount;
        for (std::size_t index = 0; index + 4 <= amount; ++index) {
            const std::uint64_t candidateOffset = readStart + index;
            if (candidateOffset < lastScanned) continue;
            if (chunk[index] != 0x7f || chunk[index + 1] != 'E' || chunk[index + 2] != 'L' || chunk[index + 3] != 'F') continue;
            foundElf = true;
            if (candidateOffset > source.Size() || HeaderBytes > source.Size() - candidateOffset) {
                if (firstFailure.empty()) firstFailure = "inner ELF header is truncated";
                continue;
            }
            std::array<std::uint8_t, HeaderBytes> header{};
            source.ReadAt(candidateOffset, header.data(), header.size());
            const auto le16 = [&](std::size_t offset) {
                return static_cast<std::uint16_t>(header[offset] | (static_cast<std::uint16_t>(header[offset + 1]) << 8));
            };
            const auto le32 = [&](std::size_t offset) {
                return static_cast<std::uint32_t>(header[offset]) | (static_cast<std::uint32_t>(header[offset + 1]) << 8) |
                       (static_cast<std::uint32_t>(header[offset + 2]) << 16) | (static_cast<std::uint32_t>(header[offset + 3]) << 24);
            };
            const auto le64 = [&](std::size_t offset) {
                return static_cast<std::uint64_t>(le32(offset)) | (static_cast<std::uint64_t>(le32(offset + 4)) << 32);
            };
            if (header[4] != 2 || header[5] != 1 || header[6] != 1 || le32(0x14) != 1) {
                if (firstFailure.empty()) firstFailure = "inner ELF is not version-one ELF64 little-endian";
                continue;
            }
            if (le16(0x12) != 62) {
                unsupported = true;
                if (firstFailure.empty()) firstFailure = "unsupported inner ELF machine " + std::to_string(le16(0x12)) + " (expected 62)";
                continue;
            }
            const std::uint64_t programOffset = le64(0x20);
            const std::uint64_t entrySize = le16(0x36);
            const std::uint64_t count = le16(0x38);
            const std::uint64_t tableBytes = entrySize * count;
            if (le16(0x34) != 64 || entrySize != 56 || count == 0 || programOffset < 64 ||
                programOffset > source.Size() - candidateOffset || tableBytes > source.Size() - candidateOffset - programOffset) {
                if (firstFailure.empty()) firstFailure = "inner ELF header or program-header table is truncated or malformed";
                continue;
            }
            source.VerifyUnchanged();
            return true;
        }
        lastScanned = scanEnd > 3 ? scanEnd - 3 : 0;
        nextRead = scanEnd;
    }
    diagnostic = foundElf ? firstFailure : "SELF contains no inner ELF header";
    return false;
}

std::string CreateStage(int parentDescriptor, const std::string& outputName) {
    const std::string prefix = outputName + ".rxpkg-stage-" + std::to_string(static_cast<unsigned long long>(::getpid())) + "-";
    for (unsigned attempt = 0; attempt < 1024; ++attempt) {
        const std::string candidate = prefix + std::to_string(attempt);
        if (::mkdirat(parentDescriptor, candidate.c_str(), 0700) == 0) return candidate;
        if (errno != EEXIST) {
            const int error = errno;
            throw std::runtime_error("cannot create a private extraction staging directory (errno " + std::to_string(error) + ": " +
                                     std::strerror(error) + ")");
        }
    }
    throw std::runtime_error("cannot allocate a unique extraction staging directory");
}

ScopedDescriptor CreateOutputFile(int stageDescriptor, const std::vector<std::string>& components, bool applicationAnchor) {
    ScopedDescriptor directory(::dup(stageDescriptor));
    if (directory.Get() < 0) {
        const int error = errno;
        if (applicationAnchor)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "metadata file extraction", "duplicate staging-directory descriptor", "<staging directory>", error, true));
        throw std::runtime_error("cannot duplicate staging-directory handle: " + std::string(std::strerror(error)));
    }
    for (std::size_t index = 0; index + 1 < components.size(); ++index) {
        const std::string& component = components[index];
        if (::mkdirat(directory.Get(), component.c_str(), 0700) != 0 && errno != EEXIST) {
            const int error = errno;
            if (applicationAnchor)
                throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                    "metadata file extraction", "create metadata output directory", component, error, true));
            throw std::runtime_error("cannot create a metadata output directory: " + std::string(std::strerror(error)));
        }
        ScopedDescriptor next(::openat(directory.Get(), component.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (next.Get() < 0) {
            const int error = errno;
            if (applicationAnchor)
                throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                    "metadata file extraction", "open metadata output directory without following symlinks", component, error, true));
            throw std::runtime_error("metadata output path contains a symlink or non-directory component: " + std::string(std::strerror(error)));
        }
        directory = std::move(next);
    }
    const std::string& filename = components.back();
    const int descriptor = ::openat(directory.Get(), filename.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor < 0) {
        const int error = errno;
        if (applicationAnchor)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "metadata file extraction", "create metadata output file exclusively without following symlinks", filename, error, true));
        throw std::runtime_error("cannot create a new metadata output file: " + std::string(std::strerror(error)));
    }
    return ScopedDescriptor(descriptor);
}

void WriteAll(int descriptor, const std::uint8_t* bytes, std::size_t size, const std::string& filename, bool applicationAnchor) {
    std::size_t completed = 0;
    while (completed < size) {
        const auto amount = ::write(descriptor, bytes + completed, size - completed);
        if (amount < 0 && errno == EINTR) continue;
        if (amount <= 0) {
            const int error = amount < 0 ? errno : EIO;
            if (applicationAnchor)
                throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                    "metadata file extraction", "write metadata output file", filename, error, true));
            throw std::runtime_error("metadata output write failed: " + std::string(std::strerror(error)));
        }
        completed += static_cast<std::size_t>(amount);
    }
}

void PromoteNoReplace(int parentDescriptor, const std::string& stage, const std::string& output) {
#if defined(__APPLE__)
    if (::renameatx_np(parentDescriptor, stage.c_str(), parentDescriptor, output.c_str(), RENAME_EXCL) != 0) {
        const int error = errno;
        throw std::runtime_error("cannot publish extraction without replacing an existing destination (errno " +
                                 std::to_string(error) + ": " + std::strerror(error) + ")");
    }
#elif defined(__linux__) && defined(SYS_renameat2)
    if (::syscall(SYS_renameat2, parentDescriptor, stage.c_str(), parentDescriptor, output.c_str(), RENAME_NOREPLACE) != 0) {
        const int error = errno;
        throw std::runtime_error("cannot publish extraction without replacing an existing destination (errno " +
                                 std::to_string(error) + ": " + std::strerror(error) + ")");
    }
#else
    throw std::runtime_error("this platform does not provide an atomic no-replace directory promotion operation");
#endif
}

GameDirectoryValidation ValidateGameDirectoryInternal(const std::filesystem::path& path, const std::string& expectedTitleId) {
    GameDirectoryValidation result;
    std::error_code error;
    const auto rootStatus = std::filesystem::symlink_status(path, error);
    if (error || !std::filesystem::is_directory(rootStatus) || std::filesystem::is_symlink(rootStatus)) {
        result.diagnostic = "game input path is not a non-symlink directory";
        return result;
    }
    const auto systemDirectory = path / "sce_sys";
    const auto systemStatus = std::filesystem::symlink_status(systemDirectory, error);
    if (error || !std::filesystem::is_directory(systemStatus) || std::filesystem::is_symlink(systemStatus)) {
        result.diagnostic = "game directory is missing a non-symlink sce_sys directory";
        return result;
    }
    const auto parameters = systemDirectory / "param.json";
    const auto parameterStatus = std::filesystem::symlink_status(parameters, error);
    if (error || !std::filesystem::is_regular_file(parameterStatus) || std::filesystem::is_symlink(parameterStatus)) {
        result.diagnostic = "game directory is missing a regular sce_sys/param.json file";
        return result;
    }
    try {
        result.titleId = JsonTitleId(path);
    } catch (const std::exception& exception) {
        result.diagnostic = std::string("game metadata is invalid: ") + exception.what();
        return result;
    }
    if (result.titleId.empty() || result.titleId.size() > 16 ||
        result.titleId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos) {
        result.diagnostic = "game metadata has no valid title ID";
        return result;
    }
    result.directoryStructureValid = true;
    if (!expectedTitleId.empty() && expectedTitleId != result.titleId) {
        result.diagnostic = "game title ID does not match the package metadata";
        return result;
    }
    const auto executablePath = path / "eboot.bin";
    const auto executableStatus = std::filesystem::symlink_status(executablePath, error);
    if (error == std::errc::no_such_file_or_directory ||
        (!error && executableStatus.type() == std::filesystem::file_type::not_found)) {
        result.executable = ExecutableCompatibility::Missing;
        result.diagnostic = "game directory structure is valid but eboot.bin is missing";
        return result;
    }
    if (error) {
        result.executable = ExecutableCompatibility::Invalid;
        result.diagnostic = "game directory structure is valid but eboot.bin cannot be inspected: " + error.message();
        return result;
    }
    if (!std::filesystem::is_regular_file(executableStatus) || std::filesystem::is_symlink(executableStatus)) {
        result.executable = ExecutableCompatibility::Invalid;
        result.diagnostic = "game directory structure is valid but eboot.bin is not a regular, non-symlink file";
        return result;
    }
    try {
        PackageSource source(executablePath);
        constexpr std::uint64_t MaxValidationBytes = 512ull << 20;
        if (source.Size() == 0) {
            result.executable = ExecutableCompatibility::Invalid;
            result.diagnostic = "eboot.bin is empty";
            return result;
        }
        if (source.Size() > MaxValidationBytes) {
            result.executable = ExecutableCompatibility::NotChecked;
            result.diagnostic = "eboot.bin exceeds the 512 MiB preliminary inspection limit; the existing full conversion validator must decide whether it is supported";
            return result;
        }
        bool unsupported = false;
        std::string diagnostic;
        if (!PreliminarySelfCandidate(source, unsupported, diagnostic)) {
            result.executable = unsupported ? ExecutableCompatibility::Unsupported : ExecutableCompatibility::Invalid;
            result.diagnostic = "eboot.bin is not a valid preliminary SELF/x86-64 ELF candidate: " + diagnostic;
            return result;
        }
        result.executable = ExecutableCompatibility::Candidate;
        result.gameInputEligible = true;
        result.diagnostic = "directory structure and bounded SELF/x86-64 ELF header checks pass; full SELF segment validation runs during conversion, and full conversion readiness is not assessed here";
        return result;
    } catch (const std::exception& exception) {
        result.executable = ExecutableCompatibility::Invalid;
        result.diagnostic = std::string("cannot validate eboot.bin: ") + exception.what();
    }
    return result;
}

}

Inspection InspectPackage(PackageSource& source, const InspectLimits& limits) {
    try {
        Inspection result = InspectOpened(source, limits);
        source.VerifyUnchanged();
        return result;
    } catch (const CancelledInput& exception) {
        Inspection result;
        result.fileBytes = source.Size();
        result.state = result.metadata = AccessState::Cancelled;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    } catch (const std::exception& exception) {
        Inspection result;
        result.fileBytes = source.Size();
        result.state = result.metadata = AccessState::Malformed;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    }
}

Inspection InspectPackage(const std::filesystem::path& path, const InspectLimits& limits) {
    std::error_code pathError;
    const auto pathStatus = std::filesystem::symlink_status(path, pathError);
    if (pathError || !std::filesystem::is_regular_file(pathStatus) || std::filesystem::is_symlink(pathStatus)) {
        Inspection result;
        result.state = result.metadata = AccessState::Malformed;
        result.payload = AccessState::Unavailable;
        result.diagnostic = "input must be a regular, non-symlink package file";
        return result;
    }
    try {
        PackageSource source(path);
        return InspectPackage(source, limits);
    } catch (const std::exception& exception) {
        Inspection result;
        result.state = result.metadata = AccessState::Unavailable;
        result.payload = AccessState::Unavailable;
        result.diagnostic = exception.what();
        return result;
    }
}

static Extraction ExtractPlaintextMetadataPinned(PackageSource& source, const std::filesystem::path& output,
                                                 PinnedDirectory parent, const ExtractLimits& limits,
                                                 std::string* currentStage, const std::string& expectedTitleId) {
    if (currentStage) *currentStage = "metadata inspection";
    if (limits.chunkBytes == 0 || limits.chunkBytes > MaxExtractChunkBytes)
        throw std::runtime_error("extraction chunk size must be between 1 byte and 4 MiB");
    const Inspection inspection = InspectPackage(source, {.cancelled = limits.cancelled});
    if (inspection.state == AccessState::Cancelled) throw std::runtime_error("package operation cancelled");
    if (inspection.format != PackageFormat::Ps5MetadataContainer || inspection.metadata != AccessState::Accessible)
        throw std::runtime_error("only an accessible PS5 CNT metadata container can be extracted without payload processing");
    std::vector<const PackageEntry*> entries;
    std::uint64_t total = 0;
    for (const auto& entry : inspection.entries) {
        if (entry.id == CntNameEntryId || entry.structural) continue;
        if (entry.name.empty()) throw std::runtime_error("metadata has an unnamed entry; refusing partial extraction");
        if (entry.encrypted) throw std::runtime_error("metadata contains protected entries; refusing partial extraction");
        if (entry.size > limits.entryBytes || total > limits.expandedBytes || entry.size > limits.expandedBytes - total)
            throw std::runtime_error("metadata extraction exceeds configured size limits");
        total += entry.size;
        entries.push_back(&entry);
    }
    if (currentStage) *currentStage = "metadata output path validation";
    ValidateOutputPaths(entries);
    if (currentStage) *currentStage = "output parent identity verification";
    VerifyOutputParent(parent);
    struct stat destinationStatus {};
    if (::fstatat(parent.descriptor.Get(), parent.outputName.c_str(), &destinationStatus, AT_SYMLINK_NOFOLLOW) == 0)
        throw std::runtime_error("extraction output already exists");
    if (errno != ENOENT) {
        const int error = errno;
        if (parent.applicationAnchor)
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "destination preflight", "inspect destination without following symlinks", parent.outputName, error, true));
        throw std::runtime_error("cannot inspect extraction output path: " + std::string(std::strerror(error)));
    }
    if (currentStage) *currentStage = "free storage preflight";
    const std::uint64_t available = AvailableBytes(parent.descriptor.Get());
    if (available < total || available - total < limits.freeStorageReserve)
        throw std::runtime_error("insufficient free storage for transactional metadata extraction");
    if (currentStage) *currentStage = "staging directory creation";
    const std::string stageName = CreateStage(parent.descriptor.Get(), parent.outputName);
    bool published = false;
    bool stageIdentityAvailable = false;
    std::uint64_t stageDevice = 0;
    std::uint64_t stageInode = 0;
    ScopedDescriptor stage;
    try {
        if (currentStage) *currentStage = "staging directory identity";
        stage = ScopedDescriptor(::openat(parent.descriptor.Get(), stageName.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (stage.Get() < 0) {
            const int error = errno;
            if (parent.applicationAnchor)
                throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                    "staging directory creation", "open private staging directory without following symlinks", stageName, error, true));
            throw std::runtime_error("cannot open private extraction staging directory: " + std::string(std::strerror(error)));
        }
        struct stat stageStatus {};
        if (::fstat(stage.Get(), &stageStatus) != 0) {
            const int error = errno;
            if (parent.applicationAnchor)
                throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                    "staging directory identity", "inspect private staging directory", stageName, error, true));
            throw std::runtime_error("cannot inspect extraction staging directory: " + std::string(std::strerror(error)));
        }
        if (!S_ISDIR(stageStatus.st_mode)) throw std::runtime_error("private extraction staging entry is not a directory");
        stageDevice = static_cast<std::uint64_t>(stageStatus.st_dev);
        stageInode = static_cast<std::uint64_t>(stageStatus.st_ino);
        stageIdentityAvailable = true;
        std::vector<std::uint8_t> buffer(limits.chunkBytes);
        std::uint64_t completed = 0;
        for (const auto* entry : entries) {
            if (currentStage) *currentStage = "metadata file extraction: " + entry->name;
            CheckCancelled(limits.cancelled);
            const auto entryComponents = Components(entry->name);
            auto outputFile = CreateOutputFile(stage.Get(), entryComponents, parent.applicationAnchor);
            std::uint64_t remaining = entry->size;
            std::uint64_t offset = 0;
            while (remaining) {
                CheckCancelled(limits.cancelled);
                const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size()));
                std::uint64_t absolute = 0;
                std::uint64_t readOffset = 0;
                if (!Add(inspection.metadataOffset, entry->offset, absolute) || !Add(absolute, offset, readOffset))
                    throw std::runtime_error("metadata extraction source offset overflows");
                ReadAt(source, readOffset, buffer.data(), amount, limits.cancelled);
                WriteAll(outputFile.Get(), buffer.data(), amount, entryComponents.back(), parent.applicationAnchor);
                remaining -= amount;
                offset += amount;
                completed += amount;
                if (limits.progress) limits.progress(completed, total);
            }
            if (::fsync(outputFile.Get()) != 0) {
                const int error = errno;
                if (parent.applicationAnchor)
                    throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                        "metadata file extraction", "flush metadata output file", entryComponents.back(), error, true));
                throw std::runtime_error("metadata output flush failed: " + std::string(std::strerror(error)));
            }
            const int outputDescriptor = outputFile.Release();
            if (::close(outputDescriptor) != 0) {
                const int error = errno;
                if (parent.applicationAnchor)
                    throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                        "metadata file extraction", "close metadata output file", entryComponents.back(), error, true));
                throw std::runtime_error("metadata output close failed: " + std::string(std::strerror(error)));
            }
        }
        if (currentStage) *currentStage = "source and output identity verification";
        CheckCancelled(limits.cancelled);
        source.VerifyUnchanged();
        VerifyOutputParent(parent);
        VerifyStageDirectory(parent.descriptor.Get(), stageName, stage.Get(), stageDevice, stageInode, parent.applicationAnchor);
        if (currentStage) *currentStage = "staging directory synchronization";
        SyncDirectoryTree(stage.Get(), limits.cancelled, parent.applicationAnchor);
        CheckCancelled(limits.cancelled);
        source.VerifyUnchanged();
        VerifyOutputParent(parent);
        VerifyStageDirectory(parent.descriptor.Get(), stageName, stage.Get(), stageDevice, stageInode, parent.applicationAnchor);
        CheckCancelled(limits.cancelled);
        if (currentStage) *currentStage = "atomic non-overwriting publication";
        PromoteNoReplace(parent.descriptor.Get(), stageName, parent.outputName);
        published = true;
        if (currentStage) *currentStage = "published destination identity";
        VerifyOutputParent(parent);
        VerifyStageDirectory(parent.descriptor.Get(), parent.outputName, stage.Get(), stageDevice, stageInode, parent.applicationAnchor);
        if (currentStage) *currentStage = "published directory durability";
        if (::fsync(parent.descriptor.Get()) != 0) {
            const int error = errno;
            if (parent.applicationAnchor)
                throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                    "published directory durability", "flush extraction parent directory after publication", "<trusted root>", error, true));
            throw std::runtime_error("extraction was published but parent-directory durability could not be confirmed (errno " +
                                     std::to_string(error) + ": " + std::strerror(error) + ")");
        }
    } catch (const std::exception& error) {
        if (published)
            throw std::runtime_error("extraction was published but post-publication verification failed: " + std::string(error.what()));
        if (stageIdentityAvailable) RemoveStageAt(parent.descriptor.Get(), stageName.c_str(), stageDevice, stageInode);
        throw;
    } catch (...) {
        if (!published && stageIdentityAvailable) RemoveStageAt(parent.descriptor.Get(), stageName.c_str(), stageDevice, stageInode);
        throw;
    }
    Extraction result;
    result.directory = output;
    result.files = static_cast<std::uint32_t>(entries.size());
    result.bytes = total;
    result.titleId = inspection.titleId;
    if (currentStage) *currentStage = "published directory validation";
    const auto validation = ValidateGameDirectoryInternal(output, expectedTitleId.empty() ? inspection.titleId : expectedTitleId);
    result.directoryStructureValid = validation.directoryStructureValid;
    result.executable = validation.executable;
    result.preliminaryExecutableCandidate = validation.executable == ExecutableCompatibility::Candidate;
    result.executableCompatible = validation.executable == ExecutableCompatibility::Compatible;
    result.gameInputEligible = validation.gameInputEligible;
    result.fullConversionReady = validation.fullConversionReady;
    result.directoryValidationDiagnostic = validation.diagnostic;
    result.diagnostic = "metadata extraction completed; preliminary executable status is " +
        ExecutableCompatibilityName(validation.executable) + "; game input eligibility is " +
        std::string(result.gameInputEligible ? "validated" : "not established") +
        "; directory validation: " + validation.diagnostic +
        "; full conversion readiness is not assessed by metadata extraction";
    return result;
}

Extraction ExtractPlaintextMetadata(PackageSource& source, const std::filesystem::path& output,
                                    const ExtractLimits& limits) {
    PinnedDirectory parent = OpenOutputParent(output);
    return ExtractPlaintextMetadataPinned(source, output, std::move(parent), limits, nullptr, {});
}

Extraction ExtractPlaintextMetadataAt(PackageSource& source, int trustedParentDescriptor,
                                      const std::filesystem::path& trustedParentIdentityPath,
                                      const std::string& outputName, const ExtractLimits& limits) {
    return ExtractPlaintextMetadataAt(source, trustedParentDescriptor, trustedParentIdentityPath, outputName, {}, limits);
}

Extraction ExtractPlaintextMetadataAt(PackageSource& source, int trustedParentDescriptor,
                                      const std::filesystem::path& trustedParentIdentityPath,
                                      const std::string& outputName, const std::string& expectedTitleId,
                                      const ExtractLimits& limits) {
    std::string stage = "anchor establishment";
    try {
        PinnedDirectory parent = OpenOutputParentDescriptor(trustedParentDescriptor, trustedParentIdentityPath, outputName);
        const std::filesystem::path output = trustedParentIdentityPath / outputName;
        return ExtractPlaintextMetadataPinned(source, output, std::move(parent), limits, &stage, expectedTitleId);
    } catch (const std::exception& error) {
        throw std::runtime_error("extraction stage " + stage + " failed; trusted application anchor established=" +
                                 std::string(stage == "anchor establishment" ? "no" : "yes") + "; " + error.what());
    }
}

Extraction ExtractPlaintextMetadata(const std::filesystem::path& path, const std::filesystem::path& output,
                                    const ExtractLimits& limits) {
    PackageSource source(path);
    return ExtractPlaintextMetadata(source, output, limits);
}

GameDirectoryValidation ValidateGameDirectory(const std::filesystem::path& path, const std::string& expectedTitleId) {
    return ValidateGameDirectoryInternal(path, expectedTitleId);
}

std::string ExecutableCompatibilityName(ExecutableCompatibility value) {
    switch (value) {
        case ExecutableCompatibility::NotChecked: return "not-checked";
        case ExecutableCompatibility::Missing: return "missing";
        case ExecutableCompatibility::Candidate: return "candidate";
        case ExecutableCompatibility::Compatible: return "compatible";
        case ExecutableCompatibility::Invalid: return "invalid";
        case ExecutableCompatibility::Unsupported: return "unsupported";
    }
    return "unknown";
}

std::string FormatName(PackageFormat format) {
    switch (format) {
        case PackageFormat::OrdinaryArchive: return "ordinary archive";
        case PackageFormat::Ps4Package: return "PS4 PKG";
        case PackageFormat::Ps5Finalized: return "PS5 finalized PKG";
        case PackageFormat::Ps5Patch: return "PS5 patch PKG";
        case PackageFormat::Ps5MetadataContainer: return "PS5 CNT metadata container";
        default: return "unknown";
    }
}

std::string AccessName(AccessState state) {
    switch (state) {
        case AccessState::Accessible: return "accessible";
        case AccessState::Protected: return "protected";
        case AccessState::Unsupported: return "unsupported";
        case AccessState::Unavailable: return "unavailable";
        case AccessState::Incomplete: return "incomplete";
        case AccessState::Malformed: return "malformed";
        case AccessState::NotPresent: return "not-present";
        case AccessState::Cancelled: return "cancelled";
    }
    return "unknown";
}

std::string ContentClassName(ContentClass value) {
    switch (value) {
        case ContentClass::BaseGame: return "base-game";
        case ContentClass::Update: return "update";
        case ContentClass::Dlc: return "dlc";
        default: return "unknown";
    }
}

}
