#include "LinkInputs.hpp"
#include <algorithm>
#if defined(__APPLE__)
#include <dlfcn.h>
#endif
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace RxIpa {

namespace {

using Bytes = std::span<const std::uint8_t>;

constexpr std::uint32_t MachMagic = 0xfeedfacfu;
constexpr std::uint32_t CpuArm64 = 0x0100000cu;
constexpr std::uint32_t FileObject = 1;
constexpr std::uint32_t FileDylib = 6;
constexpr std::uint32_t CommandSymtab = 0x2;
constexpr std::uint32_t CommandLoadDylib = 0xc;
constexpr std::uint32_t CommandLazyLoadDylib = 0x20;
constexpr std::uint32_t CommandLoadWeakDylib = 0x80000018u;
constexpr std::uint32_t CommandLoadUpwardDylib = 0x80000023u;
constexpr std::uint32_t CommandIdDylib = 0xd;
constexpr std::uint32_t CommandSubFramework = 0x12;
constexpr std::uint32_t CommandSubClient = 0x14;
constexpr std::uint32_t CommandDyldInfo = 0x22;
constexpr std::uint32_t CommandBuildVersion = 0x32;
constexpr std::uint32_t CommandReexportDylib = 0x8000001fu;
constexpr std::uint32_t CommandDyldInfoOnly = 0x80000022u;
constexpr std::uint32_t CommandExportsTrie = 0x80000033u;
constexpr std::uint32_t PlatformIos = 2;
constexpr std::size_t MachHeaderBytes = 32;
constexpr std::size_t SymbolEntryBytes = 16;
constexpr std::size_t ProgramHeaderBytes = 56;
constexpr std::size_t MaximumSymbolBytes = 65535;
constexpr std::uint64_t ExportReexport = 0x08;
constexpr std::uint64_t ExportStubAndResolver = 0x10;
constexpr std::uint64_t ExportKindMask = 0x03;
constexpr std::uint64_t ExportKnownFlags = 0x1f;

std::uint16_t Get16(Bytes bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 2) throw std::runtime_error("truncated Mach-O or ELF field");
    return static_cast<std::uint16_t>(bytes[offset] | bytes[offset + 1] << 8);
}

std::uint32_t Get32(Bytes bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4) throw std::runtime_error("truncated Mach-O or ELF field");
    return std::uint32_t(bytes[offset]) | std::uint32_t(bytes[offset + 1]) << 8 |
           std::uint32_t(bytes[offset + 2]) << 16 | std::uint32_t(bytes[offset + 3]) << 24;
}

std::uint64_t Get64(Bytes bytes, std::size_t offset) {
    return std::uint64_t(Get32(bytes, offset)) | std::uint64_t(Get32(bytes, offset + 4)) << 32;
}

void Put32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) output.push_back(static_cast<std::uint8_t>(value >> shift));
}

