#include <dlfcn.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

extern "C" int StopReportRead(std::uintptr_t address, std::uintptr_t size, std::uintptr_t data, std::uintptr_t* copied) {
    const iovec local{reinterpret_cast<void*>(data), size};
    const iovec remote{reinterpret_cast<void*>(address), size};
    const ssize_t result = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    *copied = result < 0 ? 0 : static_cast<std::uintptr_t>(result);
    return result == static_cast<ssize_t>(size) ? 0 : 1;
}

namespace {

constexpr std::uint64_t Module = 0x115000000;
thread_local std::uint64_t registers[17];
std::uint64_t stack[8];
std::uint64_t request = 0x8000000000;
void (*chained)(int) = SIG_DFL;

void FlushOnAbort(int number) {
    chained(number);
}

}

namespace rx {

const std::uint64_t* CurrentContext() {
    return registers;
}

}

extern "C" std::uint64_t GuestModuleBase(std::uint64_t address) asm("_ZN2rx12ModuleBaseOfEy");
extern "C" std::uint64_t GuestModuleBase(std::uint64_t address) {
    return address >= Module ? Module : 0;
}

int main(int count, char** arguments) {
    if (count != 2) return 2;
    int channel[2];
    if (pipe(channel) != 0) return 2;
    const pid_t child = fork();
    if (child == 0) {
        dup2(channel[1], 2);
        close(channel[0]);
        close(channel[1]);
        if (dlopen(arguments[1], RTLD_NOW) == nullptr) _exit(3);
        if (std::getenv("APS5_TRACE_MEMORY") == nullptr) _exit(4);
        chained = std::signal(SIGABRT, FlushOnAbort);
        if (chained == SIG_DFL) _exit(5);
        stack[0] = Module + 0x580c7fd;
        stack[1] = 0x7048000000;
        stack[2] = reinterpret_cast<std::uint64_t>(&stack[4]);
        stack[3] = Module + 0x401234;
        stack[4] = 0;
        stack[5] = Module + 0x40002d;
        registers[4] = reinterpret_cast<std::uint64_t>(stack);
        registers[5] = reinterpret_cast<std::uint64_t>(&stack[2]);
        registers[6] = 0x4000000;
        registers[7] = reinterpret_cast<std::uint64_t>(&request);
        registers[1] = 0x10;
        try {
            throw std::invalid_argument("fixed mapping is outside the guest address space arena");
        } catch (const std::exception& error) {
            std::fprintf(stderr, "player: the game stopped: %s\n", error.what());
        }
        std::abort();
    }
    close(channel[1]);
    std::string text;
    char buffer[4096];
    for (ssize_t size; (size = read(channel[0], buffer, sizeof(buffer))) > 0;) text.append(buffer, static_cast<std::size_t>(size));
    int status = 0;
    waitpid(child, &status, 0);
    std::fputs(text.c_str(), stdout);
    const auto has = [&](const char* part) {
        if (text.find(part) != std::string::npos) return true;
        std::printf("missing: %s\n", part);
        return false;
    };
    bool passed = WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    passed = has("values at rdi 0x8000000000 ") && passed;
    passed = has("rsi 0x4000000  rdi ") && passed;
    passed = has("rcx 0x10  ") && passed;
    passed = has("code addresses on the stack 0x580c7fd 0x401234 0x40002d") && passed;
    passed = has("frame chain 0x401234 0x40002d\n") && passed;
    std::puts(passed ? "ok stop report" : "failed stop report");
    return passed ? 0 : 1;
}
