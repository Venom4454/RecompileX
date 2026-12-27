#if defined(__APPLE__) && defined(__aarch64__)
#include "prx/libc/include/specifics/macos/GuestFaultCopy.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <sys/ucontext.h>

extern "C" {
std::uint64_t GuestFaultCopyBytes(void* destination, const void* source, std::size_t bytes);
extern const char GuestFaultCopyEnd[];
}

__asm__(
    ".text\n"
    ".p2align 4\n"
    ".private_extern _GuestFaultCopyBytes\n"
    ".globl _GuestFaultCopyBytes\n"
    "_GuestFaultCopyBytes:\n"
    "    mov x8, x0\n"
    "    lsr x9, x2, #5\n"
    "    cbz x9, 2f\n"
    "1:\n"
    "    ldp q0, q1, [x1], #32\n"
    "    stp q0, q1, [x8], #32\n"
    "    subs x9, x9, #1\n"
    "    b.ne 1b\n"
    "2:\n"
    "    tbz x2, #4, 3f\n"
    "    ldr q0, [x1], #16\n"
    "    str q0, [x8], #16\n"
    "3:\n"
    "    tbz x2, #3, 4f\n"
    "    ldr x9, [x1], #8\n"
    "    str x9, [x8], #8\n"
    "4:\n"
    "    tbz x2, #2, 5f\n"
    "    ldr w9, [x1], #4\n"
    "    str w9, [x8], #4\n"
    "5:\n"
    "    tbz x2, #1, 6f\n"
    "    ldrh w9, [x1], #2\n"
    "    strh w9, [x8], #2\n"
    "6:\n"
    "    tbz x2, #0, 7f\n"
    "    ldrb w9, [x1]\n"
    "    strb w9, [x8]\n"
    "7:\n"
    "    mov x0, #0\n"
    "    ret\n"
    ".private_extern _GuestFaultCopyEnd\n"
    ".globl _GuestFaultCopyEnd\n"
    ".alt_entry _GuestFaultCopyEnd\n"
    "_GuestFaultCopyEnd:\n"
    "    mov x0, #1\n"
    "    ret\n");

namespace {

constexpr int CopySignals[] = {SIGSEGV, SIGBUS};
constexpr std::size_t SignalCount = std::size(CopySignals);
constexpr unsigned SegvSlot = 1u << 0;
constexpr unsigned AllSlots = (1u << SignalCount) - 1;

struct sigaction g_previous[2][SignalCount]{};
std::atomic<int> g_active{0};
std::atomic<bool> g_ready{false};
std::atomic_flag g_installing = ATOMIC_FLAG_INIT;

void Chain(int signal, siginfo_t* info, void* context) {
    const auto slot = static_cast<std::size_t>(signal == SIGBUS ? 1 : 0);
    const struct sigaction previous = g_previous[g_active.load(std::memory_order_acquire)][slot];
    if ((previous.sa_flags & SA_SIGINFO) != 0 && previous.sa_sigaction != nullptr) {
        previous.sa_sigaction(signal, info, context);
        return;
    }
    if (previous.sa_handler != SIG_DFL && previous.sa_handler != SIG_IGN && previous.sa_handler != nullptr) {
        previous.sa_handler(signal);
        return;
    }
    if (info != nullptr && info->si_code <= 0 && previous.sa_handler == SIG_IGN) return;
    ::signal(signal, SIG_DFL);
    if (info != nullptr && info->si_code <= 0) ::raise(signal);
}

void OnCopyFault(int signal, siginfo_t* info, void* context) {
    if (GuestFaultCopy::Resume(info, context)) return;
    Chain(signal, info, context);
}

bool InstallSlots(unsigned slots) {
    const int active = g_active.load(std::memory_order_relaxed);
    const int next = 1 - active;
    struct sigaction current[SignalCount]{};
    bool installed = true;
    for (std::size_t slot = 0; slot < SignalCount; ++slot) {
        if (sigaction(CopySignals[slot], nullptr, &current[slot]) != 0) return false;
        const bool kept = (slots & (1u << slot)) == 0 || ((current[slot].sa_flags & SA_SIGINFO) != 0 && current[slot].sa_sigaction == OnCopyFault);
        installed = installed && kept;
        g_previous[next][slot] = kept ? g_previous[active][slot] : current[slot];
    }
    if (installed) return true;
    g_active.store(next, std::memory_order_release);
    for (std::size_t slot = 0; slot < SignalCount; ++slot) {
        if ((slots & (1u << slot)) == 0) continue;
        struct sigaction action{};
        action.sa_sigaction = OnCopyFault;
        action.sa_flags = SA_SIGINFO | SA_RESTART | (g_previous[next][slot].sa_flags & SA_ONSTACK);
        action.sa_mask = g_previous[next][slot].sa_mask;
        if (sigaction(CopySignals[slot], &action, nullptr) != 0) return false;
    }
    return true;
}

bool Install(unsigned slots) {
    if (g_installing.test_and_set(std::memory_order_acquire)) return false;
    const bool installed = InstallSlots(slots);
    g_installing.clear(std::memory_order_release);
    return installed;
}

}

namespace GuestFaultCopy {

bool Ready() {
    static const bool ready = [] {
        const bool installed = std::getenv("APS5_GUEST_COPY_SYSCALL") == nullptr && Install(AllSlots);
        g_ready.store(installed, std::memory_order_release);
        return installed;
    }();
    return ready;
}

void Reinstall() {
    if (g_ready.load(std::memory_order_acquire)) static_cast<void>(Install(SegvSlot));
}

bool Copy(void* destination, const void* source, std::size_t bytes) {
    return GuestFaultCopyBytes(destination, source, bytes) == 0;
}

bool Resume(const siginfo_t* info, void* context) {
    if (info == nullptr || context == nullptr || info->si_code >= SI_USER) return false;
    auto* machine = static_cast<ucontext_t*>(context)->uc_mcontext;
    if (machine == nullptr) return false;
    const auto first = reinterpret_cast<std::uintptr_t>(&GuestFaultCopyBytes);
    const auto end = reinterpret_cast<std::uintptr_t>(GuestFaultCopyEnd);
    if (machine->__ss.__pc < first || machine->__ss.__pc >= end) return false;
    machine->__ss.__pc = end;
    return true;
}

}
#endif
