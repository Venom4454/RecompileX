#include "rx/Runtime.hpp"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#if !defined(_WIN32)
#include <dlfcn.h>
#endif

namespace rx {
namespace {

[[noreturn]] void Stop(GuestContext* context, const char* what, std::uint64_t address, std::uint64_t value) {
    std::fprintf(stderr, "rx: %s at guest 0x%" PRIx64 " (module offset 0x%" PRIx64 ") value 0x%" PRIx64 "\n", what, address, address - ModuleBaseOf(address), value);
    if (context != nullptr) {
        std::fprintf(stderr, "rx: rsp 0x%" PRIx64 " rax 0x%" PRIx64 " rdi 0x%" PRIx64 " rsi 0x%" PRIx64 "\n", context->gpr[Rsp], context->gpr[Rax],
            context->gpr[Rdi], context->gpr[Rsi]);
    }
    std::abort();
}

}

void Unimplemented(GuestContext* context, std::uint64_t address, const char* instruction) {
    std::fprintf(stderr, "rx: no translation for \"%s\"\n", instruction);
    Stop(context, "unimplemented instruction", address, 0);
}

void Trap(GuestContext* context, std::uint64_t address) {
    Stop(context, "trap instruction", address, 0);
}

void DivideError(GuestContext* context, std::uint64_t address) {
    Stop(context, "divide error", address, 0);
}

void UnknownTarget(GuestContext* context, std::uint64_t address, std::uint64_t target) {
#if !defined(_WIN32)
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(target), &info) != 0 && info.dli_fname != nullptr) {
        const auto imageBase = reinterpret_cast<std::uint64_t>(info.dli_fbase);
        const char* imageName = info.dli_fname;
        for (const char* character = info.dli_fname; *character != '\0'; ++character)
            if (*character == '/') imageName = character + 1;
        if (info.dli_saddr != nullptr) {
            const auto symbolAddress = reinterpret_cast<std::uint64_t>(info.dli_saddr);
            const char* direction = target >= symbolAddress ? "+" : "-";
            const auto distance = target >= symbolAddress ? target - symbolAddress : symbolAddress - target;
            std::fprintf(stderr,
                "rx: unresolved transfer target resolves in loaded image %s at image offset 0x%" PRIx64
                ", nearest symbol %s at image offset 0x%" PRIx64 " (target delta %s0x%" PRIx64
                "); image resolution does not establish executable code or a registered bridge\n",
                imageName, target - imageBase, info.dli_sname != nullptr ? info.dli_sname : "(none)", symbolAddress - imageBase, direction, distance);
        } else {
            std::fprintf(stderr,
                "rx: unresolved transfer target resolves in loaded image %s at image offset 0x%" PRIx64
                ", with no nearest dynamic symbol; image resolution does not establish executable code or a registered bridge\n",
                imageName, target - imageBase);
        }
    }
#endif
    Stop(context, "control transfer target has no translated entry or bridge", address, target);
}

}
