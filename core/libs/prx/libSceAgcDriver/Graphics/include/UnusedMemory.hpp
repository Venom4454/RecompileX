#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_UNUSEDMEMORY_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_UNUSEDMEMORY_HPP

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace AgcDriver::Graphics {

inline constexpr std::uint64_t UnusedMemoryMarginBytes = 65536;
inline constexpr std::uint64_t UnusedMemoryOverlapBytes = UnusedMemoryMarginBytes / 2;

struct UnusedMemoryCounts {
    std::uint64_t unusedBytes = 0;
    std::uint64_t spans = 0;
    std::uint64_t probedBytes = 0;
    std::uint64_t foundUnusedBytes = 0;
    std::uint64_t writtenBytes = 0;
    std::uint64_t writtenChanges = 0;
    std::uint64_t accessedBytes = 0;
    std::uint64_t accessedChanges = 0;
    std::uint64_t unwatchedBytes = 0;
    std::uint64_t zeroBytes = 0;
    std::uint64_t releasedBytes = 0;
    std::uint64_t returnedBytes = 0;
    std::uint64_t returnedChanges = 0;
    std::uint64_t asideBytes = 0;
    std::uint64_t asideSpans = 0;
    std::uint64_t setAsideBytes = 0;
    std::uint64_t setAsideChanges = 0;
    std::uint64_t asideReads = 0;
    std::uint64_t asideUntouchedBytes = 0;
    double footprintFellMib = 0.0;
};

void SetUnusedMemory(std::uint64_t fromBytes, std::uint64_t cellBytes = 0);
bool UnusedMemoryActive();
bool UnusedMemorySettled();
void ClassifyUnusedMemory();
void SettleUnusedMemory();
bool OverlapsUnusedMemory(std::uint64_t address, std::uint64_t bytes);
bool TakeMemoryIntoUse(std::uint64_t address, std::uint64_t bytes, const char* user);
using MemorySpans = std::vector<std::pair<std::uint64_t, std::uint64_t>>;

std::uint64_t SetMemoryAside(MemorySpans spans, const std::function<void()>& finishGpuWork, std::uint64_t leastBytes = std::uint64_t{64} << 20u);
bool TakeReadMemoryIntoUse(std::uint64_t address, std::uint64_t bytes);
std::uint64_t ReturnEmptyMemory(const std::function<void()>& finishGpuWork, std::uint64_t leastBytes = std::uint64_t{16} << 20u);
UnusedMemoryCounts UnusedMemoryTotals();

}

#endif
