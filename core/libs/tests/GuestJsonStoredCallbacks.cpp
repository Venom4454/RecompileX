#include "rx/Bridge.hpp"
#include "prx/libSceJson2/include/Api.hpp"

#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

using namespace SceJson2;

namespace {

constexpr std::uint64_t FunctionBytes = 16;
constexpr std::size_t GuestBytes = 16384;

std::uint64_t guestBase = 0;
int allocated = 0;
int released = 0;
int notified = 0;
bool refuse = false;

void Require(bool condition, const char* text) {
    if (!condition) throw std::runtime_error(text);
}

void Return(rx::GuestContext* context, std::uint64_t value) {
    context->gpr[rx::Rax] = value;
    context->gpr[rx::Rsp] += 8;
}

void AllocateMember(rx::GuestContext* context) {
    Require(context->gpr[rx::Rdx] == 0x1234, "allocate received another context");
    if (!refuse) ++allocated;
    Return(context, refuse ? 0 : reinterpret_cast<std::uint64_t>(std::malloc(context->gpr[rx::Rsi])));
}

void ReleaseMember(rx::GuestContext* context) {
    Require(context->gpr[rx::Rdx] == 0x1234, "free received another context");
    if (context->gpr[rx::Rsi] != 0) ++released;
    std::free(reinterpret_cast<void*>(context->gpr[rx::Rsi]));
    Return(context, 0);
}

void NotifyMember(rx::GuestContext* context) {
    ++notified;
    Return(context, 0);
}

void AllocatePlain(rx::GuestContext* context) {
    Require(context->gpr[rx::Rsi] == 0x1234, "plain allocate received another context");
    ++allocated;
    Return(context, reinterpret_cast<std::uint64_t>(std::malloc(context->gpr[rx::Rdi])));
}

void ReleasePlain(rx::GuestContext* context) {
    Require(context->gpr[rx::Rsi] == 0x1234, "plain free received another context");
    if (context->gpr[rx::Rdi] != 0) ++released;
    std::free(reinterpret_cast<void*>(context->gpr[rx::Rdi]));
    Return(context, 0);
}

constexpr std::array<rx::GuestFunction, 5> Functions{AllocateMember, ReleaseMember, NotifyMember, AllocatePlain, ReleasePlain};

rx::GuestFunction Lookup(std::uint64_t address) {
    const std::uint64_t index = (address - guestBase) / FunctionBytes;
    return address >= guestBase && index < Functions.size() && (address - guestBase) % FunctionBytes == 0 ? Functions[index] : nullptr;
}

void* Address(std::size_t function) {
    return reinterpret_cast<void*>(guestBase + function * FunctionBytes);
}

void Reset() {
    allocated = released = notified = 0;
    refuse = false;
}

void Member() {
    void* const table[] = {nullptr, nullptr, Address(0), Address(1), Address(2)};
    void* const* object = table;
    std::uint8_t initializer[16] = {};
    InitParameter2 parameter{};
    _ZN3sce4Json14InitParameter2C1Ev(&parameter);
    _ZN3sce4Json14InitParameter212setAllocatorEPNS0_12MemAllocatorEPv(&parameter, &object, reinterpret_cast<void*>(0x1234));
    _ZN3sce4Json11InitializerC1Ev(initializer);
    Reset();
    Require(_ZN3sce4Json11Initializer10initializeEPKNS0_14InitParameter2E(initializer, &parameter) == 0, "initialize with an allocator object failed");
    Require(allocated > 1, "the allocator object was not used");
    Require(_ZN3sce4Json11Initializer9terminateEv(initializer) == 0, "terminate failed");
    Require(released == allocated && notified == 0, "the allocator object did not get its memory back");
    Reset();
    refuse = true;
    Require(_ZN3sce4Json11Initializer10initializeEPKNS0_14InitParameter2E(initializer, &parameter) != 0, "initialize ignored a failed allocation");
}

void Plain() {
    void* const callbacks[] = {Address(3), Address(4), nullptr};
    std::uint8_t initializer[16] = {};
    InitParameter2 parameter{};
    _ZN3sce4Json14InitParameter2C1Ev(&parameter);
    _ZN3sce4Json18InitParameterRtti216setAllocatorRttiEPNS0_14AllocParamRttiEPv(&parameter, const_cast<void**>(callbacks), reinterpret_cast<void*>(0x1234));
    _ZN3sce4Json11InitializerC1Ev(initializer);
    Reset();
    Require(_ZN3sce4Json11Initializer10initializeEPKNS0_14InitParameter2E(initializer, &parameter) == 0, "initialize with allocation functions failed");
    Require(allocated > 1, "the allocation functions were not used");
    Require(_ZN3sce4Json11Initializer9terminateEv(initializer) == 0, "terminate failed");
    Require(released == allocated, "the allocation functions did not get their memory back");
}

}

int main() {
    void* guest = mmap(nullptr, GuestBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (guest == MAP_FAILED) return 2;
    guestBase = reinterpret_cast<std::uint64_t>(guest);
    rx::RegisterGuestModule(Lookup, &guestBase);
    try {
        Member();
        Plain();
    } catch (const std::exception& error) {
        std::printf("failed: %s\n", error.what());
        return 1;
    }
    std::puts("ok stored callbacks");
    return 0;
}
