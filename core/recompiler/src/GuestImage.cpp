#include "GuestImage.hpp"
#include "CheckedSize.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <span>
#include <stdexcept>

namespace rx {
namespace {

constexpr std::uint64_t InlineDataBytes = 256;
constexpr std::uint64_t ZeroRunBytes = 16384;
constexpr std::uint32_t ProgramLoad = 1;
constexpr std::uint32_t ProgramDynamic = 2;
constexpr std::uint32_t ProgramTls = 7;
constexpr std::uint32_t ProgramProcessParameters = 0x61000001;
constexpr std::int64_t TagNull = 0;
constexpr std::int64_t TagPltRelocationSize = 2;
constexpr std::int64_t TagStringTable = 5;
constexpr std::int64_t TagStringSize = 10;
constexpr std::int64_t TagSymbolTable = 6;
constexpr std::int64_t TagRela = 7;
constexpr std::int64_t TagRelaSize = 8;
constexpr std::int64_t TagRelaEntry = 9;
constexpr std::int64_t TagSymbolEntry = 11;
constexpr std::int64_t TagPltRelocationType = 20;
constexpr std::int64_t TagJumpRelocations = 23;
constexpr std::uint32_t RelocationNone = 0;
constexpr std::uint32_t Relocation64 = 1;
constexpr std::uint32_t RelocationCopy = 5;
constexpr std::uint32_t RelocationGlobalData = 6;
constexpr std::uint32_t RelocationJumpSlot = 7;
constexpr std::uint32_t RelocationRelative = 8;
constexpr std::uint8_t BindingWeak = 2;
constexpr std::uint8_t TypeTls = 6;
constexpr std::uint64_t PageAlignment = 0x4000;
constexpr std::uint64_t ImageChunkBytes = 1024 * 1024;

struct ProgramHeader {
    std::uint32_t type;
    std::uint32_t flags;
    std::uint64_t offset;
    std::uint64_t address;
    std::uint64_t physical;
    std::uint64_t fileSize;
    std::uint64_t memorySize;
    std::uint64_t alignment;
};

struct Symbol {
    std::uint32_t name;
    std::uint8_t info;
    std::uint8_t other;
    std::uint16_t section;
    std::uint64_t value;
    std::uint64_t size;
};

struct Rela {
    std::uint64_t offset;
    std::uint64_t info;
    std::int64_t addend;
};

std::uint64_t Add(std::uint64_t left, std::uint64_t right, const char* error) {
    if (right > UINT64_MAX - left) throw std::runtime_error(error);
    return left + right;
}

std::uint64_t Multiply(std::uint64_t left, std::uint64_t right, const char* error) {
    if (left != 0 && right > UINT64_MAX / left) throw std::runtime_error(error);
    return left * right;
}

class ElfFile {
public:
    explicit ElfFile(const std::filesystem::path& path) {
        stream_.open(path, std::ios::binary);
        if (!stream_) throw std::runtime_error("cannot open " + path.string());
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error) throw std::runtime_error("cannot stat " + path.string() + ": " + error.message());
        size_ = CheckedSizeToUint64(size, "ELF file size");
        if (size_ < 64 || std::memcmp(ReadBytes(0, 16).data(), "\x7f" "ELF", 4) != 0 || Read<std::uint8_t>(4) != 2 || Read<std::uint8_t>(5) != 1)
            throw std::runtime_error(path.string() + " is not a little-endian 64-bit ELF file");
        if (Read<std::uint16_t>(18) != 62) throw std::runtime_error(path.string() + " is not an x86-64 ELF file");
        entry_ = Read<std::uint64_t>(24);
        const auto programOffset = Read<std::uint64_t>(32);
        const auto programSize = Read<std::uint16_t>(54);
        const auto programCount = Read<std::uint16_t>(56);
        if (programCount != 0 && programSize < sizeof(ProgramHeader)) throw std::runtime_error("ELF program-header entries are too small");
        for (std::uint16_t index = 0; index < programCount; ++index) {
            const auto stride = Multiply(index, programSize, "ELF program-header table overflows");
            programs_.push_back(Read<ProgramHeader>(Add(programOffset, stride, "ELF program-header table overflows")));
        }
    }

    template <typename T>
    T Read(std::uint64_t offset) const {
        if (offset > size_ || sizeof(T) > size_ - offset || offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()))
            throw std::runtime_error("the ELF file is truncated or its offset exceeds stream limits");
        T value;
        stream_.clear();
        stream_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        stream_.read(reinterpret_cast<char*>(&value), static_cast<std::streamsize>(sizeof(value)));
        if (!stream_) throw std::runtime_error("cannot read the ELF file");
        return value;
    }

