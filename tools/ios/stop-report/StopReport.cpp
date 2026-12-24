#include "Rebind.hpp"
#include "Signature.hpp"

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
[[noreturn]] void _exit(int code);
[[noreturn]] void exit(int code);
int* __error(void);
int mprotect(void* address, size_t size, int protection);
int open(const char* path, int flags, ...);
int close(int descriptor);
long pread(int descriptor, void* bytes, size_t size, long long offset);
int getpid(void);
int csops(int process, unsigned int operation, void* data, size_t size);
uint64_t clock_gettime_nsec_np(int clock);
unsigned char* CC_SHA256(const void* data, unsigned int size, unsigned char* digest);
uint32_t _dyld_image_count(void);
const uint8_t* _dyld_get_image_header(uint32_t index);
const char* _dyld_get_image_name(uint32_t index);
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
#ifdef STOP_REPORT_THOROUGH
[[maybe_unused]] constexpr bool Thorough = true;
#else
[[maybe_unused]] constexpr bool Thorough = false;
#endif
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

bool ReadBytes(uint64_t address, uint8_t* bytes, size_t size) {
    uintptr_t copied = 0;
#ifdef __APPLE__
    const int result = vm_read_overwrite(mach_task_self_, address, size, reinterpret_cast<uintptr_t>(bytes), &copied);
#else
    const int result = StopReportRead(address, size, reinterpret_cast<uintptr_t>(bytes), &copied);
#endif
    return result == 0 && copied == size;
}

struct GuestImage {
    uint64_t base;
    uint64_t low;
    uint64_t end;
};

constexpr uint64_t CodeRow = 256;
uint8_t writtenRows[ModuleSpan / CodeRow / 8];

void WriteGuestRows(const GuestImage& image, uint64_t from, uint64_t to) {
    for (uint64_t row = from / CodeRow * CodeRow; row < to; row += CodeRow) {
        const uint64_t index = row / CodeRow;
        if (row < image.low || row + CodeRow > image.end || (writtenRows[index / 8] >> (index % 8) & 1) != 0) continue;
        writtenRows[index / 8] = static_cast<uint8_t>(writtenRows[index / 8] | 1u << (index % 8));
        uint8_t code[CodeRow];
        if (!ReadBytes(image.base + row, code, sizeof(code))) continue;
        Line line;
        line.Text(" code");
        line.Hex(row);
        line.Text(" ");
        for (const uint8_t byte : code) {
            line.Digits(byte >> 4, 16);
            line.Digits(byte & 15, 16);
        }
        line.Write();
    }
}

void WriteWords(const char* what, uint64_t address, int rows) {
    constexpr int RowWords = 8;
    for (int row = 0; row < rows; ++row) {
        uint64_t words[RowWords];
        const uint64_t at = address + static_cast<uint64_t>(row) * sizeof(words);
        if (!ReadBytes(at, reinterpret_cast<uint8_t*>(words), sizeof(words))) return;
        Line line;
        line.Text(" ");
        line.Text(what);
        line.Hex(at);
        line.Text(":");
        for (const uint64_t word : words) line.Hex(word);
        line.Write();
    }
}

constexpr uint64_t UnusableStart = 0x1000000000;
constexpr uint64_t UnusableEnd = 0x7000000000;
constexpr uint64_t UnusableAlignment = 0x10000;

bool Unusable(uint64_t value) {
    return value >= UnusableStart && value < UnusableEnd && value % UnusableAlignment == 0;
}

struct AddressTable {
    static constexpr int MostValues = 160;
    static constexpr int MostOffsets = 6;

    uint64_t values[MostValues];
    uint32_t offsets[MostValues][MostOffsets];
    uint32_t counts[MostValues];
    int size;
    int left;

    void Add(uint64_t value, uint64_t offset) {
        int index = 0;
        while (index < size && values[index] != value) ++index;
        if (index == MostValues) {
            ++left;
            return;
        }
        if (index == size) {
            values[size] = value;
            counts[size++] = 0;
        }
        if (counts[index] < MostOffsets) offsets[index][counts[index]] = static_cast<uint32_t>(offset);
        ++counts[index];
    }

