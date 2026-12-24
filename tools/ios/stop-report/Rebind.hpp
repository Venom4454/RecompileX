#pragma once

#include <stddef.h>
#include <stdint.h>

namespace stop_report {

template <typename T>
T Value(const uint8_t* at) {
    T value;
    __builtin_memcpy(&value, at, sizeof(value));
    return value;
}

inline bool Same(const char* left, const char* right, size_t limit) {
    for (size_t index = 0; index < limit; ++index) {
        if (left[index] != right[index]) return false;
        if (left[index] == 0) return true;
    }
    return true;
}

template <typename Write>
int RebindImport(const uint8_t* header, const char* import, uint64_t replacement, Write&& write) {
    constexpr uint32_t Magic = 0xfeedfacf;
    constexpr uint32_t SegmentCommand = 0x19;
    constexpr uint32_t SymbolCommand = 0x2;
    constexpr uint32_t DynamicSymbolCommand = 0xb;
    constexpr uint32_t PointerSection = 6;
    constexpr uint32_t LazyPointerSection = 7;
    constexpr uint32_t SpecialSymbol = 0xc0000000;
    constexpr size_t HeaderBytes = 32;
    constexpr size_t SegmentBytes = 72;
    constexpr size_t SectionBytes = 80;
    constexpr size_t SymbolBytes = 16;
    if (Value<uint32_t>(header) != Magic) return 0;
    const uint32_t commands = Value<uint32_t>(header + 16);
    const uint8_t* symbols = nullptr;
    const uint8_t* dynamic = nullptr;
    uint64_t slide = 0;
    uint64_t linkedit = 0;
    const uint8_t* command = header + HeaderBytes;
    for (uint32_t index = 0; index < commands; ++index, command += Value<uint32_t>(command + 4)) {
        const uint32_t kind = Value<uint32_t>(command);
        if (kind == SymbolCommand) symbols = command;
        if (kind == DynamicSymbolCommand) dynamic = command;
        if (kind != SegmentCommand) continue;
        const char* name = reinterpret_cast<const char*>(command + 8);
        if (Same(name, "__TEXT", 16)) slide = reinterpret_cast<uint64_t>(header) - Value<uint64_t>(command + 24);
        if (Same(name, "__LINKEDIT", 16)) linkedit = Value<uint64_t>(command + 24) - Value<uint64_t>(command + 40);
    }
    if (symbols == nullptr || dynamic == nullptr || linkedit == 0) return 0;
    const auto* file = reinterpret_cast<const uint8_t*>(slide + linkedit);
    const uint8_t* table = file + Value<uint32_t>(symbols + 8);
    const uint8_t* strings = file + Value<uint32_t>(symbols + 16);
    const uint8_t* indirect = file + Value<uint32_t>(dynamic + 56);
    int changed = 0;
    command = header + HeaderBytes;
    for (uint32_t index = 0; index < commands; ++index, command += Value<uint32_t>(command + 4)) {
        if (Value<uint32_t>(command) != SegmentCommand) continue;
        const uint32_t sections = Value<uint32_t>(command + 64);
        for (uint32_t at = 0; at < sections; ++at) {
            const uint8_t* section = command + SegmentBytes + at * SectionBytes;
            const uint32_t type = Value<uint32_t>(section + 64) & 0xff;
            if (type != PointerSection && type != LazyPointerSection) continue;
            const uint64_t address = Value<uint64_t>(section + 32);
            const uint64_t count = Value<uint64_t>(section + 40) / 8;
            const uint32_t first = Value<uint32_t>(section + 68);
            for (uint64_t slot = 0; slot < count; ++slot) {
                const uint32_t symbol = Value<uint32_t>(indirect + (first + slot) * 4);
                if ((symbol & SpecialSymbol) != 0) continue;
                const auto* name = reinterpret_cast<const char*>(strings + Value<uint32_t>(table + symbol * SymbolBytes));
                if (Same(name, import, 1024) && write(slide + address + slot * 8, replacement)) ++changed;
            }
        }
    }
    return changed;
}

}
