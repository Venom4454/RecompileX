#include "ElfImage.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace rx {

class ElfFileView {
public:
    explicit ElfFileView(const std::filesystem::path& path) {
#if defined(_WIN32)
        file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open ELF file mapping");
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file_, &length) || length.QuadPart <= 0) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
            throw std::runtime_error("cannot determine a non-empty ELF file size");
        }
        if (static_cast<unsigned long long>(length.QuadPart) > std::numeric_limits<std::size_t>::max()) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
            throw std::runtime_error("ELF file exceeds addressable mapping size");
        }
        size_ = static_cast<std::size_t>(length.QuadPart);
        mapping_ = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping_) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
            throw std::runtime_error("cannot create ELF file mapping");
        }
        data_ = static_cast<const std::uint8_t*>(MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, 0));
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
        if (!data_) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
            throw std::runtime_error("cannot map ELF file");
        }
#else
        const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (descriptor < 0) throw std::runtime_error("cannot open ELF file mapping");
        struct stat status{};
        if (::fstat(descriptor, &status) != 0 || status.st_size <= 0 || static_cast<std::uintmax_t>(status.st_size) > std::numeric_limits<std::size_t>::max()) {
            ::close(descriptor);
            throw std::runtime_error("cannot determine a non-empty ELF file size");
        }
        size_ = static_cast<std::size_t>(status.st_size);
        const auto mapped = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, descriptor, 0);
        const int closeResult = ::close(descriptor);
        if (mapped == MAP_FAILED) throw std::runtime_error("cannot map ELF file");
        if (closeResult != 0) {
            ::munmap(const_cast<void*>(mapped), size_);
            throw std::runtime_error("cannot close ELF mapping source descriptor");
        }
        data_ = static_cast<const std::uint8_t*>(mapped);
#endif
    }

    ~ElfFileView() {
#if defined(_WIN32)
        if (data_) UnmapViewOfFile(data_);
        if (mapping_) CloseHandle(mapping_);
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
#else
        if (data_) ::munmap(const_cast<std::uint8_t*>(data_), size_);
#endif
    }

    const std::uint8_t* Data() const { return data_; }
    std::size_t Size() const { return size_; }

private:
#if defined(_WIN32)
    HANDLE file_ = INVALID_HANDLE_VALUE;
    HANDLE mapping_ = nullptr;
#endif
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

namespace {

constexpr std::uint16_t MachineX8664 = 62;
constexpr std::uint32_t ProgramLoad = 1;
constexpr std::uint32_t ProgramExecute = 1;
constexpr std::uint32_t ProgramEhFrameHeader = 0x6474E550;
constexpr std::uint8_t PointerOmit = 0xFF;
constexpr std::uint32_t SectionSymbols = 2;
constexpr std::uint32_t SectionDynamicSymbols = 11;
constexpr std::uint8_t SymbolFunction = 2;

struct FileHeader {
    unsigned char ident[16];
    std::uint16_t type;
    std::uint16_t machine;
    std::uint32_t version;
    std::uint64_t entry;
    std::uint64_t programHeaderOffset;
    std::uint64_t sectionHeaderOffset;
    std::uint32_t flags;
    std::uint16_t headerSize;
    std::uint16_t programHeaderSize;
    std::uint16_t programHeaderCount;
    std::uint16_t sectionHeaderSize;
    std::uint16_t sectionHeaderCount;
    std::uint16_t sectionNameIndex;
};

struct ProgramHeader {
    std::uint32_t type;
    std::uint32_t flags;
    std::uint64_t offset;
    std::uint64_t address;
    std::uint64_t physicalAddress;
    std::uint64_t fileSize;
    std::uint64_t memorySize;
    std::uint64_t alignment;
};

struct SectionHeader {
    std::uint32_t name;
    std::uint32_t type;
    std::uint64_t flags;
    std::uint64_t address;
    std::uint64_t offset;
    std::uint64_t size;
    std::uint32_t link;
    std::uint32_t info;
    std::uint64_t alignment;
    std::uint64_t entrySize;
};

struct Symbol {
    std::uint32_t name;
    unsigned char info;
    unsigned char other;
    std::uint16_t section;
    std::uint64_t value;
    std::uint64_t size;
};

template <typename T>
T Read(const std::uint8_t* file, std::uint64_t fileSize, std::uint64_t offset) {
    if (offset > fileSize || fileSize - offset < sizeof(T)) throw std::runtime_error("ELF structure lies outside the file");
    T value;
    std::memcpy(&value, file + static_cast<std::size_t>(offset), sizeof(value));
    return value;
}

std::uint64_t AddOffset(std::uint64_t base, std::uint64_t delta) {
    if (delta > UINT64_MAX - base) throw std::runtime_error("ELF file offset overflows");
    return base + delta;
}

std::string ReadString(std::span<const std::uint8_t> file, std::uint64_t offset) {
    if (offset >= file.size()) throw std::runtime_error("ELF string lies outside the file");
    const auto* start = reinterpret_cast<const char*>(file.data() + offset);
    return std::string(start, strnlen(start, file.size() - offset));
}

class UnwindReader {
public:
    UnwindReader(std::span<const std::uint8_t> bytes, std::uint64_t address) : bytes_(bytes), address_(address) {}