    void Write(const char* what) const {
        Line line;
        for (int index = 0; index < size; ++index) {
            line.Text(" ");
            line.Text(what);
            line.Hex(values[index]);
            line.Text(" count");
            line.Decimal(counts[index]);
            line.Text(" at");
            for (uint32_t at = 0; at < counts[index] && at < MostOffsets; ++at) line.Hex(offsets[index][at]);
            line.Write();
        }
        line.Text(" ");
        line.Text(what);
        line.Text(" values");
        line.Decimal(static_cast<uint64_t>(size));
        line.Text(" uses not listed");
        line.Decimal(static_cast<uint64_t>(left));
        line.Write();
    }
};

struct Suspects {
    static constexpr int Most = 8;
    static constexpr int MostUses = 48;

    uint64_t values[Most];
    int count = 0;
    uint32_t uses[MostUses];
    int useCount = 0;
    int dataUses = 0;

    void Add(uint64_t value) {
        if (!Unusable(value)) return;
        for (int index = 0; index < count; ++index)
            if (values[index] == value) return;
        if (count < Most) values[count++] = value;
    }

    bool Has(uint64_t value) const {
        for (int index = 0; index < count; ++index)
            if (values[index] == value) return true;
        return false;
    }

    void Use(uint64_t offset) {
        if (useCount < MostUses) uses[useCount++] = static_cast<uint32_t>(offset);
    }
};

AddressTable addressesInCode;
constexpr size_t ScanBytes = size_t{1} << 16;
constexpr size_t ScanOverlap = 16;
uint8_t scanned[ScanBytes + ScanOverlap];

int LowBit(uint64_t value) {
    return __builtin_ctzll(value);
}

void ScanBlock(Suspects& suspects, uint64_t offset, size_t size, size_t available) {
    constexpr int MostDataUses = 32;
    for (size_t index = 0; index < size; ++index) {
        const uint8_t* at = scanned + index;
        const bool wide = (at[0] & 0xf8) == 0x48;
        if (index + 10 <= available && wide && (at[1] & 0xf8) == 0xb8) {
            const auto value = stop_report::Value<uint64_t>(at + 2);
            if (Unusable(value)) addressesInCode.Add(value, offset + index);
            if (suspects.Has(value)) suspects.Use(offset + index);
        }
        if (index + 5 <= available && wide)
            for (int suspect = 0; suspect < suspects.count; ++suspect) {
                const int bit = LowBit(suspects.values[suspect]);
                const bool shift = at[1] == 0xc1 && (at[2] & 0xf8) == 0xe0 && at[3] == bit;
                const bool set = at[1] == 0x0f && at[2] == 0xba && (at[3] & 0xf8) == 0xe8 && at[4] == bit;
                if (shift || set) suspects.Use(offset + index);
            }
        if ((offset + index) % 8 == 0 && index + 8 <= available && suspects.dataUses < MostDataUses && suspects.Has(stop_report::Value<uint64_t>(at))) {
            ++suspects.dataUses;
            Line line;
            line.Text(" suspect in data");
            line.Hex(stop_report::Value<uint64_t>(at));
            line.Text(" at");
            line.Hex(offset + index);
            line.Write();
        }
    }
}