    std::uint64_t FileOffset(std::uint64_t address, std::uint64_t size) const {
        for (const auto& program : programs_) {
            if (program.type != ProgramLoad) continue;
            if (address >= program.address && address - program.address <= program.fileSize && size <= program.fileSize - (address - program.address))
                return Add(program.offset, address - program.address, "ELF file offset overflows");
        }
        throw std::runtime_error(std::format("address {:#x} is not in the file", address));
    }

    std::string String(std::uint64_t table, std::uint32_t index, std::uint64_t tableSize) const {
        constexpr std::uint64_t MaximumSymbolNameBytes = 65536;
        if (index >= tableSize) throw std::runtime_error("ELF symbol name lies outside its declared string table");
        const auto tableOffset = FileOffset(table, tableSize);
        std::uint64_t offset = Add(tableOffset, index, "ELF string table offset overflows");
        const auto maximum = std::min(MaximumSymbolNameBytes, tableSize - index);
        std::string text;
        char buffer[256];
        while (text.size() < maximum) {
            const auto remaining = maximum - text.size();
            const auto count = static_cast<std::streamsize>(std::min<std::uint64_t>(sizeof(buffer), remaining));
            stream_.clear();
            stream_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
            stream_.read(buffer, count);
            const auto read = stream_.gcount();
            if (read <= 0) throw std::runtime_error("cannot read an ELF string");
            const auto* terminator = static_cast<const char*>(std::memchr(buffer, 0, static_cast<std::size_t>(read)));
            const auto length = terminator ? static_cast<std::size_t>(terminator - buffer) : static_cast<std::size_t>(read);
            text.append(buffer, length);
            offset += length;
            if (terminator) return text;
            if (length == 0) throw std::runtime_error("invalid ELF string table");
        }
        throw std::runtime_error("ELF symbol name is not terminated within the bounded string-table entry");
    }

    std::uint64_t Size() const { return size_; }
    void ReadInto(std::uint64_t offset, std::uint8_t* destination, std::uint64_t count) const {
        if (offset > size_ || count > size_ - offset) throw std::runtime_error("ELF segment lies outside the file");
        constexpr std::uint64_t ChunkBytes = 1024 * 1024;
        std::uint64_t copied = 0;
        while (copied < count) {
            const auto chunk = std::min(ChunkBytes, count - copied);
            const auto position = offset + copied;
            if (position > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) throw std::runtime_error("ELF file offset exceeds stream limits");
            stream_.clear();
            stream_.seekg(static_cast<std::streamoff>(position), std::ios::beg);
            stream_.read(reinterpret_cast<char*>(destination + static_cast<std::size_t>(copied)), static_cast<std::streamsize>(chunk));
            if (!stream_) throw std::runtime_error("cannot read ELF load segment");
            copied += chunk;
        }
    }
    const std::vector<ProgramHeader>& Programs() const { return programs_; }
    std::uint64_t Entry() const { return entry_; }

private:
    std::vector<std::uint8_t> ReadBytes(std::uint64_t offset, std::size_t count) const {
        if (offset > size_ || count > size_ - offset) throw std::runtime_error("the ELF file is truncated");
        std::vector<std::uint8_t> bytes(count);
        if (count) ReadInto(offset, bytes.data(), count);
        return bytes;
    }

    mutable std::ifstream stream_;
    std::uint64_t size_ = 0;
    std::vector<ProgramHeader> programs_;
    std::uint64_t entry_ = 0;
};

std::map<std::int64_t, std::uint64_t> DynamicTags(const ElfFile& file, std::uint64_t offset, std::uint64_t size) {
    constexpr std::uint64_t EntryBytes = 16;
    if (size == 0 || size % EntryBytes != 0) throw std::runtime_error("ELF dynamic segment has an invalid entry-table size");
    if (offset > file.Size() || size > file.Size() - offset) throw std::runtime_error("ELF dynamic segment lies outside the file");
    std::map<std::int64_t, std::uint64_t> tags;
    for (std::uint64_t relative = 0; relative < size; relative += EntryBytes) {
        const auto entry = Add(offset, relative, "ELF dynamic entry offset overflows");
        const auto tag = file.Read<std::int64_t>(entry);
        if (tag == TagNull) return tags;
        tags[tag] = file.Read<std::uint64_t>(Add(entry, 8, "ELF dynamic value offset overflows"));
    }
    throw std::runtime_error("ELF dynamic segment has no terminating DT_NULL entry");
}

std::int64_t AddSigned(std::int64_t left, std::int64_t right, const char* error) {
    if ((right > 0 && left > INT64_MAX - right) || (right < 0 && left < INT64_MIN - right))
        throw std::runtime_error(error);
    return left + right;
}

std::string Quoted(const std::string& name, ObjectFormat format) {
    return "\"" + std::string(format == ObjectFormat::MachO ? "_" : "") + name + "\"";
}