    std::uint64_t Address() const { return address_ + position_; }
    bool AtEnd() const { return position_ >= bytes_.size(); }
    void Seek(std::uint64_t address) {
        if (address < address_ || address - address_ > bytes_.size()) throw std::runtime_error("unwind data points outside its segment");
        position_ = address - address_;
    }
    void Skip(std::uint64_t count) {
        if (count > bytes_.size() - position_) throw std::runtime_error("unwind data runs past its segment");
        position_ += count;
    }

    template <typename T>
    T Fixed() {
        if (sizeof(T) > bytes_.size() - position_) throw std::runtime_error("unwind data runs past its segment");
        T value;
        std::memcpy(&value, bytes_.data() + position_, sizeof(value));
        position_ += sizeof(value);
        return value;
    }

    std::uint64_t Unsigned() {
        std::uint64_t value = 0;
        for (unsigned shift = 0;; shift += 7) {
            const auto byte = Fixed<std::uint8_t>();
            if (shift < 64) value |= std::uint64_t{byte & 0x7Fu} << shift;
            if ((byte & 0x80) == 0) return value;
        }
    }

    std::int64_t Signed() {
        std::int64_t value = 0;
        unsigned shift = 0;
        std::uint8_t byte = 0;
        do {
            byte = Fixed<std::uint8_t>();
            if (shift < 64) value |= std::int64_t{byte & 0x7F} << shift;
            shift += 7;
        } while ((byte & 0x80) != 0);
        if (shift < 64 && (byte & 0x40) != 0) value |= -(std::int64_t{1} << shift);
        return value;
    }

    std::string Text() {
        std::string value;
        for (char character = static_cast<char>(Fixed<std::uint8_t>()); character != 0; character = static_cast<char>(Fixed<std::uint8_t>())) value.push_back(character);
        return value;
    }

    std::uint64_t Pointer(std::uint8_t encoding, std::uint64_t dataBase, bool applyBase = true) {
        const std::uint64_t field = Address();
        std::uint64_t value = 0;
        switch (encoding & 0x0F) {
        case 0x00: value = Fixed<std::uint64_t>(); break;
        case 0x01: value = Unsigned(); break;
        case 0x02: value = Fixed<std::uint16_t>(); break;
        case 0x03: value = Fixed<std::uint32_t>(); break;
        case 0x04: value = Fixed<std::uint64_t>(); break;
        case 0x09: value = static_cast<std::uint64_t>(Signed()); break;
        case 0x0A: value = static_cast<std::uint64_t>(static_cast<std::int64_t>(Fixed<std::int16_t>())); break;
        case 0x0B: value = static_cast<std::uint64_t>(static_cast<std::int64_t>(Fixed<std::int32_t>())); break;
        case 0x0C: value = Fixed<std::uint64_t>(); break;
        default: throw std::runtime_error("unsupported unwind pointer encoding");
        }
        if (!applyBase) return value;
        switch (encoding & 0x70) {
        case 0x00: return value;
        case 0x10: return field + value;
        case 0x30: return dataBase + value;
        default: throw std::runtime_error("unsupported unwind pointer base");
        }
    }

private:
    std::span<const std::uint8_t> bytes_;
    std::uint64_t address_ = 0;
    std::uint64_t position_ = 0;
};

std::uint8_t CiePointerEncoding(UnwindReader& reader, std::uint64_t cie) {
    reader.Seek(cie);
    std::uint64_t length = reader.Fixed<std::uint32_t>();
    if (length == 0xFFFFFFFF) reader.Fixed<std::uint64_t>();
    if (reader.Fixed<std::uint32_t>() != 0) throw std::runtime_error("unwind entry does not point to a CIE");
    const auto version = reader.Fixed<std::uint8_t>();
    const auto augmentation = reader.Text();
    if (augmentation.find("eh") != std::string::npos) reader.Fixed<std::uint64_t>();
    reader.Unsigned();
    reader.Signed();
    if (version == 1) reader.Fixed<std::uint8_t>();
    else reader.Unsigned();
    std::uint8_t encoding = 0;
    if (augmentation.empty() || augmentation[0] != 'z') return encoding;
    reader.Unsigned();
    for (std::size_t index = 1; index < augmentation.size(); ++index) {
        switch (augmentation[index]) {
        case 'R': encoding = reader.Fixed<std::uint8_t>(); break;
        case 'L': reader.Fixed<std::uint8_t>(); break;
        case 'P': {
            const auto personality = reader.Fixed<std::uint8_t>();
            reader.Pointer(personality, 0);
            break;
        }
        case 'S':
        case 'B': break;
        default: return encoding;
        }
    }
    return encoding;
}

}

