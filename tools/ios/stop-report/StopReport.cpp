#include <stddef.h>
#include <stdint.h>

#ifdef __APPLE__
extern "C" {
struct AppleSignalAction {
    void* handler;
    uint32_t mask;
    int flags;
};
struct AppleSignalStack {
    void* base;
    size_t size;
    int flags;
};
struct Dl_info {
    const char* dli_fname;
    void* dli_fbase;
    const char* dli_sname;
    void* dli_saddr;
};
extern unsigned int mach_task_self_;
unsigned int mach_thread_self(void);
int thread_suspend(unsigned int thread);
int thread_resume(unsigned int thread);
int thread_get_state(unsigned int thread, int flavor, unsigned int* state, unsigned int* count);
int task_info(unsigned int task, unsigned int flavor, int* info, unsigned int* count);
size_t os_proc_available_memory(void);
int vm_read_overwrite(unsigned int task, uintptr_t address, uintptr_t size, uintptr_t data, uintptr_t* copied);
void* dlsym(void* handle, const char* name);
int dladdr(const void* address, Dl_info* info);
int setenv(const char* name, const char* value, int overwrite);
int sigaction(int number, const AppleSignalAction* action, AppleSignalAction* previous);
int sigaltstack(const AppleSignalStack* stack, AppleSignalStack* previous);
int raise(int number);
int atexit(void (*handler)(void));
int usleep(unsigned int microseconds);
void* pthread_self(void);
int pthread_kill(void* thread, int number);
int pthread_getname_np(void* thread, char* name, size_t size);
int pthread_create(void** thread, const void* attributes, void* (*entry)(void*), void* argument);
long write(int descriptor, const void* bytes, size_t size);
}
#else
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <ucontext.h>
#include <unistd.h>
extern "C" int StopReportRead(uintptr_t address, uintptr_t size, uintptr_t data, uintptr_t* copied);
#endif

namespace {

using CurrentContext = const uint64_t* (*)();
using ModuleBaseOf = uint64_t (*)(uint64_t);

constexpr uint64_t ModuleSpan = 0x20000000;
#ifdef __APPLE__
constexpr uint64_t AddressMask = 0xffffffffff;
#else
constexpr uint64_t AddressMask = 0xffffffffffff;
#endif
constexpr int StackWords = 512;
constexpr int StackReports = 24;
constexpr int FrameReports = 24;
constexpr const char* RegisterNames[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
constexpr int Rsp = 4;
constexpr int Rbp = 5;
constexpr int Rdi = 7;

#ifdef __APPLE__
constexpr int Illegal = 4, Trap = 5, Abort = 6, Float = 8, Bus = 10, Segment = 11, System = 12;
#else
constexpr int Illegal = SIGILL, Trap = SIGTRAP, Abort = SIGABRT, Float = SIGFPE, Bus = SIGBUS, Segment = SIGSEGV, System = SIGSYS;
#endif

struct Fatal {
    int number;
    const char* name;
};
constexpr Fatal Fatals[] = {{Illegal, "illegal instruction"}, {Trap, "trap"}, {Abort, "abort"}, {Float, "arithmetic fault"},
                            {Bus, "bus error"}, {Segment, "memory fault"}, {System, "bad system call"}};

struct Machine {
    uint64_t faultAddress = 0;
    uint64_t syndrome = 0;
    uint64_t code = 0;
    uint64_t link = 0;
    uint64_t stack = 0;
    uint64_t frame = 0;
};

int reporting = 0;
int finished = 0;

struct Line {
    char text[900];
    size_t size = 0;

    Line() { Text("stop-report:"); }

    void Text(const char* value) {
        while (*value != 0 && size < sizeof(text) - 1) text[size++] = *value++;
    }

    void Digits(uint64_t value, unsigned base) {
        char digits[24];
        int count = 0;
        do {
            digits[count++] = "0123456789abcdef"[value % base];
            value /= base;
        } while (value != 0);
        while (count > 0 && size < sizeof(text) - 1) text[size++] = digits[--count];
    }

    void Hex(uint64_t value) {
        Text(" 0x");
        Digits(value, 16);
    }

    void Decimal(uint64_t value) {
        Text(" ");
        Digits(value, 10);
    }

    void Write() {
        text[size++] = '\n';
        size_t done = 0;
        while (done < size) {
            const long written = write(2, text + done, size - done);
            if (written <= 0) break;
            done += static_cast<size_t>(written);
        }
        size = 0;
        Text("stop-report:");
    }
};

void* Find(const char* name) {
#ifdef __APPLE__
    return dlsym(reinterpret_cast<void*>(intptr_t{-2}), name);
#else
    return dlsym(RTLD_DEFAULT, name);
#endif
}

bool Read(uint64_t address, uint64_t& value) {
    uintptr_t copied = 0;
#ifdef __APPLE__
    const int result = vm_read_overwrite(mach_task_self_, address, sizeof(value), reinterpret_cast<uintptr_t>(&value), &copied);
#else
    const int result = StopReportRead(address, sizeof(value), reinterpret_cast<uintptr_t>(&value), &copied);
#endif
    return result == 0 && copied == sizeof(value);
}

const char* FileName(const char* path) {
    const char* name = path;
    for (const char* at = path; *at != 0; ++at)
        if (*at == '/') name = at + 1;
    return name;
}

const void* WriteCode(Line& line, uint64_t address) {
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(address), &info) == 0 || info.dli_fname == nullptr) {
        line.Hex(address);
        return nullptr;
    }
    line.Text(" ");
    line.Text(FileName(info.dli_fname));
    line.Text("+0x");
    line.Digits(address - reinterpret_cast<uint64_t>(info.dli_fbase), 16);
    const uint64_t symbol = reinterpret_cast<uint64_t>(info.dli_saddr);
    if (info.dli_sname != nullptr && symbol != 0 && address - symbol < 0x4000) {
        line.Text("(");
        for (int index = 0; index < 48 && info.dli_sname[index] != 0; ++index) {
            const char letter[2] = {info.dli_sname[index], 0};
            line.Text(letter);
        }
        line.Text(")");
    }
    return info.dli_fbase;
}