std::optional<JumpImport> JumpImportNamed(const std::string& symbol) {
    static const std::map<std::string, JumpImport> names{
        {"gNQ1V2vfXDE", JumpImport::SetJump}, {"sjpkrhugvVI", JumpImport::SetJump}, {"aRo9AhFUXcM", JumpImport::SetJump},
        {"lKEN2IebgJ0", JumpImport::LongJump}, {"+F+9hhi6k9Q", JumpImport::LongJump}, {"pebqbE5ws8s", JumpImport::LongJump},
        {"setjmp", JumpImport::SetJump}, {"_setjmp", JumpImport::SetJump}, {"sigsetjmp", JumpImport::SetJump}, {"__sigsetjmp", JumpImport::SetJump},
        {"longjmp", JumpImport::LongJump}, {"_longjmp", JumpImport::LongJump}, {"siglongjmp", JumpImport::LongJump}, {"__longjmp_chk", JumpImport::LongJump},
    };
    const auto name = symbol.substr(0, symbol.find('#'));
    const auto found = names.find(name);
    if (found == names.end()) return std::nullopt;
    return found->second;
}

std::string Signed(std::int64_t value) {
    if (value == 0) return "";
    if (value < 0) return std::format("-{:#x}", static_cast<std::uint64_t>(0) - static_cast<std::uint64_t>(value));
    return std::format("+{:#x}", value);
}

}