std::uint32_t Narrow32(std::uint64_t value, const std::string& what) {
    if (value > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error(what + " is too large");
    return static_cast<std::uint32_t>(value);
}

std::size_t NarrowSize(std::uint64_t value, const std::string& what) {
    if (value > std::numeric_limits<std::size_t>::max()) throw std::runtime_error(what + " is too large");
    return static_cast<std::size_t>(value);
}

std::uint64_t Uleb(Bytes bytes, std::size_t& offset, const std::string& label) {
    std::uint64_t value = 0;
    for (unsigned shift = 0;; shift += 7) {
        if (offset >= bytes.size() || shift > 63) throw std::runtime_error(label + " has an invalid export trie number");
        const auto byte = bytes[offset++];
        value |= std::uint64_t(byte & 0x7fu) << shift;
        if (!(byte & 0x80u)) return value;
    }
}

std::string CString(Bytes bytes, std::size_t begin, std::size_t end, const std::string& what) {
    if (begin > end || end > bytes.size()) throw std::runtime_error(what + " is out of range");
    const auto first = bytes.begin() + static_cast<std::ptrdiff_t>(begin);
    const auto last = bytes.begin() + static_cast<std::ptrdiff_t>(end);
    const auto terminator = std::find(first, last, std::uint8_t{0});
    if (terminator == last) throw std::runtime_error(what + " is unterminated");
    return std::string(reinterpret_cast<const char*>(bytes.data() + begin), static_cast<std::size_t>(terminator - first));
}

struct Command {
    std::uint32_t type = 0;
    std::size_t offset = 0;
    std::size_t size = 0;
};

std::vector<Command> Commands(Bytes image, std::uint32_t fileType, const std::string& label) {
    if (image.size() < MachHeaderBytes || Get32(image, 0) != MachMagic || Get32(image, 4) != CpuArm64 || (Get32(image, 8) & 0x00ffffffu) != 0)
        throw std::runtime_error(label + " is not a thin ARM64 Mach-O image");
    if (Get32(image, 12) != fileType)
        throw std::runtime_error(label + (fileType == FileDylib ? " is not an MH_DYLIB image" : " is not an MH_OBJECT file"));
    const auto count = Get32(image, 16);
    const std::size_t total = Get32(image, 20);
    if (total > image.size() - MachHeaderBytes) throw std::runtime_error(label + " load commands exceed the file");
    const auto end = MachHeaderBytes + total;
    std::vector<Command> commands;
    std::size_t offset = MachHeaderBytes;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (end - offset < 8) throw std::runtime_error(label + " has a truncated load command");
        const auto type = Get32(image, offset);
        const std::size_t size = Get32(image, offset + 4);
        if (size < 8 || size % 8 || size > end - offset) throw std::runtime_error(label + " has an invalid load command size");
        commands.push_back({type, offset, size});
        offset += size;
    }
    if (offset != end) throw std::runtime_error(label + " load command count and size disagree");
    return commands;
}

std::string CommandString(Bytes image, const Command& command, const std::string& label) {
    if (command.size < 12) throw std::runtime_error(label + " has a truncated name command");
    const std::size_t offset = Get32(image, command.offset + 8);
    if (offset < 12 || offset >= command.size) throw std::runtime_error(label + " has an invalid Mach-O string offset");
    return CString(image, command.offset + offset, command.offset + command.size, label + " name");
}

void CheckTerminal(Bytes terminal, const std::string& label) {
    std::size_t cursor = 0;
    const auto flags = Uleb(terminal, cursor, label);
    if (flags & ~ExportKnownFlags || (flags & ExportKindMask) == ExportKindMask)
        throw std::runtime_error(label + " has unsupported export flags");
    if (flags & ExportReexport) {
        Uleb(terminal, cursor, label);
        cursor += CString(terminal, cursor, terminal.size(), label + " re-exported name").size() + 1;
    } else {
        Uleb(terminal, cursor, label);
        if (flags & ExportStubAndResolver) Uleb(terminal, cursor, label);
    }
    if (cursor != terminal.size()) throw std::runtime_error(label + " has unexpected export trie terminal data");
}