std::vector<ImageSymbol> ElfImage::UnwindFunctions(std::uint64_t header) const {
    const auto headerBytes = Bytes(header, UINT64_MAX);
    UnwindReader table(headerBytes, header);
    if (table.Fixed<std::uint8_t>() != 1) throw std::runtime_error("unsupported unwind table version");
    const auto framePointerEncoding = table.Fixed<std::uint8_t>();
    const auto countEncoding = table.Fixed<std::uint8_t>();
    const auto tableEncoding = table.Fixed<std::uint8_t>();
    if (framePointerEncoding == PointerOmit || countEncoding == PointerOmit || tableEncoding == PointerOmit) return {};
    table.Pointer(framePointerEncoding, header);
    const auto count = table.Pointer(countEncoding, header);

    std::vector<std::pair<std::uint64_t, std::uint8_t>> encodings;
    std::vector<ImageSymbol> functions;
    for (std::uint64_t index = 0; index < count; ++index) {
        table.Pointer(tableEncoding, header);
        const auto entry = table.Pointer(tableEncoding, header);
        UnwindReader entries(Bytes(entry, UINT64_MAX), entry);
        const std::uint64_t length = entries.Fixed<std::uint32_t>();
        if (length == 0xFFFFFFFF) entries.Fixed<std::uint64_t>();
        const std::uint64_t pointerField = entries.Address();
        const std::uint64_t cie = pointerField - entries.Fixed<std::uint32_t>();
        const auto known = std::find_if(encodings.begin(), encodings.end(), [cie](const auto& item) { return item.first == cie; });
        std::uint8_t encoding = 0;
        if (known != encodings.end()) {
            encoding = known->second;
        } else {
            UnwindReader reader(Bytes(cie, UINT64_MAX), cie);
            encoding = CiePointerEncoding(reader, cie);
            encodings.emplace_back(cie, encoding);
        }
        entries.Seek(pointerField + 4);
        const auto start = entries.Pointer(encoding, header);
        const auto size = entries.Pointer(encoding & 0x0F, header, false);
        if (size == 0 || !IsExecutable(start)) continue;
        char name[32];
        std::snprintf(name, sizeof(name), "sub_%llx", static_cast<unsigned long long>(start));
        functions.push_back({name, start, size});
    }
    return functions;
}