namespace {

GuestImageLayout ReadGuestImageInternal(const ElfFile& file, const std::filesystem::path& input, bool materialize) {
    GuestImageLayout layout;
    std::uint64_t low = UINT64_MAX;
    std::uint64_t high = 0;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> dynamic;
    for (const auto& program : file.Programs()) {
        if (program.type == ProgramDynamic) {
            if (dynamic) throw std::runtime_error("ELF has more than one dynamic segment");
            dynamic = std::pair{program.offset, program.fileSize};
        }
        if (program.type == ProgramTls) layout.tls = ImageTls{program.address, program.fileSize, program.memorySize, program.alignment};
        if (program.type == ProgramProcessParameters) {
            if (layout.processParameters) throw std::runtime_error(input.string() + " has more than one process parameter segment");
            layout.processParameters = std::pair{program.address, program.fileSize};
        }
        if (program.type != ProgramLoad || program.memorySize == 0) continue;
        if (program.memorySize > UINT64_MAX - program.address) throw std::runtime_error("ELF load segment address range overflows");
        low = std::min(low, program.address);
        high = std::max(high, program.address + program.memorySize);
    }
    if (low == UINT64_MAX) throw std::runtime_error(input.string() + " has no load segments");
    layout.low = low / PageAlignment * PageAlignment;
    layout.entry = file.Entry();
    layout.virtualSize = high - layout.low;
    if (layout.virtualSize > std::numeric_limits<std::size_t>::max() && materialize)
        throw std::runtime_error("guest image exceeds addressable memory");
    if (materialize) layout.bytes.assign(static_cast<std::size_t>(layout.virtualSize), 0);
    for (const auto& program : file.Programs()) {
        if (program.type != ProgramLoad || program.memorySize == 0) continue;
        if (program.fileSize > program.memorySize) throw std::runtime_error("a load segment file size exceeds its memory size");
        if (program.offset > file.Size() || program.fileSize > file.Size() - program.offset) throw std::runtime_error("a load segment runs past the end of the file");
        layout.segments.push_back({program.address, program.offset, program.fileSize, program.memorySize});
        if (materialize && program.fileSize != 0)
            file.ReadInto(program.offset, layout.bytes.data() + static_cast<std::size_t>(program.address - layout.low), program.fileSize);
    }
    if (!dynamic) return layout;

    auto tags = DynamicTags(file, dynamic->first, dynamic->second);
    if (tags.contains(TagRelaEntry) && tags[TagRelaEntry] != sizeof(Rela)) throw std::runtime_error("unexpected RELA entry size");
    if (tags.contains(TagSymbolEntry) && tags[TagSymbolEntry] != sizeof(Symbol)) throw std::runtime_error("unexpected symbol entry size");
    if (tags.contains(TagPltRelocationType) && tags[TagPltRelocationType] != TagRela) throw std::runtime_error("PLT relocations are not RELA");

    const auto relocate = [&](std::uint64_t address, std::uint64_t bytes) {
        if (bytes == 0) return;
        if (bytes % sizeof(Rela) != 0) throw std::runtime_error("ELF relocation table has a truncated entry");
        const auto start = file.FileOffset(address, bytes);
        for (std::uint64_t index = 0; index < bytes / sizeof(Rela); ++index) {
            const auto rela = file.Read<Rela>(start + index * sizeof(Rela));
            const auto type = static_cast<std::uint32_t>(rela.info);
            const auto symbolIndex = static_cast<std::uint32_t>(rela.info >> 32);
            if (type == RelocationNone) continue;
            if (rela.offset < layout.low || rela.offset - layout.low > layout.virtualSize || 8 > layout.virtualSize - (rela.offset - layout.low))
                throw std::runtime_error(std::format("relocation at {:#x} is outside the image", rela.offset));
            ImageFixup fixup;
            fixup.offset = rela.offset - layout.low;
            if (type == RelocationRelative) {
                fixup.kind = FixupKind::Image;
                if (layout.low > static_cast<std::uint64_t>(INT64_MAX)) throw std::runtime_error("guest image base exceeds signed relocation range");
                const auto lowSigned = static_cast<std::int64_t>(layout.low);
                if (rela.addend < INT64_MIN + lowSigned)
                    throw std::runtime_error("relative relocation addend exceeds signed range");
                fixup.addend = rela.addend - lowSigned;
            } else if (type == Relocation64 || type == RelocationGlobalData || type == RelocationJumpSlot) {
                if (!tags.contains(TagSymbolTable) || !tags.contains(TagStringTable) || !tags.contains(TagStringSize))
                    throw std::runtime_error("a symbol relocation lacks a bounded ELF symbol or string table");
                const auto symbolOffset = Add(tags[TagSymbolTable], Multiply(symbolIndex, sizeof(Symbol), "ELF symbol offset overflows"),
                                              "ELF symbol offset overflows");
                const auto symbol = file.Read<Symbol>(file.FileOffset(symbolOffset, sizeof(Symbol)));
                if ((symbol.info & 0x0F) == TypeTls) throw std::runtime_error(std::format("relocation at {:#x} names a TLS symbol", rela.offset));
                const std::int64_t addend = type == Relocation64 ? rela.addend : 0;
                if (symbol.section != 0) {
                    if (symbol.value < layout.low || symbol.value - layout.low > static_cast<std::uint64_t>(INT64_MAX))
                        throw std::runtime_error("defined symbol relocation is outside signed image range");
                    fixup.kind = FixupKind::Image;
                    fixup.addend = AddSigned(static_cast<std::int64_t>(symbol.value - layout.low), addend,
                                             "defined symbol relocation addend overflows signed range");
                } else {
                    fixup.kind = FixupKind::Symbol;
                    fixup.symbol = file.String(tags[TagStringTable], symbol.name, tags[TagStringSize]);
                    fixup.addend = addend;
                    fixup.weak = (symbol.info >> 4) == BindingWeak;
                }
            } else if (type == RelocationCopy) {
                throw std::runtime_error(std::format("copy relocation at {:#x} is not supported", rela.offset));
            } else {
                throw std::runtime_error(std::format("relocation type {} at {:#x} is not supported", type, rela.offset));
            }
            layout.fixups.push_back(fixup);
        }
    };
    if (tags.contains(TagRela)) relocate(tags[TagRela], tags.contains(TagRelaSize) ? tags[TagRelaSize] : 0);
    if (tags.contains(TagJumpRelocations)) relocate(tags[TagJumpRelocations], tags.contains(TagPltRelocationSize) ? tags[TagPltRelocationSize] : 0);
    std::sort(layout.fixups.begin(), layout.fixups.end(), [](const ImageFixup& left, const ImageFixup& right) { return left.offset < right.offset; });
    for (std::size_t index = 1; index < layout.fixups.size(); ++index) {
        if (layout.fixups[index].offset < layout.fixups[index - 1].offset + 8)
            throw std::runtime_error(std::format("relocations at image offsets {:#x} and {:#x} overlap", layout.fixups[index - 1].offset, layout.fixups[index].offset));
    }
    if (materialize) for (const auto& fixup : layout.fixups) std::memset(layout.bytes.data() + static_cast<std::size_t>(fixup.offset), 0, 8);
    return layout;
}

}

GuestImageLayout ReadGuestImage(const std::filesystem::path& input) {
    const ElfFile file(input);
    return ReadGuestImageInternal(file, input, true);
}

GuestImageLayout ReadGuestImageMetadata(const std::filesystem::path& input) {
    const ElfFile file(input);
    return ReadGuestImageInternal(file, input, false);
}

JumpImports FindJumpImports(const GuestImageLayout& layout) {
    JumpImports jumps;
    for (const auto& fixup : layout.fixups) {
        if (fixup.kind != FixupKind::Symbol || fixup.addend != 0) continue;
        if (const auto kind = JumpImportNamed(fixup.symbol)) jumps[layout.low + fixup.offset] = *kind;
    }
    return jumps;
}

