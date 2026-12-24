#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern "C" int StopReportRead(std::uintptr_t address, std::uintptr_t size, std::uintptr_t data, std::uintptr_t* copied) {
    const iovec local{reinterpret_cast<void*>(data), size};
    const iovec remote{reinterpret_cast<void*>(address), size};
    const ssize_t result = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    *copied = result < 0 ? 0 : static_cast<std::uintptr_t>(result);
    return result == static_cast<ssize_t>(size) ? 0 : 1;
}

namespace {

constexpr std::uint64_t Module = 0x115000000;
constexpr std::uint64_t Unmapped = 0x7123456000;
constexpr std::uint64_t ImageLow = 0x400000;
constexpr std::uint64_t ImageBytes = 0x50000;
constexpr std::uint64_t Suspect = 0x2000000000;
constexpr std::uint64_t OtherAddress = 0x6000000000;
thread_local std::uint64_t registers[17];
std::uint64_t stack[8];
std::uint64_t request = 0x8000000000;
void (*chainedAbort)(int) = SIG_DFL;
struct sigaction chainedFault {};

void FlushOnAbort(int number) {
    chainedAbort(number);
}

void WriteWatch(int number, siginfo_t* information, void* context) {
    chainedFault.sa_sigaction(number, information, context);
}

void PlaceImage() {
    void* const wanted = reinterpret_cast<void*>(Module + ImageLow);
    if (mmap(wanted, ImageBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != wanted) _exit(6);
    auto* const image = static_cast<unsigned char*>(wanted);
    const auto load = [&](std::uint64_t offset, unsigned char prefix, unsigned char opcode, std::uint64_t value) {
        image[offset] = prefix;
        image[offset + 1] = opcode;
        std::memcpy(image + offset + 2, &value, sizeof(value));
    };
    load(0xfffb, 0x49, 0xbd, Suspect);
    load(0x20001, 0x48, 0xb8, OtherAddress);
    load(0x20101, 0x48, 0xb9, OtherAddress);
    load(0x20201, 0x48, 0xb9, OtherAddress + 1);
    const unsigned char shift[] = {0x49, 0xc1, 0xe4, 37, 0x48, 0x0f, 0xba, 0xe8, 37, 0x48, 0xc1, 0xe0, 36};
    std::memcpy(image + 0x30003, shift, sizeof(shift));
    const std::uint64_t value = Suspect;
    std::memcpy(image + 0x40010, &value, sizeof(value));
    std::memcpy(image + 0x40024, &value, sizeof(value));
    registers[13] = Suspect;
}

void PrepareGuest() {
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
}

[[noreturn]] void Stop(const std::string& how, const char* library) {
    if (dlopen(library, RTLD_NOW) == nullptr) _exit(3);
    if (std::getenv("APS5_TRACE_MEMORY") == nullptr || std::getenv("APS5_TRACE_EXIT") == nullptr) _exit(4);
    chainedAbort = std::signal(SIGABRT, FlushOnAbort);
    if (chainedAbort == SIG_DFL) _exit(5);
    struct sigaction action {};
    action.sa_sigaction = WriteWatch;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, &chainedFault);
    PrepareGuest();
    if (how == "abort") {
        PlaceImage();
        try {
            throw std::invalid_argument("fixed mapping is outside the guest address space arena");
        } catch (const std::exception& error) {
            std::fprintf(stderr, "player: the game stopped: %s\n", error.what());
        }
        std::abort();
    }
    if (how == "fault") *reinterpret_cast<volatile int*>(Unmapped) = 1;
    if (how == "many") {
        std::vector<std::thread> threads;
        for (int index = 0; index < 4; ++index) threads.emplace_back([] { *reinterpret_cast<volatile int*>(Unmapped) = 1; });
        for (auto& thread : threads) thread.join();
    }
    if (how == "trap") std::raise(SIGTRAP);
    std::exit(7);
}

bool Check(const std::string& how, const char* library, int signal, const std::vector<std::string>& parts) {
    int channel[2];
    if (pipe(channel) != 0) return false;
    const pid_t child = fork();
    if (child == 0) {
        dup2(channel[1], 2);
        close(channel[0]);
        close(channel[1]);
        Stop(how, library);
    }
    close(channel[1]);
    std::string text;
    char buffer[4096];
    for (ssize_t size; (size = read(channel[0], buffer, sizeof(buffer))) > 0;) text.append(buffer, static_cast<std::size_t>(size));
    close(channel[0]);
    int status = 0;
    waitpid(child, &status, 0);
    std::printf("== %s\n%s", how.c_str(), text.c_str());
    bool passed = signal != 0 ? WIFSIGNALED(status) && WTERMSIG(status) == signal : WIFEXITED(status) && WEXITSTATUS(status) == 7;
    if (!passed) std::printf("unexpected status %d\n", status);
    for (const auto& part : parts) {
        const auto at = text.find(part);
        if (at == std::string::npos || text.find(part, at + 1) != std::string::npos) {
            std::printf("not once: %s\n", part.c_str());
            passed = false;
        }
    }
    return passed;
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

extern "C" {
std::uint64_t rx_module_base = Module;
extern const std::uint64_t rx_guest_image_low = ImageLow;
extern const std::uint64_t rx_guest_image_size = ImageBytes;
}

int main(int count, char** arguments) {
    if (count != 2) return 2;
    const char* library = arguments[1];
    const std::vector<std::string> guest{"values at rdi 0x8000000000 ", "rsi 0x4000000 rdi ", "rcx 0x10 ",
        "code addresses on the stack 0x580c7fd 0x401234 0x40002d\n", "frame chain 0x401234 0x40002d\n"};
    const auto with = [&](std::vector<std::string> parts) {
        parts.insert(parts.end(), guest.begin(), guest.end());
        return parts;
    };
    bool passed = Check("abort", library, SIGABRT, with({"stop-report: stopped by signal 6 abort on thread \"host\"\n",
        "stop-report: suspect addresses 0x2000000000\n", "stop-report: scanned 0x400000 to 0x450000 of 0x450000\n", "address in code 0x2000000000 count 1 at 0x40fffb\n",
        "address in code 0x6000000000 count 2 at 0x420001 0x420101\n", "address in code values 2 uses not listed 0\n", "suspect uses 0x40fffb 0x430003 0x430007\n",
        "suspect in data 0x2000000000 at 0x440010\n", "code 0x40ff00 ", "code 0x430000 "}));
    passed = Check("fault", library, SIGSEGV, with({"stop-report: stopped by signal 11 memory fault on thread \"host\"\n", "fault address 0x7123456000 ", "native pc host+0x", "(main) "})) && passed;
    passed = Check("many", library, SIGSEGV, {"stop-report: stopped by signal 11 memory fault", "fault address 0x7123456000 ", "frame chain"}) && passed;
    passed = Check("trap", library, SIGTRAP, with({"stop-report: stopped by signal 5 trap"})) && passed;
    passed = Check("exit", library, 0, with({"stop-report: the process is exiting on thread \"host\"\n"})) && passed;
    std::puts(passed ? "ok stop report" : "failed stop report");
    return passed ? 0 : 1;
}