std::vector<std::string> WalkTrie(Bytes trie, const std::string& label) {
    std::vector<std::string> names;
    if (trie.empty()) return names;
    std::vector<std::pair<std::size_t, std::string>> pending{{0, {}}};
    std::vector<bool> visited(trie.size(), false);
    while (!pending.empty()) {
        auto [node, prefix] = std::move(pending.back());
        pending.pop_back();
        if (node >= trie.size()) throw std::runtime_error(label + " export trie node is out of range");
        if (visited[node]) throw std::runtime_error(label + " export trie revisits a node");
        visited[node] = true;
        auto cursor = node;
        const auto terminal = Uleb(trie, cursor, label);
        if (terminal > trie.size() - cursor) throw std::runtime_error(label + " export trie terminal data is out of range");
        if (terminal) {
            if (prefix.empty()) throw std::runtime_error(label + " exports an unnamed symbol");
            const auto length = static_cast<std::size_t>(terminal);
            CheckTerminal(trie.subspan(cursor, length), label);
            cursor += length;
            names.push_back(prefix);
        }
        if (cursor >= trie.size()) throw std::runtime_error(label + " export trie children are out of range");
        const auto children = trie[cursor++];
        for (unsigned child = 0; child < children; ++child) {
            const auto start = cursor;
            while (cursor < trie.size() && trie[cursor]) ++cursor;
            if (cursor >= trie.size()) throw std::runtime_error(label + " has an unterminated export trie edge");
            if (cursor == start) throw std::runtime_error(label + " has an empty export trie edge");
            if (cursor - start > MaximumSymbolBytes - prefix.size()) throw std::runtime_error(label + " exports a symbol name that is too long");
            std::string name = prefix;
            name.append(reinterpret_cast<const char*>(trie.data() + start), cursor - start);
            ++cursor;
            const auto childOffset = Uleb(trie, cursor, label);
            if (childOffset >= trie.size()) throw std::runtime_error(label + " export trie child is out of range");
            pending.emplace_back(static_cast<std::size_t>(childOffset), std::move(name));
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

void CheckCancelled(const StreamLimits& limits) {
    if (limits.cancelled && limits.cancelled->load(std::memory_order_relaxed)) throw std::runtime_error("link input preparation cancelled");
}

std::vector<std::uint8_t> ReadWhole(const std::filesystem::path& path, const StreamLimits& limits) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error) throw std::runtime_error("cannot open input " + path.filename().string() + ": " + error.message());
    if (!std::filesystem::is_regular_file(status))
        throw std::runtime_error("input must be a regular file, not a symlink or special file: " + path.filename().string());
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > limits.entryBytes) throw std::runtime_error("input is too large: " + path.filename().string());
    std::vector<std::uint8_t> bytes(NarrowSize(size, "input"));
    std::ifstream file(path, std::ios::binary);
    if (!file || (size && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))))
        throw std::runtime_error("cannot read " + path.filename().string());
    return bytes;
}

void WriteNew(const std::filesystem::path& path, Bytes bytes) {
    std::error_code error;
    if (std::filesystem::exists(std::filesystem::symlink_status(path, error)))
        throw std::runtime_error("refusing to overwrite " + path.filename().string());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) throw std::runtime_error("cannot create " + path.filename().string());
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.flush();
    if (!file) throw std::runtime_error("cannot write " + path.filename().string());
}

bool Unexpected(std::string_view name) {
    return name.starts_with("__ZN2rx") || name.ends_with("_nid_no_patch") || name.ends_with("_nid_postfix");
}

}