JumpImports ReadJumpImports(const std::filesystem::path& input, const std::function<void(std::uint64_t)>& imagePointer) {
    const ElfFile file(input);
    std::uint64_t low = UINT64_MAX;
    std::uint64_t high = 0;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> dynamic;
    for (const auto& program : file.Programs()) {
        if (program.type == ProgramDynamic) {
            if (dynamic) throw std::runtime_error("ELF has more than one dynamic segment");
            dynamic = std::pair{program.offset, program.fileSize};
        }
        if (program.type != ProgramLoad || program.memorySize == 0) continue;
        if (program.memorySize > UINT64_MAX - program.address) throw std::runtime_error("ELF load segment address range overflows");
        low = std::min(low, program.address);
        high = std::max(high, program.address + program.memorySize);
    }
    if (!dynamic) return {};
    if (low == UINT64_MAX) throw std::runtime_error(input.string() + " has no load segments");
    auto tags = DynamicTags(file, dynamic->first, dynamic->second);
    if (tags.contains(TagRelaEntry) && tags[TagRelaEntry] != sizeof(Rela)) throw std::runtime_error("unexpected RELA entry size");
    if (tags.contains(TagSymbolEntry) && tags[TagSymbolEntry] != sizeof(Symbol)) throw std::runtime_error("unexpected symbol entry size");
    if (tags.contains(TagPltRelocationType) && tags[TagPltRelocationType] != TagRela) throw std::runtime_error("PLT relocations are not RELA");
    JumpImports jumps;
    const auto read = [&](std::int64_t addressTag, std::int64_t sizeTag) {
        if (!tags.contains(addressTag) || !tags.contains(sizeTag) || tags[sizeTag] == 0) return;
        const auto byteCount = tags[sizeTag];
        if (byteCount % sizeof(Rela) != 0) throw std::runtime_error("ELF relocation table has a truncated entry");
        const auto start = file.FileOffset(tags[addressTag], byteCount);
        for (std::uint64_t index = 0; index < byteCount / sizeof(Rela); ++index) {
            const auto rela = file.Read<Rela>(start + index * sizeof(Rela));
            const auto type = static_cast<std::uint32_t>(rela.info);
            const auto symbolIndex = static_cast<std::uint32_t>(rela.info >> 32);
            if (type == RelocationNone) continue;
            if (rela.offset < low || rela.offset - low > high - low || 8 > high - low - (rela.offset - low))
                throw std::runtime_error(std::format("relocation at {:#x} is outside the image", rela.offset));
            if (type == RelocationRelative) {
                if (imagePointer) imagePointer(static_cast<std::uint64_t>(rela.addend));
                continue;
            }
            if (type == RelocationCopy) throw std::runtime_error(std::format("copy relocation at {:#x} is not supported", rela.offset));
            if (type != Relocation64 && type != RelocationGlobalData && type != RelocationJumpSlot)
                throw std::runtime_error(std::format("relocation type {} at {:#x} is not supported", type, rela.offset));
            if (!tags.contains(TagSymbolTable) || !tags.contains(TagStringTable) || !tags.contains(TagStringSize))
                throw std::runtime_error("a symbol relocation lacks a bounded ELF symbol or string table");
            const auto symbolAddress = Add(tags[TagSymbolTable], Multiply(symbolIndex, sizeof(Symbol), "ELF symbol offset overflows"),
                                           "ELF symbol offset overflows");
            const auto symbol = file.Read<Symbol>(file.FileOffset(symbolAddress, sizeof(Symbol)));
            if ((symbol.info & 0x0F) == TypeTls) throw std::runtime_error(std::format("relocation at {:#x} names a TLS symbol", rela.offset));
            if (symbol.section != 0) {
                if (imagePointer) imagePointer(symbol.value + (type == Relocation64 ? static_cast<std::uint64_t>(rela.addend) : 0));
                continue;
            }
            const auto name = file.String(tags[TagStringTable], symbol.name, tags[TagStringSize]);
            if (rela.addend == 0 || type != Relocation64)
                if (const auto kind = JumpImportNamed(name)) jumps[rela.offset] = *kind;
        }
    };
    read(TagRela, TagRelaSize);
    read(TagJumpRelocations, TagPltRelocationSize);
    return jumps;
}