int Frames(uint64_t frame, uint64_t* addresses, int limit) {
    int count = 0;
    while (count < limit && frame != 0 && (frame & 7) == 0) {
        uint64_t next = 0;
        uint64_t caller = 0;
        if (!Read(frame, next) || !Read(frame + 8, caller) || caller == 0) break;
        addresses[count++] = caller & AddressMask;
        if (next <= frame) break;
        frame = next;
    }
    return count;
}

void ReportMachine(const Machine& machine) {
    Line line;
    line.Text(" fault address");
    line.Hex(machine.faultAddress);
    line.Text(" syndrome");
    line.Hex(machine.syndrome);
    line.Text(" pc");
    line.Hex(machine.code);
    line.Text(" lr");
    line.Hex(machine.link);
    line.Text(" sp");
    line.Hex(machine.stack);
    line.Text(" fp");
    line.Hex(machine.frame);
    line.Write();
    line.Text(" native pc");
    WriteCode(line, machine.code);
    line.Text(" lr");
    WriteCode(line, machine.link & AddressMask);
    line.Write();
    uint64_t addresses[FrameReports];
    const int count = Frames(machine.frame, addresses, FrameReports);
    for (int index = 0; index < count; index += 4) {
        line.Text(" native frames");
        for (int at = index; at < count && at < index + 4; ++at) WriteCode(line, addresses[at]);
        line.Write();
    }
}

bool CodeOffset(ModuleBaseOf moduleBase, uint64_t address, uint64_t& value) {
    const uint64_t base = moduleBase(address);
    value = address - base;
    return base != 0 && value < ModuleSpan;
}

void WriteGuestStack(Line& line, ModuleBaseOf moduleBase, uint64_t stack, int limit) {
    int found = 0;
    for (int index = 0; index < StackWords && found < limit; ++index) {
        uint64_t word = 0;
        uint64_t value = 0;
        if (!Read(stack + index * 8, word)) break;
        if (!CodeOffset(moduleBase, word, value)) continue;
        line.Hex(value);
        ++found;
    }
}

void ReportGuest(const uint64_t* registers, ModuleBaseOf moduleBase) {
    Line line;
    line.Text(" guest registers at the last library call");
    line.Write();
    for (int index = 0; index < 16; ++index) {
        line.Text(" ");
        line.Text(RegisterNames[index]);
        line.Hex(registers[index]);
        if (index % 4 == 3) line.Write();
    }
    uint64_t word = 0;
    line.Text(" values at rdi");
    for (int index = 0; index < 4; ++index) {
        if (Read(registers[Rdi] + index * 8, word)) line.Hex(word);
        else line.Text(" unreadable");
    }
    line.Write();
    line.Text(" code addresses on the stack");
    WriteGuestStack(line, moduleBase, registers[Rsp], StackReports);
    line.Write();
    line.Text(" frame chain");
    uint64_t addresses[FrameReports];
    const int count = Frames(registers[Rbp], addresses, FrameReports);
    for (int index = 0; index < count; ++index) {
        uint64_t value = 0;
        if (!CodeOffset(moduleBase, addresses[index], value)) break;
        line.Hex(value);
    }
    line.Write();
}