LinkLibrary ReadLinkLibrary(std::span<const std::uint8_t> image, const std::string& file) {
    const auto label = "library " + file;
    const auto commands = Commands(image, FileDylib, label);
    LinkLibrary library;
    library.file = file;
    std::vector<std::uint8_t> kept;
    std::uint32_t keptCount = 0;
    bool identity = false;
    bool platform = false;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> trieRange;
    const auto keep = [&](const Command& command) {
        kept.insert(kept.end(), image.begin() + static_cast<std::ptrdiff_t>(command.offset),
                    image.begin() + static_cast<std::ptrdiff_t>(command.offset + command.size));
        ++keptCount;
    };
    const auto setTrie = [&](std::uint32_t offset, std::uint32_t size) {
        if (trieRange) throw std::runtime_error(label + " has more than one export trie");
        trieRange.emplace(offset, size);
    };
    for (const auto& command : commands) {
        switch (command.type) {
        case CommandIdDylib:
            if (identity) throw std::runtime_error(label + " has more than one install name");
            identity = true;
            library.installName = CommandString(image, command, label);
            keep(command);
            break;
        case CommandBuildVersion:
            if (platform || command.size < 24) throw std::runtime_error(label + " has an invalid build version");
            if (Get32(image, command.offset + 8) != PlatformIos) throw std::runtime_error(label + " is not built for iPhoneOS");
            platform = true;
            keep(command);
            break;
        case CommandLoadDylib:
        case CommandLazyLoadDylib:
        case CommandLoadWeakDylib:
        case CommandLoadUpwardDylib:
            CommandString(image, command, label);
            keep(command);
            break;
        case CommandSubFramework:
        case CommandSubClient:
            keep(command);
            break;
        case CommandReexportDylib:
            throw std::runtime_error(label + " re-exports another library, which link stubs do not support");
        case CommandExportsTrie:
            if (command.size < 16) throw std::runtime_error(label + " has an invalid export trie command");
            setTrie(Get32(image, command.offset + 8), Get32(image, command.offset + 12));
            break;
        case CommandDyldInfo:
        case CommandDyldInfoOnly:
            if (command.size < 48) throw std::runtime_error(label + " has an invalid dyld info command");
            if (Get32(image, command.offset + 44)) setTrie(Get32(image, command.offset + 40), Get32(image, command.offset + 44));
            break;
        default:
            break;
        }
    }
    if (!identity || library.installName.empty()) throw std::runtime_error(label + " has no install name");
    if (!platform) throw std::runtime_error(label + " lacks an iPhoneOS build version");
    Bytes trie;
    if (trieRange) {
        const auto [offset, size] = *trieRange;
        if (offset > image.size() || image.size() - offset < size) throw std::runtime_error(label + " export trie exceeds the file");
        trie = image.subspan(offset, size);
    }
    library.exports = WalkTrie(trie, label);
    const auto commandBytes = kept.size() + 16;
    const auto trieOffset = (MachHeaderBytes + commandBytes + 7) & ~std::size_t{7};
    auto& stub = library.stub;
    stub.reserve(trieOffset + trie.size());
    Put32(stub, MachMagic);
    Put32(stub, CpuArm64);
    Put32(stub, Get32(image, 8));
    Put32(stub, FileDylib);
    Put32(stub, keptCount + 1);
    Put32(stub, Narrow32(commandBytes, label + " load commands"));
    Put32(stub, Get32(image, 24));
    Put32(stub, 0);
    stub.insert(stub.end(), kept.begin(), kept.end());
    Put32(stub, CommandExportsTrie);
    Put32(stub, 16);
    Put32(stub, Narrow32(trieOffset, label + " stub"));
    Put32(stub, Narrow32(trie.size(), label + " export trie"));
    stub.resize(trieOffset, 0);
    stub.insert(stub.end(), trie.begin(), trie.end());
    return library;
}

ObjectSymbols ReadObjectSymbols(std::span<const std::uint8_t> object, const std::string& label) {
    const auto commands = Commands(object, FileObject, label);
    ObjectSymbols symbols;
    bool seen = false;
    for (const auto& command : commands) {
        if (command.type != CommandSymtab) continue;
        if (seen || command.size < 24) throw std::runtime_error(label + " has an invalid symbol table command");
        seen = true;
        const std::size_t symbolOffset = Get32(object, command.offset + 8);
        const std::size_t count = Get32(object, command.offset + 12);
        const std::size_t stringOffset = Get32(object, command.offset + 16);
        const std::size_t stringSize = Get32(object, command.offset + 20);
        if (symbolOffset > object.size() || count > (object.size() - symbolOffset) / SymbolEntryBytes)
            throw std::runtime_error(label + " symbol table exceeds the file");
        if (stringOffset > object.size() || stringSize > object.size() - stringOffset)
            throw std::runtime_error(label + " string table exceeds the file");
        const auto strings = object.subspan(stringOffset, stringSize);
        for (std::size_t index = 0; index < count; ++index) {
            const auto entry = symbolOffset + index * SymbolEntryBytes;
            const auto type = object[entry + 4];
            if (type & 0xe0u || !(type & 0x01u)) continue;
            const std::size_t nameOffset = Get32(object, entry);
            if (nameOffset >= stringSize) throw std::runtime_error(label + " has a symbol name outside its string table");
            auto name = CString(strings, nameOffset, strings.size(), label + " symbol name");
            if (name.empty()) throw std::runtime_error(label + " has an unnamed external symbol");
            const auto kind = type & 0x0eu;
            const auto value = Get64(object, entry + 8);
            if ((kind == 0 && value == 0) || kind == 0x0cu) symbols.undefined.push_back(std::move(name));
            else symbols.defined.push_back(std::move(name));
        }
    }
    for (auto* list : {&symbols.defined, &symbols.undefined}) {
        std::sort(list->begin(), list->end());
        list->erase(std::unique(list->begin(), list->end()), list->end());
    }
    return symbols;
}

