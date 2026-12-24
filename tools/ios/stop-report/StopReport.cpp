#include <stddef.h>
#include <stdint.h>

#ifdef __APPLE__
extern "C" {
extern unsigned int mach_task_self_;
int vm_read_overwrite(unsigned int task, uintptr_t address, uintptr_t size, uintptr_t data, uintptr_t* copied);
int mach_vm_region(unsigned int task, uint64_t* address, uint64_t* size, int flavor, int* info, unsigned int* count, unsigned int* object);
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
constexpr uint64_t HighStart = 0x8000000000;
constexpr uint64_t HighEnd = 0x10000000000;
constexpr uint64_t PageMask = 0x3fff;
constexpr int HighValues = 128;
constexpr int HighOffsets = 6;
constexpr size_t ScanBytes = 1 << 16;
constexpr size_t ScanOverlap = 16;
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

bool ReadBytes(uint64_t address, void* data, size_t size) {
    uintptr_t copied = 0;
#ifdef __APPLE__
    const int result = vm_read_overwrite(mach_task_self_, address, size, reinterpret_cast<uintptr_t>(data), &copied);
#else
    const int result = StopReportRead(address, size, reinterpret_cast<uintptr_t>(data), &copied);
#endif
    return result == 0 && copied == size;
}

bool Read(uint64_t address, uint64_t& value) {
    return ReadBytes(address, &value, sizeof(value));
}

struct HighTable {
    struct Entry {
        uint64_t value;
        uint64_t count;
        uint64_t offsets[HighOffsets];
    };
    Entry entries[HighValues];
    int size;
    uint64_t missed;

    void Add(uint64_t value, uint64_t offset) {
        int index = 0;
        while (index < size && entries[index].value != value) ++index;
        if (index == size) {
            if (size == HighValues) {
                ++missed;
                return;
            }
            entries[size++] = Entry{value, 0, {}};
        }
        Entry& entry = entries[index];
        if (entry.count < HighOffsets) entry.offsets[entry.count] = offset;
        ++entry.count;
    }

    void Write(const char* kind) const {
        Line line;
        for (int index = 0; index < size; ++index) {
            const Entry& entry = entries[index];
            line.Text("stop-report: ");
            line.Text(kind);
            line.Text(" ");
            line.Hex(entry.value);
            line.Text(" count ");
            line.Hex(entry.count);
            line.Text(" at");
            for (uint64_t shown = 0; shown < entry.count && shown < HighOffsets; ++shown) {
                line.Text(" ");
                line.Hex(entry.offsets[shown]);
            }
            line.Write();
        }
        line.Text("stop-report: ");
        line.Text(kind);
        line.Text(" values ");
        line.Hex(static_cast<uint64_t>(size));
        line.Text(" not listed ");
        line.Hex(missed);
        line.Write();
    }
};

HighTable immediates;
HighTable shifted;
HighTable words;
uint8_t scan[ScanBytes + ScanOverlap];

bool High(uint64_t value) {
    return value >= HighStart && value <= HighEnd && (value & PageMask) == 0;
}

template <typename T>
T Unaligned(const uint8_t* bytes) {
    uint64_t value = 0;
    for (size_t index = 0; index < sizeof(T); ++index) value |= static_cast<uint64_t>(bytes[index]) << (index * 8);
    return static_cast<T>(value);
}

void ScanBlock(uint64_t offset, size_t size, size_t available) {
    for (size_t index = 0; index < size; ++index) {
        const uint8_t* at = scan + index;
        if ((offset + index) % 8 == 0 && index + 8 <= available && High(Unaligned<uint64_t>(at))) words.Add(Unaligned<uint64_t>(at), offset + index);
        if (index + 10 <= available && (at[0] == 0x48 || at[0] == 0x49) && (at[1] & 0xf8) == 0xb8) {
            const uint64_t value = Unaligned<uint64_t>(at + 2);
            if (High(value) || High(0 - value)) immediates.Add(value, offset + index);
        }
        if (index + 9 <= available && (at[0] & 0xf8) == 0xb8 && (at[5] == 0x48 || at[5] == 0x49) && at[6] == 0xc1 && at[7] == (0xe0 | (at[0] & 7)) && at[8] < 64) {
            const uint64_t value = static_cast<uint64_t>(Unaligned<uint32_t>(at + 1)) << at[8];
            if (High(value)) shifted.Add(value, offset + index);
        }
    }
}

void ReportHighAddresses(uint64_t base) {
    const auto low = static_cast<const uint64_t*>(Find("rx_guest_image_low"));
    const auto size = static_cast<const uint64_t*>(Find("rx_guest_image_size"));
    const uint64_t start = low != nullptr ? *low : 0x400000;
    const uint64_t end = start + (size != nullptr ? *size : ModuleSpan);
    uint64_t offset = start;
    while (offset < end) {
        const size_t bytes = end - offset < ScanBytes ? static_cast<size_t>(end - offset) : ScanBytes;
        size_t available = end - offset < sizeof(scan) ? static_cast<size_t>(end - offset) : sizeof(scan);
        if (!ReadBytes(base + offset, scan, available)) {
            available = bytes;
            if (!ReadBytes(base + offset, scan, available)) break;
        }
        ScanBlock(offset, bytes, available);
        offset += bytes;
    }
    Line line;
    line.Text("stop-report: scanned the game image from ");
    line.Hex(start);
    line.Text(" to ");
    line.Hex(offset);
    line.Text(" of ");
    line.Hex(end);
    line.Write();
    immediates.Write("address in code");
    shifted.Write("shifted address in code");
    words.Write("address in data");
}

#ifdef __APPLE__
void ReportHostSpace() {
    constexpr uint64_t Shown = uint64_t{1} << 30;
    constexpr int BasicInfo = 9;
    const auto show = [](const char* kind, uint64_t begin, uint64_t end, int protection, int maximum) {
        Line line;
        line.Text("stop-report: host ");
        line.Text(kind);
        line.Text(" ");
        line.Hex(begin);
        line.Text(" to ");
        line.Hex(end);
        line.Text(" protection ");
        line.Hex(static_cast<uint64_t>(protection));
        line.Text(" of ");
        line.Hex(static_cast<uint64_t>(maximum));
        line.Write();
    };
    uint64_t cursor = 0;
    for (int count = 0; count < 200000; ++count) {
        uint64_t address = cursor;
        uint64_t size = 0;
        int info[BasicInfo] = {};
        unsigned int words = BasicInfo;
        unsigned int object = 0;
        if (mach_vm_region(mach_task_self_, &address, &size, BasicInfo, info, &words, &object) != 0 || size == 0) break;
        if (address > cursor && address - cursor >= Shown) show("free", cursor, address, 0, 0);
        if (size >= Shown) show("used", address, address + size, info[0], info[1]);
        cursor = address + size;
    }
    show("last region end", cursor, cursor, 0, 0);
}
#endif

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
    uint64_t codeBase = 0;
    for (int index = 0; index < StackWords && found < StackReports; ++index) {
        uint64_t value = 0;
        if (!Read(registers[Rsp] + index * 8, word)) break;
        if (!offset(word, value)) continue;
        if (codeBase == 0) codeBase = word - value;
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
    if (codeBase != 0) ReportHighAddresses(codeBase);
#ifdef __APPLE__
    ReportHostSpace();
#endif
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
