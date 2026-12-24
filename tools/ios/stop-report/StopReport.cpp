#include "Rebind.hpp"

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
int task_set_exception_ports(unsigned int task, unsigned int mask, unsigned int port, int behavior, int flavor);
int mach_port_allocate(unsigned int task, int right, unsigned int* port);
int mach_port_insert_right(unsigned int task, unsigned int name, unsigned int port, unsigned int disposition);
int mach_port_deallocate(unsigned int task, unsigned int port);
int mach_msg(void* message, int options, unsigned int sendSize, unsigned int receiveSize, unsigned int receivePort, unsigned int timeout, unsigned int notify);
int vm_protect(unsigned int task, uintptr_t address, uintptr_t size, int maximum, int protection);
int mincore(const void* address, size_t size, char* pages);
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
void* pthread_get_stackaddr_np(void* thread);
size_t pthread_get_stacksize_np(void* thread);
int pthread_attr_setstacksize(void* attributes, size_t size);
[[noreturn]] void _Exit(int code);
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
constexpr int BeatFrames = 12;
constexpr size_t PageBytes = 16384;
constexpr size_t ExtraStackBytes = size_t{64} << 20;
constexpr size_t MostStackPages = 8192;
uint8_t signalStack[65536];

unsigned int gamePort = 0;
const uint64_t* gameContext = nullptr;
uint64_t gameStackTop = 0;
size_t gameStackBytes = 0;
int gameReady = 0;

struct ThreadState {
    uint64_t words[34] = {};

    bool Get(unsigned int thread) {
        constexpr int Flavor = 6;
        unsigned int count = 68;
        return thread_get_state(thread, Flavor, reinterpret_cast<unsigned int*>(words), &count) == 0;
    }

    uint64_t Frame() const { return words[29]; }
    uint64_t Link() const { return words[30]; }
    uint64_t Stack() const { return words[31]; }
    uint64_t Code() const { return words[32]; }
};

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

void WriteStackUse(Line& line) {
    static char pages[MostStackPages];
    const size_t count = gameStackBytes / PageBytes < MostStackPages ? gameStackBytes / PageBytes : MostStackPages;
    const uint64_t low = gameStackTop - count * PageBytes;
    if (mincore(reinterpret_cast<const void*>(low), count * PageBytes, pages) != 0) return;
    size_t first = 0;
    while (first < count && pages[first] == 0) ++first;
    line.Text(" game thread stack used KB");
    line.Decimal((count - first) * (PageBytes >> 10));
    line.Text(" of");
    line.Decimal(gameStackBytes >> 10);
}

void WriteGuestPlace(Line& line, ModuleBaseOf moduleBase, int limit) {
    line.Text(" game code");
    WriteGuestStack(line, moduleBase, gameContext[Rsp], limit);
}

void Beat(uint64_t milliseconds) {
    Line line;
    line.Text(" running, ms");
    line.Decimal(milliseconds);
    WriteMemory(line);
    const bool ready = __atomic_load_n(&gameReady, __ATOMIC_ACQUIRE) != 0;
    if (ready) WriteStackUse(line);
    line.Write();
    if (!ready) return;
    ThreadState state;
    uint64_t addresses[BeatFrames];
    int frames = 0;
    bool known = false;
    if (thread_suspend(gamePort) == 0) {
        known = state.Get(gamePort);
        if (known) frames = Frames(state.Frame(), addresses, BeatFrames);
        thread_resume(gamePort);
    }
    if (known) {
        line.Text(" game thread");
        WriteCode(line, state.Code() & AddressMask);
        for (int index = 0; index < frames; ++index) WriteCode(line, addresses[index]);
        line.Write();
    }
    if (const auto moduleBase = reinterpret_cast<ModuleBaseOf>(Find("_ZN2rx12ModuleBaseOfEy"))) {
        WriteGuestPlace(line, moduleBase, 10);
        line.Write();
    }
}

void* Watch(void*) {
    constexpr unsigned int Sample = 10;
    const auto moduleBase = reinterpret_cast<ModuleBaseOf>(Find("_ZN2rx12ModuleBaseOfEy"));
    uint64_t lastWord = 0;
    uint64_t nextBeat = 0;
    for (uint64_t milliseconds = 0; milliseconds < 600000; milliseconds += Sample) {
        if (__atomic_load_n(&reporting, __ATOMIC_ACQUIRE) != 0) break;
        if (milliseconds >= nextBeat) {
            Beat(milliseconds);
            nextBeat = milliseconds + (milliseconds < 3000 ? 200 : milliseconds < 30000 ? 1000 : 5000);
        } else if (milliseconds < 3000 && moduleBase != nullptr && __atomic_load_n(&gameReady, __ATOMIC_ACQUIRE) != 0) {
            uint64_t word = 0;
            if (Read(gameContext[Rsp], word) && word != lastWord) {
                lastWord = word;
                Line line;
                line.Text(" ms");
                line.Decimal(milliseconds);
                WriteGuestPlace(line, moduleBase, 5);
                line.Write();
            }
        }
        usleep(Sample * 1000);
    }
    return nullptr;
}

