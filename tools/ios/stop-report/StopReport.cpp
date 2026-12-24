#include <stddef.h>
#include <stdint.h>

#ifdef __APPLE__
extern "C" {
extern unsigned int mach_task_self_;
int vm_read_overwrite(unsigned int task, uintptr_t address, uintptr_t size, uintptr_t data, uintptr_t* copied);
void* dlsym(void* handle, const char* name);
int setenv(const char* name, const char* value, int overwrite);
void (*signal(int number, void (*handler)(int)))(int);
int raise(int number);
long write(int descriptor, const void* bytes, size_t size);
}
#else
#include <dlfcn.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>
extern "C" int StopReportRead(uintptr_t address, uintptr_t size, uintptr_t data, uintptr_t* copied);
#endif

namespace {

using Handler = void (*)(int);
using CurrentContext = const uint64_t* (*)();
using ModuleBaseOf = uint64_t (*)(uint64_t);

constexpr int AbortSignal = 6;
constexpr uint64_t ModuleSpan = 0x20000000;
constexpr int StackWords = 512;
constexpr int StackReports = 24;
constexpr int FrameReports = 16;
constexpr const char* RegisterNames[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
constexpr int Rsp = 4;
constexpr int Rbp = 5;
constexpr int Rdi = 7;

Handler previous = nullptr;
bool reported = false;

struct Line {
    char text[640];
    size_t size = 0;

    void Text(const char* value) {
        while (*value != 0 && size < sizeof(text) - 1) text[size++] = *value++;
    }

    void Hex(uint64_t value) {
        Text("0x");
        char digits[16];
        int count = 0;
        do {
            digits[count++] = "0123456789abcdef"[value & 15];
            value >>= 4;
        } while (value != 0);
        while (count > 0 && size < sizeof(text) - 1) text[size++] = digits[--count];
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

void Report() {
    const auto context = reinterpret_cast<CurrentContext>(Find("_ZN2rx14CurrentContextEv"));
    const auto moduleBase = reinterpret_cast<ModuleBaseOf>(Find("_ZN2rx12ModuleBaseOfEy"));
    if (context == nullptr || moduleBase == nullptr) return;
    const uint64_t* registers = context();
    if (registers == nullptr) return;
    const auto offset = [&](uint64_t address, uint64_t& value) {
        const uint64_t base = moduleBase(address);
        value = address - base;
        return base != 0 && value < ModuleSpan;
    };
    Line line;
    line.Text("stop-report: guest registers at the last library call");
    line.Write();
    for (int index = 0; index < 16; ++index) {
        line.Text(index % 4 == 0 ? "stop-report:  " : "  ");
        line.Text(RegisterNames[index]);
        line.Text(" ");
        line.Hex(registers[index]);
        if (index % 4 == 3) line.Write();
    }
    uint64_t word = 0;
    line.Text("stop-report: values at rdi");
    for (int index = 0; index < 4; ++index) {
        line.Text(" ");
        if (Read(registers[Rdi] + index * 8, word)) line.Hex(word);
        else line.Text("unreadable");
    }
    line.Write();
    line.Text("stop-report: code addresses on the stack");
    int found = 0;
    for (int index = 0; index < StackWords && found < StackReports; ++index) {
        uint64_t value = 0;
        if (!Read(registers[Rsp] + index * 8, word)) break;
        if (!offset(word, value)) continue;
        line.Text(" ");
        line.Hex(value);
        ++found;
    }
    line.Write();
    line.Text("stop-report: frame chain");
    uint64_t frame = registers[Rbp];
    for (int index = 0; index < FrameReports; ++index) {
        uint64_t next = 0;
        uint64_t value = 0;
        if (frame == 0 || (frame & 7) != 0 || !Read(frame, next) || !Read(frame + 8, word) || !offset(word, value)) break;
        line.Text(" ");
        line.Hex(value);
        if (next <= frame) break;
        frame = next;
    }
    line.Write();
}

void OnAbort(int number) {
    if (!reported) {
        reported = true;
        Report();
    }
    if (previous != nullptr && reinterpret_cast<intptr_t>(previous) > 1) {
        previous(number);
        return;
    }
    signal(number, nullptr);
    raise(number);
}

struct Install {
    Install() {
        setenv("APS5_TRACE_MEMORY", "1", 1);
        previous = signal(AbortSignal, OnAbort);
        if (reinterpret_cast<intptr_t>(previous) == -1) previous = nullptr;
    }
} install;

}
