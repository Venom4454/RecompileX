#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace rx::player {

struct GuestRegisters {
    static constexpr std::size_t Rax = 0;
    static constexpr std::size_t Rcx = 1;
    static constexpr std::size_t Rdx = 2;
    static constexpr std::size_t Rsp = 4;
    static constexpr std::size_t Rbp = 5;
    static constexpr std::size_t Rsi = 6;
    static constexpr std::size_t Rdi = 7;
    static constexpr std::size_t R8 = 8;
    static constexpr std::size_t R9 = 9;
};

template <typename ReadWord, typename ModuleBaseOf>
std::string DescribeGuestStop(const std::uint64_t* registers, ReadWord&& read, ModuleBaseOf&& moduleBaseOf) {
    constexpr int CallerLimit = 12;
    const auto hex = [](std::uint64_t value) {
        char text[24];
        std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
        return std::string(text);
    };
    const auto offset = [&](std::uint64_t address) {
        const std::uint64_t base = moduleBaseOf(address);
        return base == 0 ? hex(address) : "module offset " + hex(address - base);
    };
    std::string text;
    std::uint64_t word = 0;
    if (!read(registers[GuestRegisters::Rsp], word) || word == 0) return text;
    text += "guest registers at its last library call: returns to " + offset(word);
    text += "\n  rdi " + hex(registers[GuestRegisters::Rdi]) + " rsi " + hex(registers[GuestRegisters::Rsi]) + " rdx " + hex(registers[GuestRegisters::Rdx]) +
        " rcx " + hex(registers[GuestRegisters::Rcx]) + " r8 " + hex(registers[GuestRegisters::R8]) + " r9 " + hex(registers[GuestRegisters::R9]) +
        " rax " + hex(registers[GuestRegisters::Rax]);
    if (read(registers[GuestRegisters::Rdi], word)) text += "\n  value at rdi " + hex(word);
    std::uint64_t frame = registers[GuestRegisters::Rbp];
    std::string callers;
    for (int index = 0; index < CallerLimit; ++index) {
        std::uint64_t next = 0;
        std::uint64_t caller = 0;
        if (frame == 0 || (frame & 7) != 0 || !read(frame, next) || !read(frame + 8, caller) || caller == 0) break;
        callers += (index ? ", " : "") + offset(caller);
        if (next <= frame) break;
        frame = next;
    }
    if (!callers.empty()) text += "\n  frame chain " + callers;
    return text;
}

}