void ReportUnusableAddresses(const GuestImage& image, Suspects& suspects) {
    Line line;
    line.Text(" suspect addresses");
    for (int index = 0; index < suspects.count; ++index) line.Hex(suspects.values[index]);
    line.Write();
    uint64_t offset = image.low;
    while (offset < image.end) {
        const uint64_t left = image.end - offset;
        const size_t bytes = left < ScanBytes ? static_cast<size_t>(left) : ScanBytes;
        size_t available = left < sizeof(scanned) ? static_cast<size_t>(left) : sizeof(scanned);
        if (!ReadBytes(image.base + offset, scanned, available)) {
            available = bytes;
            if (!ReadBytes(image.base + offset, scanned, available)) break;
        }
        ScanBlock(suspects, offset, bytes, available);
        offset += bytes;
    }
    line.Text(" scanned");
    line.Hex(image.low);
    line.Text(" to");
    line.Hex(offset);
    line.Text(" of");
    line.Hex(image.end);
    line.Write();
    addressesInCode.Write("address in code");
    line.Text(" suspect uses");
    for (int index = 0; index < suspects.useCount; ++index) line.Hex(suspects.uses[index]);
    line.Write();
    for (int index = 0; index < suspects.useCount; ++index) WriteGuestRows(image, suspects.uses[index] - 512, suspects.uses[index] + 768);
}