void ReportCurrentGuest() {
    const auto context = reinterpret_cast<CurrentContext>(Find("_ZN2rx14CurrentContextEv"));
    const auto moduleBase = reinterpret_cast<ModuleBaseOf>(Find("_ZN2rx12ModuleBaseOfEy"));
    if (context == nullptr || moduleBase == nullptr) return;
    if (const uint64_t* registers = context()) ReportGuest(registers, moduleBase);
}

void WriteThreadName(Line& line) {
    char name[64] = {};
#ifdef __APPLE__
    pthread_getname_np(pthread_self(), name, sizeof(name));
#else
    pthread_getname_np(pthread_self(), name, sizeof(name));
#endif
    line.Text(" on thread \"");
    line.Text(name);
    line.Text("\"");
}

bool BeginReport() {
    if (__atomic_exchange_n(&reporting, 1, __ATOMIC_ACQ_REL) == 0) return true;
    for (int wait = 0; wait < 100 && __atomic_load_n(&finished, __ATOMIC_ACQUIRE) == 0; ++wait) usleep(100000);
    return false;
}

void SetDefault(int number) {
#ifdef __APPLE__
    const AppleSignalAction action{nullptr, 0, 0};
    sigaction(number, &action, nullptr);
#else
    signal(number, SIG_DFL);
#endif
}

Machine ReadMachine(const void* information, const void* context) {
    Machine machine;
    if (information == nullptr || context == nullptr) return machine;
#ifdef __APPLE__
    const auto* info = static_cast<const uint8_t*>(information);
    const auto* user = static_cast<const uint8_t*>(context);
    machine.faultAddress = *reinterpret_cast<const uint64_t*>(info + 24);
    const auto* state = *reinterpret_cast<const uint8_t* const*>(user + 48);
    if (state == nullptr) return machine;
    machine.faultAddress = *reinterpret_cast<const uint64_t*>(state);
    machine.syndrome = *reinterpret_cast<const uint32_t*>(state + 8);
    machine.frame = *reinterpret_cast<const uint64_t*>(state + 248);
    machine.link = *reinterpret_cast<const uint64_t*>(state + 256);
    machine.stack = *reinterpret_cast<const uint64_t*>(state + 264);
    machine.code = *reinterpret_cast<const uint64_t*>(state + 272);
#else
    const auto& host = static_cast<const ucontext_t*>(context)->uc_mcontext;
    machine.faultAddress = reinterpret_cast<uint64_t>(static_cast<const siginfo_t*>(information)->si_addr);
    machine.syndrome = static_cast<uint64_t>(host.gregs[REG_ERR]);
    machine.frame = static_cast<uint64_t>(host.gregs[REG_RBP]);
    machine.stack = static_cast<uint64_t>(host.gregs[REG_RSP]);
    machine.code = static_cast<uint64_t>(host.gregs[REG_RIP]);
#endif
    return machine;
}

void OnFatal(int number, const void* information, const void* context) {
    if (BeginReport()) {
        Line line;
        line.Text(" stopped by signal");
        line.Decimal(static_cast<uint64_t>(number));
        for (const Fatal& fatal : Fatals) {
            if (fatal.number != number) continue;
            line.Text(" ");
            line.Text(fatal.name);
        }
        WriteThreadName(line);
        line.Write();
        ReportMachine(ReadMachine(information, context));
        ReportCurrentGuest();
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
    }
    SetDefault(number);
    raise(number);
}

void OnPlainFatal(int number) {
    OnFatal(number, nullptr, nullptr);
}

void OnExit() {
    if (!BeginReport()) return;
    Line line;
    line.Text(" the process is exiting");
    WriteThreadName(line);
    line.Write();
    uint64_t addresses[FrameReports];
    const int count = Frames(reinterpret_cast<uint64_t>(__builtin_frame_address(0)), addresses, FrameReports);
    line.Text(" native frames");
    for (int index = 0; index < count && index < 8; ++index) WriteCode(line, addresses[index]);
    line.Write();
    ReportCurrentGuest();
    __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
}

#ifdef __APPLE__
constexpr int BeatFrames = 10;
unsigned int mainPort = 0;
void* mainThread = nullptr;
const uint64_t* mainContext = nullptr;
uint8_t signalStack[65536];

void OnContextRequest(int) {
    const auto context = reinterpret_cast<CurrentContext>(Find("_ZN2rx14CurrentContextEv"));
    if (context != nullptr) __atomic_store_n(&mainContext, context(), __ATOMIC_RELEASE);
}

