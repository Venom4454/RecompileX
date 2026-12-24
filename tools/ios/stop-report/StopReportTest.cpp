#include <dlfcn.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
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

constexpr std::uint64_t ImageLow = 0x400000;
constexpr std::size_t ImageBytes = 0x580d000;
std::uint64_t Module = 0;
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

extern "C" const std::uint64_t rx_guest_image_low = ImageLow;
extern "C" const std::uint64_t rx_guest_image_size = ImageBytes;

extern "C" std::uint64_t GuestModuleBase(std::uint64_t address) asm("_ZN2rx12ModuleBaseOfEy");
extern "C" std::uint64_t GuestModuleBase(std::uint64_t address) {
    return address >= Module && address < Module + ImageLow + ImageBytes ? Module : 0;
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
        static unsigned char image[ImageBytes];
        Module = reinterpret_cast<std::uint64_t>(image) - ImageLow;
        const auto put = [&](std::size_t at, std::initializer_list<unsigned char> bytes) { std::copy(bytes.begin(), bytes.end(), image + at); };
        put(0x1001, {0x48, 0xb8, 0, 0, 0, 0, 0xec, 0, 0, 0});
        put(0xfffb, {0x49, 0xbc, 0, 0, 0, 0, 0xfc, 0, 0, 0});
        put(0x20003, {0xbf, 0x3b, 0, 0, 0, 0x48, 0xc1, 0xe7, 0x22});
        put(0x30000, {0, 0, 0, 0, 0xec, 0, 0, 0});
        put(0x40001, {0x48, 0xb8, 1, 0, 0, 0, 0xec, 0, 0, 0});
        put(0x40101, {0x48, 0xb8, 0, 0, 0, 0, 0x14, 0xff, 0xff, 0xff});
        put(ImageBytes - 8, {0, 0, 0, 0, 0xfc, 0, 0, 0});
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
    passed = has("scanned the game image from 0x400000 to 0x5c0d000 of 0x5c0d000\n") && passed;
    passed = has("stop-report: address in code 0xec00000000 count 0x1 at 0x401001\n") && passed;
    passed = has("stop-report: address in code 0xfc00000000 count 0x1 at 0x40fffb\n") && passed;
    passed = has("stop-report: address in code 0xffffff1400000000 count 0x1 at 0x440101\n") && passed;
    passed = has("stop-report: address in code values 0x3 not listed 0x0\n") && passed;
    passed = has("stop-report: shifted address in code 0xec00000000 count 0x1 at 0x420003\n") && passed;
    passed = has("stop-report: address in data 0xec00000000 count 0x1 at 0x430000\n") && passed;
    passed = has("stop-report: address in data 0xfc00000000 count 0x1 at 0x5c0cff8\n") && passed;
    std::puts(passed ? "ok stop report" : "failed stop report");
    return passed ? 0 : 1;
}