void WriteGuestImage(const GuestImageLayout& layout, const std::filesystem::path& directory, ObjectFormat format, std::uint64_t entry) {
    std::filesystem::create_directories(directory);
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto name = entry.path().filename().string();
        if (name == "Image.bin" || (name.starts_with("Image.") && name.ends_with(".bin"))) std::filesystem::remove(entry.path());
    }

    const bool macho = format == ObjectFormat::MachO;
    const std::string image = macho ? "_rx_guest_image" : "rx_guest_image";
    std::string assembly;
    if (macho) {
        assembly += "    .section __DATA,__rx_image\n    .p2align 14\n";
        assembly += "    .globl " + image + "\n    .private_extern " + image + "\n";
    } else {
        assembly += "    .section .data.rx_guest_image,\"aw\",@progbits\n    .balign 16384\n";
        assembly += "    .globl " + image + "\n    .hidden " + image + "\n    .type " + image + ",@object\n";
    }
    std::map<std::string, bool> symbols;
    for (const auto& fixup : layout.fixups) {
        if (fixup.kind == FixupKind::Symbol) symbols[fixup.symbol] = symbols.contains(fixup.symbol) ? (symbols[fixup.symbol] && fixup.weak) : fixup.weak;
    }
    for (const auto& [name, weak] : symbols) {
        if (weak) assembly += std::string(macho ? "    .weak_reference " : "    .weak ") + Quoted(name, format) + "\n";
    }
    assembly += image + ":\n";
    std::uint64_t position = 0;
    std::size_t chunks = 0;
    const auto data = [&](std::uint64_t begin, std::uint64_t end) {
        if (end - begin <= InlineDataBytes) {
            for (std::uint64_t line = begin; line < end; line += 16) {
                assembly += "    .byte ";
                for (std::uint64_t index = line; index < std::min(end, line + 16); ++index)
                    assembly += std::format("{}{:#04x}", index == line ? "" : ",", layout.bytes[index]);
                assembly += "\n";
            }
            return;
        }
        const auto name = std::format("Image.{:05}.bin", chunks++);
        std::ofstream binary(directory / name, std::ios::binary);
        binary.write(reinterpret_cast<const char*>(layout.bytes.data() + begin), static_cast<std::streamsize>(end - begin));
        if (!binary) throw std::runtime_error("cannot write " + name);
        assembly += std::format("    .incbin \"{}\"\n", name);
    };
    const auto copy = [&](std::uint64_t end) {
        std::uint64_t start = position;
        std::uint64_t cursor = position;
        while (cursor < end) {
            if (layout.bytes[cursor] != 0) {
                ++cursor;
                continue;
            }
            std::uint64_t zeros = cursor;
            while (zeros < end && layout.bytes[zeros] == 0) ++zeros;
            if (zeros - cursor >= ZeroRunBytes) {
                if (cursor > start) data(start, cursor);
                assembly += std::format("    .zero {:#x}\n", zeros - cursor);
                start = zeros;
            }
            cursor = zeros;
        }
        if (end > start) data(start, end);
        position = end;
    };
    for (const auto& fixup : layout.fixups) {
        copy(fixup.offset);
        if (fixup.kind == FixupKind::Image) assembly += "    .quad " + image + Signed(fixup.addend) + "\n";
        else assembly += "    .quad " + Quoted(fixup.symbol, format) + Signed(fixup.addend) + "\n";
        position += 8;
    }
    copy(layout.bytes.size());
    if (!macho) assembly += std::format("    .size {}, {:#x}\n    .section .note.GNU-stack,\"\",@progbits\n", image, layout.bytes.size());
    {
        std::ofstream stream(directory / "Image.s", std::ios::binary);
        stream << assembly;
        if (!stream) throw std::runtime_error("cannot write Image.s");
    }

    const ImageTls tls = layout.tls.value_or(ImageTls{});
    std::string source;
    source += "#include \"rx/Runtime.hpp\"\n\n";
    source += "extern \"C\" unsigned char rx_guest_image[];\n\n";
    source += std::format("extern \"C\" const std::uint64_t rx_guest_image_low = {:#x}ull;\n", layout.low);
    source += std::format("extern \"C\" const std::uint64_t rx_guest_image_size = {:#x}ull;\n", layout.bytes.size());
    source += std::format("extern \"C\" const std::uint64_t rx_guest_entry = {:#x}ull;\n", entry);
    source += std::format("extern \"C\" const std::uint64_t rx_guest_tls_address = {:#x}ull;\n", tls.address);
    source += std::format("extern \"C\" const std::uint64_t rx_guest_tls_file_size = {:#x}ull;\n", tls.fileSize);
    source += std::format("extern \"C\" const std::uint64_t rx_guest_tls_memory_size = {:#x}ull;\n", tls.memorySize);
    source += std::format("extern \"C\" const std::uint64_t rx_guest_tls_alignment = {:#x}ull;\n\n", tls.alignment);
    source += std::format("static const bool rx_guest_image_placed = (rx_module_base = reinterpret_cast<std::uint64_t>(rx_guest_image) - {:#x}ull, true);\n", layout.low);
    if (layout.processParameters)
        source += std::format("static const bool rx_guest_process_parameters_registered = (rx::RegisterGuestProcessParameters(rx_module_base + {:#x}ull, {:#x}ull), true);\n",
                              layout.processParameters->first, layout.processParameters->second);
    if (tls.memorySize != 0)
        source += "static const bool rx_guest_tls_registered = (rx::RegisterGuestTls(rx_module_base + rx_guest_tls_address, rx_guest_tls_file_size, rx_guest_tls_memory_size, rx_guest_tls_alignment), true);\n";
    std::ofstream stream(directory / "Image.cpp", std::ios::binary);
    stream << source;
    if (!stream) throw std::runtime_error("cannot write Image.cpp");
}