void WriteMemory(Line& line) {
    constexpr unsigned int VirtualMemory = 22;
    constexpr unsigned int Words = 40;
    uint64_t info[Words / 2] = {};
    unsigned int count = Words;
    if (task_info(mach_task_self_, VirtualMemory, reinterpret_cast<int*>(info), &count) == 0 && count >= 38) {
        line.Text(" memory in use MB");
        line.Decimal(info[18] >> 20);
    }
    line.Text(" available MB");
    line.Decimal(os_proc_available_memory() >> 20);
}

bool Beat(uint64_t seconds, const void* game) {
    constexpr int ThreadState = 6;
    constexpr unsigned int StateWords = 68;
    uint64_t state[StateWords / 2] = {};
    uint64_t addresses[BeatFrames];
    unsigned int count = StateWords;
    int frames = 0;
    bool known = false;
    if (thread_suspend(mainPort) == 0) {
        known = thread_get_state(mainPort, ThreadState, reinterpret_cast<unsigned int*>(state), &count) == 0;
        if (known) frames = Frames(state[29], addresses, BeatFrames);
        thread_resume(mainPort);
    }
    Line line;
    line.Text(" running, second");
    line.Decimal(seconds);
    WriteMemory(line);
    line.Write();
    bool inGame = false;
    if (known) {
        line.Text(" main thread");
        inGame = WriteCode(line, state[32] & AddressMask) == game;
        for (int index = 0; index < frames; ++index) inGame = (WriteCode(line, addresses[index]) == game) || inGame;
        line.Write();
    }
    const auto moduleBase = reinterpret_cast<ModuleBaseOf>(Find("_ZN2rx12ModuleBaseOfEy"));
    if (const uint64_t* context = __atomic_load_n(&mainContext, __ATOMIC_ACQUIRE); context != nullptr && moduleBase != nullptr) {
        line.Text(" main thread guest rdi");
        line.Hex(context[Rdi]);
        line.Text(" code addresses");
        WriteGuestStack(line, moduleBase, context[Rsp], 10);
        line.Write();
    }
    return inGame;
}

void* Watch(void*) {
    constexpr int ContextSignal = 31;
    const void* symbol = nullptr;
    for (int wait = 0; wait < 2400 && symbol == nullptr; ++wait) {
        usleep(250000);
        symbol = Find("rx_guest_image_low");
    }
    if (symbol == nullptr) return nullptr;
    Dl_info info{};
    dladdr(symbol, &info);
    const AppleSignalAction action{reinterpret_cast<void*>(OnContextRequest), 0, 2};
    bool asked = false;
    for (uint64_t seconds = 0; seconds < 600;) {
        if (__atomic_load_n(&reporting, __ATOMIC_ACQUIRE) != 0) break;
        const bool inGame = Beat(seconds, info.dli_fbase);
        if (inGame && !asked && sigaction(ContextSignal, &action, nullptr) == 0) asked = pthread_kill(mainThread, ContextSignal) == 0;
        const unsigned int step = seconds < 20 ? 1 : 5;
        for (unsigned int part = 0; part < step; ++part) usleep(1000000);
        seconds += step;
    }
    return nullptr;
}
#endif

struct Install {
    Install() {
        setenv("APS5_TRACE_MEMORY", "1", 1);
        setenv("APS5_TRACE_EXIT", "1", 1);
#ifdef __APPLE__
        const AppleSignalStack stack{signalStack, sizeof(signalStack), 0};
        sigaltstack(&stack, nullptr);
        const AppleSignalAction full{reinterpret_cast<void*>(OnFatal), 0, 0x41};
        const AppleSignalAction plain{reinterpret_cast<void*>(OnPlainFatal), 0, 1};
        for (const Fatal& fatal : Fatals) sigaction(fatal.number, fatal.number == Abort ? &plain : &full, nullptr);
        mainPort = mach_thread_self();
        mainThread = pthread_self();
        void* watcher = nullptr;
        pthread_create(&watcher, nullptr, Watch, nullptr);
#else
        for (const Fatal& fatal : Fatals) {
            struct sigaction action {};
            if (fatal.number == Abort) action.sa_handler = OnPlainFatal;
            else action.sa_sigaction = [](int number, siginfo_t* information, void* context) { OnFatal(number, information, context); };
            action.sa_flags = fatal.number == Abort ? 0 : SA_SIGINFO;
            sigaction(fatal.number, &action, nullptr);
        }
#endif
        atexit(OnExit);
    }
} install;

}
