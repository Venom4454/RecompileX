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

int main(int count, char** arguments) {
    if (count != 2) return 2;
    const char* library = arguments[1];
    const std::vector<std::string> guest{"values at rdi 0x8000000000 ", "rsi 0x4000000 rdi ", "rcx 0x10 ",
        "code addresses on the stack 0x580c7fd 0x401234 0x40002d\n", "frame chain 0x401234 0x40002d\n"};
    const auto with = [&](std::vector<std::string> parts) {
        parts.insert(parts.end(), guest.begin(), guest.end());
        return parts;
    };
    bool passed = Check("abort", library, SIGABRT, with({"stop-report: stopped by signal 6 abort on thread \"host\"\n"}));
    passed = Check("fault", library, SIGSEGV, with({"stop-report: stopped by signal 11 memory fault on thread \"host\"\n", "fault address 0x7123456000 ", "native pc host+0x", "(main) "})) && passed;
    passed = Check("many", library, SIGSEGV, {"stop-report: stopped by signal 11 memory fault", "fault address 0x7123456000 ", "frame chain"}) && passed;
    passed = Check("trap", library, SIGTRAP, with({"stop-report: stopped by signal 5 trap"})) && passed;
    passed = Check("exit", library, 0, with({"stop-report: the process is exiting on thread \"host\"\n"})) && passed;
    std::puts(passed ? "ok stop report" : "failed stop report");
    return passed ? 0 : 1;
}