struct ExceptionMessage {
    uint32_t bits;
    uint32_t size;
    uint32_t remote;
    uint32_t local;
    uint32_t voucher;
    int32_t identifier;
    uint32_t descriptors;
    uint32_t thread;
    uint32_t threadDetails[2];
    uint32_t task;
    uint32_t taskDetails[2];
    uint8_t representation[8];
    int32_t exception;
    uint32_t codeCount;
    uint32_t codes[4];
    uint8_t trailer[512];

    uint64_t Code(int index) const { return codes[index * 2] | static_cast<uint64_t>(codes[index * 2 + 1]) << 32; }
};
struct ExceptionReply {
    uint32_t bits;
    uint32_t size;
    uint32_t remote;
    uint32_t local;
    uint32_t voucher;
    int32_t identifier;
    uint8_t representation[8];
    int32_t result;
};
static_assert(offsetof(ExceptionMessage, exception) == 60 && offsetof(ExceptionMessage, codes) == 68 && sizeof(ExceptionReply) == 36);

unsigned int exceptionPort = 0;

void ReportException(const ExceptionMessage& message, uint64_t number) {
    ThreadState state;
    const bool known = state.Get(message.thread);
    Line line;
    line.Text(" exception");
    line.Decimal(number);
    line.Text(" kind");
    line.Decimal(static_cast<uint64_t>(message.exception));
    line.Text(" codes");
    line.Hex(message.Code(0));
    line.Hex(message.Code(1));
    line.Text(message.thread == gamePort ? " on the game thread" : " on another thread");
    if (known) {
        line.Text(" pc");
        line.Hex(state.Code());
        line.Text(" lr");
        line.Hex(state.Link());
        line.Text(" sp");
        line.Hex(state.Stack());
    }
    line.Write();
    if (!known) return;
    line.Text(" exception");
    line.Decimal(number);
    line.Text(" at");
    WriteCode(line, state.Code() & AddressMask);
    line.Text(" from");
    WriteCode(line, state.Link() & AddressMask);
    uint64_t addresses[BeatFrames];
    const int count = Frames(state.Frame(), addresses, BeatFrames);
    for (int index = 0; index < count; ++index) WriteCode(line, addresses[index]);
    line.Write();
}

bool ExpectedWriteTrap(const ExceptionMessage& message) {
    constexpr int BadAccess = 1;
    constexpr uint64_t ProtectionFailure = 2;
    constexpr uint64_t ArenaBase = 0x7000000000;
    return message.exception == BadAccess && message.Code(0) == ProtectionFailure && message.Code(1) >= ArenaBase;
}

void* ReceiveExceptions(void*) {
    constexpr int Send = 1;
    constexpr int Receive = 2;
    constexpr int NotHandled = 5;
    constexpr uint64_t MostReports = 60;
    constexpr uint64_t MostTraps = 8;
    static ExceptionMessage message;
    uint64_t reports = 0;
    uint64_t traps = 0;
    for (;;) {
        if (mach_msg(&message, Receive, 0, sizeof(message), exceptionPort, 0, 0) != 0) continue;
        const bool trap = ExpectedWriteTrap(message);
        if (trap ? traps++ < MostTraps : reports++ < MostReports) ReportException(message, reports + traps);
        ExceptionReply reply{};
        reply.bits = message.bits & 0x1f;
        reply.size = sizeof(reply);
        reply.remote = message.remote;
        reply.identifier = message.identifier + 100;
        for (int index = 0; index < 8; ++index) reply.representation[index] = message.representation[index];
        reply.result = NotHandled;
        mach_msg(&reply, Send, sizeof(reply), 0, 0, 0, 0);
        mach_port_deallocate(mach_task_self_, message.thread);
        mach_port_deallocate(mach_task_self_, message.task);
    }
}

void CatchExceptions() {
    constexpr int ReceiveRight = 1;
    constexpr unsigned int MakeSend = 20;
    constexpr unsigned int Mask = 1u << 1 | 1u << 2 | 1u << 3 | 1u << 5 | 1u << 11 | 1u << 12;
    constexpr int DefaultWithCodes = static_cast<int>(0x80000001u);
    constexpr int StateFlavor = 6;
    Line line;
    line.Text(" watching exceptions");
    int result = mach_port_allocate(mach_task_self_, ReceiveRight, &exceptionPort);
    if (result == 0) result = mach_port_insert_right(mach_task_self_, exceptionPort, exceptionPort, MakeSend);
    void* thread = nullptr;
    if (result == 0) result = pthread_create(&thread, nullptr, ReceiveExceptions, nullptr);
    if (result == 0) result = task_set_exception_ports(mach_task_self_, Mask, exceptionPort, DefaultWithCodes, StateFlavor);
    line.Text(result == 0 ? " ready" : " unavailable, result");
    if (result != 0) line.Decimal(static_cast<uint64_t>(static_cast<unsigned int>(result)));
    line.Write();
}

struct ThreadStart {
    void* (*entry)(void*);
    void* argument;
};