void ReportStoppedCode(const uint64_t* registers, ModuleBaseOf moduleBase) {
    constexpr uint64_t Before = 2048;
    constexpr uint64_t After = 768;
    constexpr int StackRows = 40;
    constexpr int ObjectRows = 4;
    constexpr int MostObjects = 40;
    const auto* low = static_cast<const uint64_t*>(Find("rx_guest_image_low"));
    const auto* size = static_cast<const uint64_t*>(Find("rx_guest_image_size"));
    const auto* moduleStart = static_cast<const uint64_t*>(Find("rx_module_base"));
    if (low == nullptr || size == nullptr || moduleStart == nullptr) return;
    const GuestImage image{*moduleStart, *low, *low + *size < ModuleSpan ? *low + *size : ModuleSpan};
    uint64_t addresses[FrameReports];
    const int count = Frames(registers[Rbp], addresses, FrameReports);
    uint64_t value = 0;
    uint64_t word = 0;
    if (Read(registers[Rsp], word) && CodeOffset(moduleBase, word, value) && value > Before) WriteGuestRows(image, value - Before, value + After);
    for (int index = 0; index < count; ++index)
        if (CodeOffset(moduleBase, addresses[index], value) && value > Before) WriteGuestRows(image, value - Before, value + After);
    Suspects suspects;
    uint64_t objects[MostObjects];
    int objectCount = 0;
    const auto consider = [&](uint64_t candidate) {
        suspects.Add(candidate);
        if (candidate < 0x100000000 || candidate % 8 != 0 || objectCount == MostObjects) return;
        for (int index = 0; index < objectCount; ++index)
            if (objects[index] == candidate) return;
        if (Read(candidate, word)) objects[objectCount++] = candidate;
    };
    for (int index = 0; index < 16; ++index) consider(registers[index]);
    for (int index = 0; index < 4; ++index)
        if (Read(registers[Rdi] + index * 8, word)) consider(word);
    WriteWords("stack", registers[Rsp], StackRows);
    for (int index = 0; index < StackRows * 8; ++index)
        if (Read(registers[Rsp] + index * 8, word) && !CodeOffset(moduleBase, word, value)) consider(word);
    for (int index = 0; index < objectCount; ++index) WriteWords("memory", objects[index], ObjectRows);
    ReportUnusableAddresses(image, suspects);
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
    if (const uint64_t* registers = context()) {
        ReportGuest(registers, moduleBase);
        ReportStoppedCode(registers, moduleBase);
    }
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
int gameArrived = 0;
int gameReady = 0;
int gameReleased = 0;

struct Loaded {
    uint64_t begin;
    uint64_t end;
    const char* name;
};
constexpr int MostLoaded = 3000;
Loaded loadedImages[MostLoaded];
int loadedCount = 0;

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

uint64_t Now() {
    constexpr int UptimeRaw = 8;
    return clock_gettime_nsec_np(UptimeRaw);
}

template <typename Use>
void EachSegment(const uint8_t* header, Use&& use) {
    constexpr uint32_t SegmentCommand = 0x19;
    constexpr size_t HeaderBytes = 32;
    const uint32_t commands = stop_report::Value<uint32_t>(header + 16);
    const uint8_t* command = header + HeaderBytes;
    uint64_t slide = 0;
    for (uint32_t index = 0; index < commands; ++index, command += stop_report::Value<uint32_t>(command + 4)) {
        if (stop_report::Value<uint32_t>(command) != SegmentCommand) continue;
        const uint64_t address = stop_report::Value<uint64_t>(command + 24);
        if (stop_report::Same(reinterpret_cast<const char*>(command + 8), "__TEXT", 16)) slide = reinterpret_cast<uint64_t>(header) - address;
        use(address + slide, stop_report::Value<uint64_t>(command + 32), stop_report::Value<uint32_t>(command + 60));
    }
}

void ListLoaded() {
    constexpr uint32_t Executable = 4;
    int count = 0;
    const uint32_t images = _dyld_image_count();
    for (uint32_t index = 0; index < images && count < MostLoaded; ++index) {
        const uint8_t* header = _dyld_get_image_header(index);
        const char* name = _dyld_get_image_name(index);
        if (header == nullptr || name == nullptr) continue;
        EachSegment(header, [&](uint64_t address, uint64_t size, uint32_t protection) {
            if ((protection & Executable) != 0 && count < MostLoaded) loadedImages[count++] = {address, address + size, FileName(name)};
        });
    }
    loadedCount = count;
}

const Loaded* FindLoaded(uint64_t address) {
    static const Loaded* last = loadedImages;
    if (address >= last->begin && address < last->end) return last;
    for (int index = 0; index < loadedCount; ++index)
        if (address >= loadedImages[index].begin && address < loadedImages[index].end) return last = &loadedImages[index];
    return nullptr;
}

void WritePlace(Line& line, const Loaded* image, uint64_t address) {
    if (image == nullptr) {
        line.Hex(address);
        return;
    }
    line.Text(" ");
    line.Text(image->name);
    line.Text("+0x");
    line.Digits(address - image->begin, 16);
}

constexpr size_t PageGroupBytes = size_t{1} << 20;
constexpr size_t SignatureHashBytes = size_t{64} << 10;
uint8_t signatureBuffer[PageGroupBytes + SignatureHashBytes];

stop_report::SignatureResult CheckFileSignature(const char* path) {
    const int file = open(path, 0);
    if (file < 0) {
        stop_report::SignatureResult result;
        result.failure = "cannot open the file";
        return result;
    }
    const auto read = [file](uint64_t offset, uint8_t* target, size_t bytes) {
        for (size_t done = 0; done < bytes;) {
            const long count = pread(file, target + done, bytes - done, static_cast<long long>(offset + done));
            if (count <= 0) return false;
            done += static_cast<size_t>(count);
        }
        return true;
    };
    const auto hash = [](const uint8_t* data, size_t bytes, uint8_t* found) { CC_SHA256(data, static_cast<unsigned int>(bytes), found); };
    const auto result = stop_report::CheckSignature(signatureBuffer, sizeof(signatureBuffer), read, hash);
    close(file);
    return result;
}

void WriteSignature(const char* path, const stop_report::SignatureResult& result) {
    Line line;
    line.Text(" signature of ");
    line.Text(FileName(path));
    if (result.failure != nullptr) {
        line.Text(" not checked: ");
        line.Text(result.failure);
    }
    line.Text(" pages");
    line.Decimal(result.pages);
    line.Text(" of");
    line.Decimal(result.pageBytes);
    line.Text(" covering");
    line.Hex(result.covered);
    line.Text(" signature at");
    line.Hex(result.signatureOffset);
    line.Text(" executable");
    line.Hex(result.executableBytes);
    line.Text(" flags");
    line.Hex(result.flags);
    line.Text(" different pages");
    line.Decimal(result.different);
    for (uint64_t index = 0; index < result.different && index < stop_report::SignatureResult::MostOffsets; ++index) line.Hex(result.offsets[index]);
    line.Write();
}

bool Contains(const char* text, const char* part) {
    for (; *text != 0; ++text) {
        size_t index = 0;
        while (part[index] != 0 && text[index] == part[index]) ++index;
        if (part[index] == 0) return true;
    }
    return false;
}

bool AppLibrary(const char* path, const uint8_t* header) {
    Dl_info own{};
    if (dladdr(reinterpret_cast<const void*>(&AppLibrary), &own) != 0 && own.dli_fbase == header) return false;
    return !stop_report::Same(path, "/usr/", 5) && !stop_report::Same(path, "/System/", 8) && !Contains(path, "/preboot/") && !Contains(path, "/LiveContainer.app/");
}

template <typename Use>
void EachAppLibrary(Use&& use) {
    const uint32_t images = _dyld_image_count();
    for (uint32_t index = 0; index < images; ++index) {
        const uint8_t* header = _dyld_get_image_header(index);
        const char* path = _dyld_get_image_name(index);
        if (header != nullptr && path != nullptr && AppLibrary(path, header)) use(path, header);
    }
}

void CheckSignatures(const char* game) {
    Line line;
    unsigned int flags = 0;
    if (csops(getpid(), 0, &flags, sizeof(flags)) == 0) {
        line.Text(" app signing flags");
        line.Hex(flags);
        line.Write();
    }
    uint64_t libraries = 0;
    EachAppLibrary([&](const char* path, const uint8_t*) {
        if (FileName(path)[0] == 0 || stop_report::Same(path, game, 4096)) return;
        const auto result = CheckFileSignature(path);
        ++libraries;
        if (result.failure != nullptr || result.different != 0) WriteSignature(path, result);
    });
    line.Text(" other libraries checked");
    line.Decimal(libraries);
    line.Write();
    WriteSignature(game, CheckFileSignature(game));
}

void ReadCodePages(const uint8_t* header) {
    constexpr uint32_t Executable = 4;
    constexpr uint64_t GroupBytes = uint64_t{4} << 20;
    EachSegment(header, [&](uint64_t address, uint64_t size, uint32_t protection) {
        if ((protection & Executable) == 0) return;
        Line line;
        for (uint64_t offset = 0; offset < size; offset += PageBytes) {
            if (offset % GroupBytes == 0) {
                line.Text(" reading game code");
                line.Hex(offset);
                line.Write();
            }
            static_cast<void>(*reinterpret_cast<const volatile uint8_t*>(address + offset));
        }
        line.Text(" game code read, bytes");
        line.Hex(size);
        line.Write();
    });
}

struct Callers {
    static constexpr int Words = 128;
    static constexpr int Most = 6;

    uint64_t values[Most];
    int count = 0;
    uint64_t top = 0;

    Callers(uint64_t base, uint64_t stack) {
        uint64_t words[Words];
        uintptr_t copied = 0;
        const bool whole = vm_read_overwrite(mach_task_self_, stack, sizeof(words), reinterpret_cast<uintptr_t>(words), &copied) == 0 && copied == sizeof(words);
        for (int index = 0; index < Words && count < Most; ++index) {
            if (!whole && !Read(stack + index * 8, words[index])) break;
            if (index == 0) top = words[0];
            if (words[index] - base < ModuleSpan) values[count++] = words[index] - base;
        }
    }
};

void WriteGuestCode(uint64_t base, const Callers& callers) {
    constexpr uint64_t BlockBytes = 512;
    constexpr uint64_t RowBytes = 256;
    constexpr int MostBlocks = 1000;
    static uint8_t written[ModuleSpan / BlockBytes / 8];
    static int blocks = 0;
    for (int index = 0; index < callers.count && blocks < MostBlocks; ++index) {
        const uint64_t block = callers.values[index] / BlockBytes;
        if ((written[block / 8] >> (block % 8) & 1) != 0) continue;
        written[block / 8] = static_cast<uint8_t>(written[block / 8] | 1u << (block % 8));
        ++blocks;
        uint8_t code[BlockBytes];
        uintptr_t copied = 0;
        if (vm_read_overwrite(mach_task_self_, base + block * BlockBytes, BlockBytes, reinterpret_cast<uintptr_t>(code), &copied) != 0 || copied != BlockBytes) continue;
        for (uint64_t row = 0; row < BlockBytes; row += RowBytes) {
            Line line;
            line.Text(" code");
            line.Hex(block * BlockBytes + row);
            line.Text(" ");
            for (uint64_t at = 0; at < RowBytes; ++at) {
                line.Digits(code[row + at] >> 4, 16);
                line.Digits(code[row + at] & 15, 16);
            }
            line.Write();
        }
    }
}

void Follow(uint64_t base) {
    constexpr uint64_t Duration = 4000000000;
    constexpr uint64_t Quiet = 1000000;
    constexpr uint64_t MemoryEvery = 20000000;
    constexpr int MostLines = 20000;
    const uint64_t began = Now();
    uint64_t lastWord = 0;
    uint64_t lastLine = 0;
    uint64_t lastMemory = 0;
    const Loaded* lastImage = nullptr;
    int lines = 0;
    for (uint64_t now = began; now - began < Duration && lines < MostLines; now = Now()) {
        if (__atomic_load_n(&reporting, __ATOMIC_ACQUIRE) != 0) return;
        Line line;
        if (now - lastMemory >= MemoryEvery) {
            lastMemory = now;
            line.Text(" us");
            line.Decimal((now - began) / 1000);
            WriteMemory(line);
            line.Write();
        }
        ThreadState state;
        if (!state.Get(gamePort)) {
            usleep(100);
            continue;
        }
        const Callers callers(base, gameContext[Rsp]);
        const uint64_t code = state.Code() & AddressMask;
        const Loaded* image = FindLoaded(code);
        if (callers.top == lastWord && image == lastImage && now - lastLine < Quiet) continue;
        const bool moved = callers.top != lastWord;
        lastWord = callers.top;
        lastImage = image;
        lastLine = now;
        ++lines;
        line.Text(" us");
        line.Decimal((now - began) / 1000);
        WritePlace(line, image, code);
        line.Text(" from");
        const uint64_t link = state.Link() & AddressMask;
        WritePlace(line, FindLoaded(link), link);
        line.Text(" game code");
        for (int index = 0; index < callers.count; ++index) line.Hex(callers.values[index]);
        line.Text(" rax");
        line.Hex(gameContext[0]);
        line.Text(" rdi");
        line.Hex(gameContext[Rdi]);
        line.Write();
        if (moved) WriteGuestCode(base, callers);
    }
}

void WaitForArrival() {
    for (int wait = 0; wait < 120000 && __atomic_load_n(&gameArrived, __ATOMIC_ACQUIRE) == 0; ++wait) usleep(5000);
}

void RedirectExits();

void* Watch(void*) {
    Line line;
    line.Text(" waiting for the game,");
    WriteMemory(line);
    line.Write();
    WaitForArrival();
    if (__atomic_load_n(&gameArrived, __ATOMIC_ACQUIRE) == 0) return nullptr;
    RedirectExits();
    Dl_info game{};
    const void* symbol = Find("rx_guest_image_low");
    if (symbol != nullptr && dladdr(symbol, &game) != 0) {
        if (Thorough) {
            CheckSignatures(game.dli_fname);
            ReadCodePages(static_cast<const uint8_t*>(game.dli_fbase));
        }
    }
    ListLoaded();
    const bool ready = __atomic_load_n(&gameReady, __ATOMIC_ACQUIRE) != 0;
    const auto* base = static_cast<const uint64_t*>(Find("rx_module_base"));
    line.Text(" the game may run");
    line.Write();
    __atomic_store_n(&gameReleased, 1, __ATOMIC_RELEASE);
    if (Thorough && ready && base != nullptr) Follow(*base);
    const uint64_t began = Now();
    constexpr uint64_t Second = 1000000000;
    for (uint64_t seconds = 0; seconds < 600; seconds = (Now() - began) / Second) {
        if (__atomic_load_n(&reporting, __ATOMIC_ACQUIRE) != 0) break;
        Beat(seconds * 1000);
        usleep(seconds < 30 ? 1000000 : 5000000);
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
        __atomic_store_n(&gameArrived, 1, __ATOMIC_RELEASE);
        Line line;
        line.Text(" the game's first thread starts, stack KB");
        line.Decimal(bytes >> 10);
        line.Text(gameContext != nullptr ? "" : " without a context");
        line.Write();
        for (int wait = 0; wait < 60000 && __atomic_load_n(&gameReleased, __ATOMIC_ACQUIRE) == 0; ++wait) usleep(1000);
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

void WriteExit(int code, const uint64_t frame) {
    if (BeginReport()) {
        Line line;
        line.Text(" the process ends itself with code");
        line.Decimal(static_cast<uint64_t>(static_cast<unsigned int>(code)));
        WriteThreadName(line);
        line.Write();
        uint64_t addresses[FrameReports];
        const int count = Frames(frame, addresses, FrameReports);
        line.Text(" native frames");
        for (int index = 0; index < count && index < 12; ++index) WriteCode(line, addresses[index]);
        line.Write();
        ReportCurrentGuest();
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
    }
}

[[noreturn]] void ReportedExit(int code) {
    WriteExit(code, reinterpret_cast<uint64_t>(__builtin_frame_address(0)));
    _Exit(code);
}

[[noreturn]] void ReportedFullExit(int code) {
    WriteExit(code, reinterpret_cast<uint64_t>(__builtin_frame_address(0)));
    exit(code);
}

int ReportedProtect(void* address, size_t size, int protection) {
    constexpr int MostLines = 3000;
    static int lines = 0;
    const int result = mprotect(address, size, protection);
    if (__atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED) >= MostLines) return result;
    const int error = *__error();
    Line line;
    line.Text(" protected");
    line.Hex(reinterpret_cast<uint64_t>(address));
    line.Text(" size");
    line.Hex(size);
    line.Text(" as");
    line.Decimal(static_cast<uint64_t>(static_cast<unsigned int>(protection)));
    line.Text(result == 0 ? " done" : " failed, error");
    if (result != 0) line.Decimal(static_cast<uint64_t>(static_cast<unsigned int>(error)));
    line.Write();
    *__error() = error;
    return result;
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

void RedirectExits() {
    int changed = 0;
    int libraries = 0;
    EachAppLibrary([&](const char*, const uint8_t* header) {
        const int before = changed;
        changed += stop_report::RebindImport(header, "__Exit", reinterpret_cast<uint64_t>(ReportedExit), WritePointer);
        changed += stop_report::RebindImport(header, "__exit", reinterpret_cast<uint64_t>(ReportedExit), WritePointer);
        changed += stop_report::RebindImport(header, "_exit", reinterpret_cast<uint64_t>(ReportedFullExit), WritePointer);
        if (changed != before) ++libraries;
    });
    Line line;
    line.Text(" exits redirected");
    line.Decimal(static_cast<uint64_t>(changed));
    line.Text(" in libraries");
    line.Decimal(static_cast<uint64_t>(libraries));
    line.Write();
}

void Prepare() {
    constexpr const char* Kernel = "EnterGuestMainStack_nid_no_patch";
    constexpr const char* Runtime = "LibcRunEndFlush_nid_no_patch";
    Line line;
    line.Text(" version 7");
    line.Write();
    Redirect(Kernel, "_pthread_create", reinterpret_cast<const void*>(CreateThread));
    Redirect(Kernel, "_pthread_attr_setstacksize", reinterpret_cast<const void*>(LargerStack));
    Redirect(Kernel, "__Exit", reinterpret_cast<const void*>(ReportedExit));
    Redirect(Runtime, "__Exit", reinterpret_cast<const void*>(ReportedExit));
    Redirect(Runtime, "__exit", reinterpret_cast<const void*>(ReportedExit));
    Redirect(Runtime, "_mprotect", reinterpret_cast<const void*>(ReportedProtect));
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