std::vector<std::string> ReadNeededLibraries(std::span<const std::uint8_t> elf) {
    if (elf.size() < 64 || elf[0] != 0x7f || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F' || elf[4] != 2 || elf[5] != 1)
        throw std::runtime_error("application is not a 64-bit little-endian ELF file");
    const auto programOffset = Get64(elf, 0x20);
    const std::size_t entrySize = Get16(elf, 0x36);
    const std::size_t count = Get16(elf, 0x38);
    if (count && entrySize != ProgramHeaderBytes) throw std::runtime_error("application has an unsupported program header size");
    if (programOffset > elf.size() || count > (elf.size() - programOffset) / ProgramHeaderBytes)
        throw std::runtime_error("application program headers exceed the file");
    struct Segment {
        std::uint64_t offset = 0;
        std::uint64_t address = 0;
        std::uint64_t size = 0;
    };
    std::vector<Segment> loads;
    std::optional<Segment> dynamic;
    for (std::size_t index = 0; index < count; ++index) {
        const auto header = static_cast<std::size_t>(programOffset) + index * ProgramHeaderBytes;
        const auto type = Get32(elf, header);
        if (type != 1 && type != 2) continue;
        const Segment segment{Get64(elf, header + 8), Get64(elf, header + 16), Get64(elf, header + 32)};
        if (segment.offset > elf.size() || segment.size > elf.size() - segment.offset)
            throw std::runtime_error("application segment exceeds the file");
        if (type == 1) loads.push_back(segment);
        else if (dynamic) throw std::runtime_error("application has more than one dynamic segment");
        else dynamic = segment;
    }
    if (!dynamic) return {};
    std::vector<std::uint64_t> needed;
    std::optional<std::uint64_t> table;
    std::uint64_t tableSize = 0;
    for (std::uint64_t position = 0; dynamic->size - position >= 16; position += 16) {
        const auto entry = static_cast<std::size_t>(dynamic->offset + position);
        const auto tag = Get64(elf, entry);
        const auto value = Get64(elf, entry + 8);
        if (tag == 0) break;
        if (tag == 1) needed.push_back(value);
        else if (tag == 5) table = value;
        else if (tag == 10) tableSize = value;
    }
    if (needed.empty()) return {};
    if (!table || !tableSize) throw std::runtime_error("application needs libraries but has no dynamic string table");
    std::optional<std::uint64_t> tableOffset;
    for (const auto& load : loads)
        if (*table >= load.address && *table - load.address < load.size && load.size - (*table - load.address) >= tableSize)
            tableOffset = load.offset + (*table - load.address);
    if (!tableOffset) throw std::runtime_error("application dynamic string table is outside its loaded segments");
    const auto strings = elf.subspan(static_cast<std::size_t>(*tableOffset), static_cast<std::size_t>(tableSize));
    std::vector<std::string> names;
    for (const auto value : needed) {
        if (value >= tableSize) throw std::runtime_error("application needed library name is out of range");
        auto name = CString(strings, static_cast<std::size_t>(value), strings.size(), "application needed library name");
        if (name.empty()) throw std::runtime_error("application needs a library with an empty name");
        names.push_back(std::move(name));
    }
    return names;
}

std::vector<std::string> NeededSymbols(const std::vector<ObjectSymbols>& objects) {
    std::set<std::string> defined;
    std::set<std::string> undefined;
    for (const auto& object : objects) {
        defined.insert(object.defined.begin(), object.defined.end());
        undefined.insert(object.undefined.begin(), object.undefined.end());
    }
    std::vector<std::string> needed;
    std::set_difference(undefined.begin(), undefined.end(), defined.begin(), defined.end(), std::back_inserter(needed));
    return needed;
}

SystemLookup DeviceSystemLookup() {
#if defined(__APPLE__)
    void* system = dlopen("/usr/lib/libSystem.B.dylib", RTLD_LAZY | RTLD_NOLOAD);
    if (system == nullptr) return {};
    return [system](const std::string& symbol) {
        if (symbol == "dyld_stub_binder") return true;
        if (!symbol.starts_with('_')) return false;
        return dlsym(system, symbol.c_str() + 1) != nullptr;
    };
#else
    return {};
#endif
}

LinkPlan PlanLink(const std::vector<std::string>& needed, const std::vector<std::string>& neededLibraries,
                  const std::vector<LinkLibrary>& libraries, const LinkLibrary& runtime, const SystemLookup& system) {
    std::map<std::string, const LinkLibrary*> byFile;
    for (const auto& library : libraries)
        if (!byFile.emplace(library.file, &library).second) throw std::runtime_error("duplicate library " + library.file);
    std::vector<const LinkLibrary*> order;
    std::set<std::string> ordered;
    for (const auto& name : neededLibraries) {
        const auto found = byFile.find(name);
        if (found != byFile.end() && ordered.insert(name).second) order.push_back(found->second);
    }
    for (const auto& [file, library] : byFile)
        if (file.ends_with(".prx") && !ordered.contains(file)) order.push_back(library);
    const auto exports = [](const LinkLibrary& library, const std::string& symbol) {
        return std::binary_search(library.exports.begin(), library.exports.end(), symbol);
    };
    std::vector<std::string> left;
    for (const auto& symbol : needed)
        if (!exports(runtime, symbol)) left.push_back(symbol);
    std::sort(left.begin(), left.end());
    left.erase(std::unique(left.begin(), left.end()), left.end());
    LinkPlan plan;
    for (const auto* library : order) {
        if (left.empty()) break;
        const auto remaining = std::partition(left.begin(), left.end(), [&](const std::string& symbol) { return !exports(*library, symbol); });
        if (remaining == left.end()) continue;
        plan.libraries.push_back(library->file);
        left.erase(remaining, left.end());
    }
    std::sort(left.begin(), left.end());
    std::vector<std::string> unexpected;
    for (const auto& symbol : left)
        if (Unexpected(symbol) && unexpected.size() < 10) unexpected.push_back(symbol);
    if (!unexpected.empty()) {
        std::string message = "no library exports ";
        for (std::size_t index = 0; index < unexpected.size(); ++index) message += (index ? ", " : "") + unexpected[index];
        throw std::runtime_error(message);
    }
    if (system) {
        for (auto& symbol : left) (system(symbol) ? plan.system : plan.missing).push_back(std::move(symbol));
    } else {
        plan.system = std::move(left);
    }
    if (!plan.missing.empty() && !exports(runtime, MissingImportHandler)) {
        const auto provider = std::find_if(order.begin(), order.end(), [&](const LinkLibrary* library) { return exports(*library, MissingImportHandler); });
        if (provider == order.end()) throw std::runtime_error(std::string("no library exports ") + MissingImportHandler);
        if (std::find(plan.libraries.begin(), plan.libraries.end(), (*provider)->file) == plan.libraries.end())
            plan.libraries.push_back((*provider)->file);
    }
    return plan;
}

std::string MissingImportsSource(const std::vector<std::string>& symbols) {
    const auto quoted = [](const std::string& symbol) {
        std::string text = "\"";
        for (const auto character : symbol) {
            const auto byte = static_cast<unsigned char>(character);
            if (byte < 0x20 || byte == 0x7f) throw std::runtime_error("missing import has an unsupported character");
            if (character == '"' || character == '\\') text += '\\';
            text += character;
        }
        return text + '"';
    };
    std::string text = ".section __TEXT,__text,regular,pure_instructions\n";
    for (std::size_t index = 0; index < symbols.size(); ++index) {
        const auto name = quoted(symbols[index]);
        const auto label = "Lrx_missing_" + std::to_string(index);
        text += ".p2align 2\n.globl " + name + "\n" + name + ":\n";
        text += "    adrp x0, " + label + "@PAGE\n    add x0, x0, " + label + "@PAGEOFF\n";
        text += std::string("    b ") + MissingImportHandler + "\n";
    }
    text += ".section __TEXT,__cstring,cstring_literals\n";
    for (std::size_t index = 0; index < symbols.size(); ++index) {
        const auto& symbol = symbols[index];
        text += "Lrx_missing_" + std::to_string(index) + ":\n    .asciz " + quoted(symbol.starts_with('_') ? symbol.substr(1) : symbol) + "\n";
    }
    return text;
}

std::string SystemStub(const std::vector<std::string>& symbols) {
    std::string text = "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\n"
                       "current-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n    symbols: [ 'dyld_stub_binder'";
    for (const auto& symbol : symbols) {
        if (symbol == "dyld_stub_binder") continue;
        text += ", '";
        for (const auto character : symbol) {
            const auto byte = static_cast<unsigned char>(character);
            if (byte < 0x20 || byte == 0x7f) throw std::runtime_error("system symbol has an unsupported character");
            text += character;
            if (character == '\'') text += '\'';
        }
        text += '\'';
    }
    text += " ]\n...\n";
    return text;
}

LinkInputs WriteLinkInputs(const std::filesystem::path& baseIpa, const std::string& executableName,
                           const std::vector<std::filesystem::path>& objects, const std::filesystem::path& application,
                           const std::filesystem::path& outputDirectory, const StreamLimits& limits,
                           const SystemLookup& system) {
    if (objects.empty()) throw std::runtime_error("no object files to link");
    std::error_code existsError;
    if (std::filesystem::exists(std::filesystem::symlink_status(outputDirectory, existsError)))
        throw std::runtime_error("refusing to overwrite an existing output: " + outputDirectory.filename().string());
    LinkInputs result;
    std::vector<ObjectSymbols> symbols;
    for (const auto& path : objects) {
        CheckCancelled(limits);
        symbols.push_back(ReadObjectSymbols(ReadWhole(path, limits), path.filename().string()));
    }
    const auto needed = NeededSymbols(symbols);
    const auto order = ReadNeededLibraries(ReadWhole(application, limits));
    std::vector<LinkLibrary> libraries;
    std::optional<LinkLibrary> runtime;
    ReadBaseFrameworks(baseIpa, executableName,
        [](const std::string& name) { return name.ends_with(".prx") || name == RuntimeLibraryName; },
        [&](const std::string& name, std::span<const std::uint8_t> bytes) {
            auto library = ReadLinkLibrary(bytes, name);
            if (name == RuntimeLibraryName) runtime = std::move(library);
            else libraries.push_back(std::move(library));
        },
        GameArtifactStreamLimits(limits));
    if (!runtime) throw std::runtime_error(std::string("base IPA lacks Frameworks/") + RuntimeLibraryName);
    result.plan = PlanLink(needed, order, libraries, *runtime, system);
    result.objects = Narrow32(objects.size(), "object count");
    result.neededSymbols = Narrow32(needed.size(), "needed symbol count");
    result.librariesRead = Narrow32(libraries.size() + 1, "library count");
    std::error_code createError;
    if (!std::filesystem::create_directory(outputDirectory, createError))
        throw std::runtime_error(createError ? "cannot create " + outputDirectory.filename().string() + ": " + createError.message()
                                             : "refusing to overwrite an existing output: " + outputDirectory.filename().string());
    try {
        std::filesystem::permissions(outputDirectory, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
        const auto write = [&](const std::string& name, Bytes bytes) {
            CheckCancelled(limits);
            WriteNew(outputDirectory / name, bytes);
            result.files.push_back(name);
            result.stubBytes += bytes.size();
        };
        for (const auto& name : result.plan.libraries) {
            const auto library = std::find_if(libraries.begin(), libraries.end(), [&](const LinkLibrary& item) { return item.file == name; });
            write(name, library->stub);
        }
        write(RuntimeLibraryName, runtime->stub);
        const auto systemStub = SystemStub(result.plan.system);
        write(SystemStubName, Bytes(reinterpret_cast<const std::uint8_t*>(systemStub.data()), systemStub.size()));
        if (!result.plan.missing.empty()) {
            const auto source = MissingImportsSource(result.plan.missing);
            WriteNew(outputDirectory / MissingImportsSourceName, Bytes(reinterpret_cast<const std::uint8_t*>(source.data()), source.size()));
            result.missingSource = MissingImportsSourceName;
        }
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove_all(outputDirectory, ignored);
        throw;
    }
    return result;
}

}
