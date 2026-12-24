#include "../player/GuestStop.hpp"

#include "rx/GuestContext.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

namespace {

using rx::player::GuestRegisters;

static_assert(GuestRegisters::Rax == rx::Rax && GuestRegisters::Rcx == rx::Rcx && GuestRegisters::Rdx == rx::Rdx);
static_assert(GuestRegisters::Rsp == rx::Rsp && GuestRegisters::Rbp == rx::Rbp && GuestRegisters::Rsi == rx::Rsi);
static_assert(GuestRegisters::Rdi == rx::Rdi && GuestRegisters::R8 == rx::R8 && GuestRegisters::R9 == rx::R9);

void Check(bool condition, const char* what) {
    if (condition) return;
    std::fprintf(stderr, "failed: %s\n", what);
    std::exit(1);
}

}

int main() {
    constexpr std::uint64_t Module = 0x7000000000;
    std::map<std::uint64_t, std::uint64_t> memory;
    const auto read = [&](std::uint64_t address, std::uint64_t& value) {
        const auto found = memory.find(address);
        if (found == memory.end()) return false;
        value = found->second;
        return true;
    };
    const auto base = [](std::uint64_t address) { return address >= Module ? Module : std::uint64_t{0}; };
    std::uint64_t registers[16] = {};
    Check(rx::player::DescribeGuestStop(registers, read, base).empty(), "a thread that never entered the guest has nothing to report");

    registers[rx::Rsp] = 0x1000;
    registers[rx::Rbp] = 0x1100;
    registers[rx::Rdi] = 0x2000;
    registers[rx::Rsi] = 0x4000;
    registers[rx::Rcx] = 0x10;
    memory[0x1000] = Module + 0x401234;
    memory[0x2000] = 0x8000000000;
    memory[0x1100] = 0x1200;
    memory[0x1108] = Module + 0x400500;
    memory[0x1200] = 0x1200;
    memory[0x1208] = Module + 0x400100;
    const auto text = rx::player::DescribeGuestStop(registers, read, base);
    Check(text.find("returns to module offset 0x401234") != std::string::npos, "the call's return address");
    Check(text.find("rdi 0x2000 rsi 0x4000 rdx 0x0 rcx 0x10") != std::string::npos, "the call's arguments");
    Check(text.find("value at rdi 0x8000000000") != std::string::npos, "the value an address argument points to");
    Check(text.ends_with("frame chain module offset 0x400500, module offset 0x400100"), "a frame chain that stops when it no longer climbs");

    memory.erase(0x2000);
    registers[rx::Rbp] = 0x1101;
    memory[0x1000] = 0x500;
    const auto partial = rx::player::DescribeGuestStop(registers, read, base);
    Check(partial.find("returns to 0x500") != std::string::npos, "an address outside every module");
    Check(partial.find("value at rdi") == std::string::npos && partial.find("frame chain") == std::string::npos, "unreadable memory is left out");
    for (std::uint64_t index = 0; index < 64; ++index) {
        memory[0x10000 + index * 16] = 0x10000 + (index + 1) * 16;
        memory[0x10008 + index * 16] = Module + index;
    }
    registers[rx::Rbp] = 0x10000;
    const auto deep = rx::player::DescribeGuestStop(registers, read, base);
    Check(deep.ends_with("module offset 0xb"), "a long frame chain is bounded");
    std::puts("ok guest stop report");
    return 0;
}