ElfImage ElfImage::Load(const std::filesystem::path& path) {
    auto file = std::make_shared<ElfFileView>(path);
    const auto fileBytes = static_cast<std::uint64_t>(file->Size());
    const auto* data = file->Data();
    const auto header = Read<FileHeader>(data, fileBytes, 0);
    if (std::memcmp(header.ident, "\x7f" "ELF", 4) != 0 || header.ident[4] != 2 || header.ident[5] != 1) {
        throw std::runtime_error(path.string() + " is not a 64-bit little-endian ELF file");
    }
    if (header.machine != MachineX8664) throw std::runtime_error(path.string() + " is not x86-64 code");

    ElfImage image;
    image.file_ = std::move(file);
    image.fileBytes_ = fileBytes;
    std::uint64_t low = UINT64_MAX;
    std::uint64_t high = 0;
    std::vector<ProgramHeader> loads;
    std::optional<std::uint64_t> unwindHeader;
    for (std::uint16_t index = 0; index < header.programHeaderCount; ++index) {
        const auto offset = AddOffset(header.programHeaderOffset, std::uint64_t{index} * header.programHeaderSize);
        const auto program = Read<ProgramHeader>(data, fileBytes, offset);
        if (program.type == ProgramEhFrameHeader && program.fileSize != 0) unwindHeader = program.address;
        if (program.type != ProgramLoad || program.memorySize == 0) continue;
        if (program.fileSize > program.memorySize || program.offset > fileBytes || fileBytes - program.offset < program.fileSize) {
            throw std::runtime_error("ELF segment lies outside the file");
        }
        if (program.memorySize > UINT64_MAX - program.address) throw std::runtime_error("ELF segment address range overflows");
        loads.push_back(program);
        low = std::min(low, program.address);
        high = std::max(high, program.address + program.memorySize);
    }
    if (loads.empty()) throw std::runtime_error(path.string() + " has no loadable segments");
    image.base_ = low;
    image.mappedSpanBytes_ = high - low;
    for (const auto& program : loads) {
        image.segments_.push_back({program.address, program.memorySize, (program.flags & ProgramExecute) != 0});
        if ((program.flags & ProgramExecute) != 0) {
            if (program.memorySize > UINT64_MAX - image.executableBytes_) throw std::runtime_error("ELF executable segment byte count overflows");
            image.executableBytes_ += program.memorySize;
        }
        if (program.fileSize != 0) {
            if (program.fileSize > UINT64_MAX - image.mappedBytes_) throw std::runtime_error("ELF file-backed segment byte count overflows");
            image.fileSegments_.push_back({program.address, program.fileSize, program.offset});
            image.mappedBytes_ += program.fileSize;
        }
    }

    std::vector<SectionHeader> sections;
    for (std::uint16_t index = 0; index < header.sectionHeaderCount; ++index) {
        const auto offset = AddOffset(header.sectionHeaderOffset, std::uint64_t{index} * header.sectionHeaderSize);
        sections.push_back(Read<SectionHeader>(data, fileBytes, offset));
    }
    auto symbolTable = std::find_if(sections.begin(), sections.end(), [](const SectionHeader& section) { return section.type == SectionSymbols; });
    if (symbolTable == sections.end()) {
        symbolTable = std::find_if(sections.begin(), sections.end(), [](const SectionHeader& section) { return section.type == SectionDynamicSymbols; });
    }
    if (symbolTable != sections.end() && symbolTable->link < sections.size()) {
        const auto& strings = sections[symbolTable->link];
        if (strings.size > std::numeric_limits<std::size_t>::max() || strings.offset > fileBytes || strings.size > fileBytes - strings.offset)
            throw std::runtime_error("ELF symbol string table lies outside the file");
        const std::span<const std::uint8_t> stringTable(data + static_cast<std::size_t>(strings.offset), static_cast<std::size_t>(strings.size));
        for (std::uint64_t offset = 0; offset + sizeof(Symbol) <= symbolTable->size; offset += sizeof(Symbol)) {
            const auto symbol = Read<Symbol>(data, fileBytes, AddOffset(symbolTable->offset, offset));
            if ((symbol.info & 0xF) != SymbolFunction || symbol.section == 0 || symbol.size == 0) continue;
            if (!image.IsExecutable(symbol.value)) continue;
            image.functions_.push_back({ReadString(stringTable, symbol.name), symbol.value, symbol.size});
        }
    }
    if (image.functions_.empty() && unwindHeader) image.functions_ = image.UnwindFunctions(*unwindHeader);
    std::sort(image.functions_.begin(), image.functions_.end(), [](const ImageSymbol& left, const ImageSymbol& right) { return left.address < right.address; });
    image.functions_.erase(std::unique(image.functions_.begin(), image.functions_.end(),
        [](const ImageSymbol& left, const ImageSymbol& right) { return left.address == right.address; }), image.functions_.end());
    return image;
}

std::span<const std::uint8_t> ElfImage::Bytes(std::uint64_t address, std::uint64_t size) const {
    for (std::size_t reverse = fileSegments_.size(); reverse > 0; --reverse) {
        const auto index = reverse - 1;
        const auto& segment = fileSegments_[index];
        if (address < segment.address || address - segment.address >= segment.size) continue;
        const auto delta = address - segment.address;
        auto available = segment.size - delta;
        for (std::size_t later = index + 1; later < fileSegments_.size(); ++later) {
            const auto laterAddress = fileSegments_[later].address;
            if (laterAddress > address && laterAddress - address < available) available = laterAddress - address;
        }
        const auto offset = segment.offset + delta;
        const auto count = static_cast<std::size_t>(std::min(size, available));
        return {file_->Data() + static_cast<std::size_t>(offset), count};
    }
    return {};
}

bool ElfImage::IsExecutable(std::uint64_t address) const {
    return std::any_of(segments_.begin(), segments_.end(), [address](const ImageSegment& segment) {
        return segment.executable && address >= segment.address && address - segment.address < segment.size;
    });
}

std::optional<ImageSymbol> ElfImage::FunctionNamed(const std::string& name) const {
    const auto found = std::find_if(functions_.begin(), functions_.end(), [&name](const ImageSymbol& symbol) { return symbol.name == name; });
    if (found == functions_.end()) return std::nullopt;
    return *found;
}

}