void WriteGuestImageFromFile(const std::filesystem::path& input, const std::filesystem::path& directory, ObjectFormat format, std::uint64_t entry) {
    const ElfFile file(input);
    const auto layout = ReadGuestImageInternal(file, input, false);
    std::filesystem::create_directories(directory);
    for (const auto& entryPath : std::filesystem::directory_iterator(directory)) {
        const auto name = entryPath.path().filename().string();
        if (name == "Image.bin" || (name.starts_with("Image.") && name.ends_with(".bin"))) std::filesystem::remove(entryPath.path());
    }

    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
    ranges.reserve(layout.segments.size());
    for (const auto& segment : layout.segments) {
        if (segment.fileSize == 0) continue;
        if (segment.address < layout.low || segment.fileSize > UINT64_MAX - (segment.address - layout.low))
            throw std::runtime_error("ELF file-backed image range overflows");
        const auto start = segment.address - layout.low;
        ranges.emplace_back(start, start + segment.fileSize);
    }
    std::sort(ranges.begin(), ranges.end());
    std::vector<std::pair<std::uint64_t, std::uint64_t>> mergedRanges;
    for (const auto& range : ranges) {
        if (!mergedRanges.empty() && range.first <= mergedRanges.back().second)
            mergedRanges.back().second = std::max(mergedRanges.back().second, range.second);
        else mergedRanges.push_back(range);
    }

    const auto readImage = [&](std::uint64_t begin, std::span<std::uint8_t> destination) {
        if (begin > layout.virtualSize || destination.size() > layout.virtualSize - begin)
            throw std::runtime_error("guest image read lies outside the virtual image");
        std::fill(destination.begin(), destination.end(), 0);
        const auto end = begin + destination.size();
        for (const auto& segment : layout.segments) {
            if (segment.fileSize == 0) continue;
            const auto segmentStart = segment.address - layout.low;
            const auto segmentEnd = segmentStart + segment.fileSize;
            const auto overlapStart = std::max(begin, segmentStart);
            const auto overlapEnd = std::min(end, segmentEnd);
            if (overlapStart >= overlapEnd) continue;
            const auto fileOffset = Add(segment.fileOffset, overlapStart - segmentStart, "ELF segment file offset overflows");
            const auto destinationOffset = static_cast<std::size_t>(overlapStart - begin);
            file.ReadInto(fileOffset, destination.data() + destinationOffset, overlapEnd - overlapStart);
        }
    };

    const bool macho = format == ObjectFormat::MachO;
    const std::string image = macho ? "_rx_guest_image" : "rx_guest_image";
    std::map<std::string, bool> symbols;
    for (const auto& fixup : layout.fixups) {
        if (fixup.kind == FixupKind::Symbol)
            symbols[fixup.symbol] = symbols.contains(fixup.symbol) ? (symbols[fixup.symbol] && fixup.weak) : fixup.weak;
    }
    std::ofstream assembly(directory / "Image.s", std::ios::binary | std::ios::trunc);
    if (!assembly) throw std::runtime_error("cannot create Image.s");
    if (macho) assembly << "    .section __DATA,__rx_image\n    .p2align 14\n";
    else assembly << "    .section .data.rx_guest_image,\"aw\",@progbits\n    .balign 16384\n";
    assembly << "    .globl " << image << '\n';
    assembly << (macho ? "    .private_extern " : "    .hidden ") << image << '\n';
    if (!macho) assembly << "    .type " << image << ",@object\n";
    for (const auto& [name, weak] : symbols)
        if (weak) assembly << (macho ? "    .weak_reference " : "    .weak ") << Quoted(name, format) << '\n';
    assembly << image << ":\n";

    std::size_t chunks = 0;
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(ImageChunkBytes));
    const auto data = [&](std::uint64_t begin, std::uint64_t end) {
        if (end < begin) throw std::runtime_error("guest image data range is reversed");
        const auto size = end - begin;
        if (size <= InlineDataBytes) {
            std::vector<std::uint8_t> small(static_cast<std::size_t>(size));
            if (!small.empty()) readImage(begin, small);
            for (std::uint64_t line = 0; line < size; line += 16) {
                assembly << "    .byte ";
                const auto lineEnd = std::min(size, line + 16);
                for (std::uint64_t index = line; index < lineEnd; ++index)
                    assembly << (index == line ? "" : ",") << std::format("{:#04x}", small[static_cast<std::size_t>(index)]);
                assembly << '\n';
            }
            return;
        }
        const auto name = std::format("Image.{:05}.bin", chunks++);
        std::ofstream binary(directory / name, std::ios::binary | std::ios::trunc);
        if (!binary) throw std::runtime_error("cannot create " + name);
        std::uint64_t cursor = begin;
        while (cursor < end) {
            const auto count = static_cast<std::size_t>(std::min(ImageChunkBytes, end - cursor));
            readImage(cursor, std::span(buffer.data(), count));
            binary.write(reinterpret_cast<const char*>(buffer.data()), static_cast<std::streamsize>(count));
            if (!binary) throw std::runtime_error("cannot write " + name);
            cursor += count;
        }
        binary.flush();
        if (!binary) throw std::runtime_error("cannot flush " + name);
        binary.close();
        if (!binary) throw std::runtime_error("cannot close " + name);
        assembly << "    .incbin \"" << name << "\"\n";
    };
    std::uint64_t position = 0;
    const auto copy = [&](std::uint64_t end) {
        if (end < position || end > layout.virtualSize) throw std::runtime_error("guest image copy range is invalid");
        while (position < end) {
            const auto next = std::lower_bound(mergedRanges.begin(), mergedRanges.end(), position,
                [](const auto& range, std::uint64_t value) { return range.second <= value; });
            if (next == mergedRanges.end() || position < next->first) {
                const auto gapEnd = next == mergedRanges.end() ? end : std::min(end, next->first);
                if (gapEnd <= position) throw std::runtime_error("guest image gap iteration did not advance");
                assembly << "    .zero " << std::format("{:#x}", gapEnd - position) << '\n';
                position = gapEnd;
            } else {
                const auto dataEnd = std::min(end, next->second);
                data(position, dataEnd);
                position = dataEnd;
            }
        }
    };
    for (const auto& fixup : layout.fixups) {
        copy(fixup.offset);
        if (fixup.kind == FixupKind::Image) assembly << "    .quad " << image << Signed(fixup.addend) << '\n';
        else assembly << "    .quad " << Quoted(fixup.symbol, format) << Signed(fixup.addend) << '\n';
        position += 8;
    }
    copy(layout.virtualSize);
    if (!macho) assembly << "    .size " << image << ", " << std::format("{:#x}", layout.virtualSize)
                        << "\n    .section .note.GNU-stack,\"\",@progbits\n";
    assembly.flush();
    if (!assembly) throw std::runtime_error("cannot write Image.s");
    assembly.close();
    if (!assembly) throw std::runtime_error("cannot close Image.s");

    const ImageTls tls = layout.tls.value_or(ImageTls{});
    std::ofstream source(directory / "Image.cpp", std::ios::binary | std::ios::trunc);
    if (!source) throw std::runtime_error("cannot create Image.cpp");
    source << "#include \"rx/Runtime.hpp\"\n\n";
    source << "extern \"C\" unsigned char rx_guest_image[];\n\n";
    source << std::format("extern \"C\" const std::uint64_t rx_guest_image_low = {:#x}ull;\n", layout.low);
    source << std::format("extern \"C\" const std::uint64_t rx_guest_image_size = {:#x}ull;\n", layout.virtualSize);
    source << std::format("extern \"C\" const std::uint64_t rx_guest_entry = {:#x}ull;\n", entry);
    source << std::format("extern \"C\" const std::uint64_t rx_guest_tls_address = {:#x}ull;\n", tls.address);
    source << std::format("extern \"C\" const std::uint64_t rx_guest_tls_file_size = {:#x}ull;\n", tls.fileSize);
    source << std::format("extern \"C\" const std::uint64_t rx_guest_tls_memory_size = {:#x}ull;\n", tls.memorySize);
    source << std::format("extern \"C\" const std::uint64_t rx_guest_tls_alignment = {:#x}ull;\n\n", tls.alignment);
    source << std::format("static const bool rx_guest_image_placed = (rx_module_base = reinterpret_cast<std::uint64_t>(rx_guest_image) - {:#x}ull, true);\n", layout.low);
    if (layout.processParameters)
        source << std::format("static const bool rx_guest_process_parameters_registered = (rx::RegisterGuestProcessParameters(rx_module_base + {:#x}ull, {:#x}ull), true);\n",
                              layout.processParameters->first, layout.processParameters->second);
    if (tls.memorySize != 0)
        source << "static const bool rx_guest_tls_registered = (rx::RegisterGuestTls(rx_module_base + rx_guest_tls_address, rx_guest_tls_file_size, rx_guest_tls_memory_size, rx_guest_tls_alignment), true);\n";
    source.flush();
    if (!source) throw std::runtime_error("cannot write Image.cpp");
    source.close();
    if (!source) throw std::runtime_error("cannot close Image.cpp");
}

}