constexpr int MostThreads = 512;
constexpr size_t SignalStackBytes = 32768;
ThreadStart threadStarts[MostThreads];
uint8_t threadSignalStacks[MostThreads][SignalStackBytes];
int threadCount = 0;

void* RunThread(void* argument) {
    constexpr size_t FirstThreadStack = size_t{8} << 20;
    static int first = 0;
    const auto* start = static_cast<const ThreadStart*>(argument);
    const AppleSignalStack stack{threadSignalStacks[start - threadStarts], SignalStackBytes, 0};
    sigaltstack(&stack, nullptr);
    void* self = pthread_self();
    const size_t bytes = pthread_get_stacksize_np(self);
    if (bytes >= FirstThreadStack && __atomic_exchange_n(&first, 1, __ATOMIC_ACQ_REL) == 0) {
        gameStackTop = reinterpret_cast<uint64_t>(pthread_get_stackaddr_np(self));
        gameStackBytes = bytes;
        gamePort = mach_thread_self();
        if (const auto context = reinterpret_cast<CurrentContext>(Find("_ZN2rx14CurrentContextEv"))) gameContext = context();
        __atomic_store_n(&gameReady, gameContext != nullptr ? 1 : 0, __ATOMIC_RELEASE);
        Line line;
        line.Text(" the game's first thread starts, stack KB");
        line.Decimal(bytes >> 10);
        line.Text(gameContext != nullptr ? "" : " without a context");
        line.Write();
    }
    return start->entry(start->argument);
}

int CreateThread(void** thread, const void* attributes, void* (*entry)(void*), void* argument) {
    const int index = __atomic_fetch_add(&threadCount, 1, __ATOMIC_ACQ_REL);
    if (index >= MostThreads) return pthread_create(thread, attributes, entry, argument);
    threadStarts[index] = {entry, argument};
    return pthread_create(thread, attributes, RunThread, &threadStarts[index]);
}

int LargerStack(void* attributes, size_t size) {
    if (pthread_attr_setstacksize(attributes, size + ExtraStackBytes) == 0) return 0;
    return pthread_attr_setstacksize(attributes, size);
}

[[noreturn]] void ReportedExit(int code) {
    if (BeginReport()) {
        Line line;
        line.Text(" the process ends itself with code");
        line.Decimal(static_cast<uint64_t>(static_cast<unsigned int>(code)));
        WriteThreadName(line);
        line.Write();
        uint64_t addresses[FrameReports];
        const int count = Frames(reinterpret_cast<uint64_t>(__builtin_frame_address(0)), addresses, FrameReports);
        line.Text(" native frames");
        for (int index = 0; index < count && index < 12; ++index) WriteCode(line, addresses[index]);
        line.Write();
        ReportCurrentGuest();
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
    }
    _Exit(code);
}

bool WritePointer(uint64_t slot, uint64_t value) {
    constexpr int ReadWriteCopy = 0x13;
    if (vm_protect(mach_task_self_, slot & ~uint64_t{PageBytes - 1}, PageBytes, 0, ReadWriteCopy) != 0) return false;
    *reinterpret_cast<volatile uint64_t*>(slot) = value;
    return true;
}

void Redirect(const char* librarySymbol, const char* import, const void* replacement) {
    Dl_info info{};
    int changed = 0;
    if (const void* symbol = Find(librarySymbol); symbol != nullptr && dladdr(symbol, &info) != 0)
        changed = stop_report::RebindImport(static_cast<const uint8_t*>(info.dli_fbase), import, reinterpret_cast<uint64_t>(replacement), WritePointer);
    Line line;
    line.Text(" ");
    line.Text(info.dli_fname != nullptr ? FileName(info.dli_fname) : librarySymbol);
    line.Text(" ");
    line.Text(import);
    line.Text(changed > 0 ? " redirected" : " not redirected");
    line.Write();
}

void Prepare() {
    constexpr const char* Kernel = "EnterGuestMainStack_nid_no_patch";
    constexpr const char* Runtime = "LibcRunEndFlush_nid_no_patch";
    Line line;
    line.Text(" version 5");
    line.Write();
    Redirect(Kernel, "_pthread_create", reinterpret_cast<const void*>(CreateThread));
    Redirect(Kernel, "_pthread_attr_setstacksize", reinterpret_cast<const void*>(LargerStack));
    Redirect(Kernel, "__Exit", reinterpret_cast<const void*>(ReportedExit));
    Redirect(Runtime, "__Exit", reinterpret_cast<const void*>(ReportedExit));
    Redirect(Runtime, "__exit", reinterpret_cast<const void*>(ReportedExit));
    CatchExceptions();
    void* watcher = nullptr;
    pthread_create(&watcher, nullptr, Watch, nullptr);
    line.Text(" ready");
    line.Write();
}

void* WaitForGame(void*) {
    for (int wait = 0; wait < 120000; ++wait) {
        usleep(5000);
        if (Find("rx_guest_image_low") == nullptr) continue;
        Prepare();
        break;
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
        void* waiting = nullptr;
        pthread_create(&waiting, nullptr, WaitForGame, nullptr);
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
