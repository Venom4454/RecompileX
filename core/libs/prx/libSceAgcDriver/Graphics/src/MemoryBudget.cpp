#include "prx/libSceAgcDriver/Graphics/include/MemoryBudget.hpp"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>

#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#include <mach/mach.h>
#include <os/proc.h>
#endif
#endif

namespace AgcDriver::Graphics {

DeviceLocalBudgetCap ParseDeviceLocalBudgetCap(const char* text) {
    if (text == nullptr || *text == '\0') return {};
    constexpr auto Largest = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t mebibytes = 0;
    bool saturated = false;
    for (const char* digit = text; *digit != '\0'; ++digit) {
        if (*digit < '0' || *digit > '9') return {0, true};
        const auto value = static_cast<std::uint64_t>(*digit - '0');
        if (mebibytes > (Largest - value) / 10u) {
            saturated = true;
        } else {
            mebibytes = mebibytes * 10u + value;
        }
    }
    if (saturated || mebibytes > Largest >> 20u) return {Largest, false};
    return {mebibytes << 20u, false};
}

std::uint64_t DeviceLocalBudgetCapBytes() {
    static const std::uint64_t bytes = [] {
        const char* text = std::getenv("APS5_DEVICE_LOCAL_BUDGET_MIB");
        const auto cap = ParseDeviceLocalBudgetCap(text);
        if (cap.invalid) std::fprintf(stderr, "[gpu] APS5_DEVICE_LOCAL_BUDGET_MIB=%s is not a whole number of MiB; the device-local budget is not capped\n", text);
        return cap.bytes;
    }();
    return bytes;
}

void CapDeviceLocalBudget(const VkPhysicalDeviceMemoryProperties& memory, VkPhysicalDeviceMemoryBudgetPropertiesEXT& reported, std::uint64_t cap) {
    if (cap == 0) return;
    for (std::uint32_t heap = 0; heap < std::min<std::uint32_t>(memory.memoryHeapCount, VK_MAX_MEMORY_HEAPS); ++heap) {
        if ((memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0) continue;
        if (reported.heapBudget[heap] != 0) {
            reported.heapBudget[heap] = std::min<VkDeviceSize>(reported.heapBudget[heap], cap);
        } else if (memory.memoryHeaps[heap].size > cap) {
            reported.heapBudget[heap] = cap;
        }
    }
}

namespace {

constexpr std::uint64_t NoOverride = std::numeric_limits<std::uint64_t>::max();
std::atomic<std::uint64_t> processMemoryLeftForTest{NoOverride};

#if defined(__APPLE__) && TARGET_OS_IPHONE
std::uint64_t deviceMemoryLeft() {
    constexpr std::uint64_t SystemReserve = 512ull << 20u;
    const auto free = DeviceMemoryFree();
    if (!free) return NoOverride;
    return *free > SystemReserve ? *free - SystemReserve : 1;
}
#endif

}

std::optional<std::uint64_t> DeviceMemoryFree() {
#if defined(__APPLE__) && TARGET_OS_IPHONE
    static const auto host = mach_host_self();
    vm_statistics64_data_t pages{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&pages), &count) != KERN_SUCCESS) return std::nullopt;
    return (std::uint64_t{pages.free_count} + pages.external_page_count) * vm_kernel_page_size;
#else
    return std::nullopt;
#endif
}

void OverrideProcessMemoryLeftForTest(std::optional<std::uint64_t> left) {
    processMemoryLeftForTest.store(left.value_or(NoOverride), std::memory_order_relaxed);
}

std::optional<std::uint64_t> ProcessMemoryLeft() {
    if (const auto left = processMemoryLeftForTest.load(std::memory_order_relaxed); left != NoOverride) return left;
#if defined(__APPLE__) && TARGET_OS_IPHONE
    if (const std::uint64_t left = os_proc_available_memory(); left != 0) return std::min(left, deviceMemoryLeft());
#endif
    return std::nullopt;
}

bool ProcessMemoryLimited() {
    static const bool limited = ProcessMemoryLeft().has_value();
    return limited;
}

void LimitBudgetToProcess(const VkPhysicalDeviceMemoryProperties& memory, VkPhysicalDeviceMemoryBudgetPropertiesEXT& reported, std::optional<std::uint64_t> left) {
    if (!left) return;
    constexpr std::uint64_t Reserve = 768ull << 20u;
    for (std::uint32_t heap = 0; heap < std::min<std::uint32_t>(memory.memoryHeapCount, VK_MAX_MEMORY_HEAPS); ++heap) {
        if ((memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0 || reported.heapBudget[heap] == 0) continue;
        const auto reachable = reported.heapUsage[heap] + *left;
        const auto allowed = reachable > Reserve ? reachable - Reserve : 1u;
        reported.heapBudget[heap] = std::min<VkDeviceSize>(reported.heapBudget[heap], allowed);
    }
}

VkPhysicalDeviceMemoryProperties CappedDeviceLocalHeaps(const VkPhysicalDeviceMemoryProperties& memory, std::uint64_t cap) {
    auto capped = memory;
    if (cap == 0) return capped;
    const auto count = std::min<std::uint32_t>(capped.memoryHeapCount, VK_MAX_MEMORY_HEAPS);
    const auto deviceLocal = [&](std::uint32_t heap) { return (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0; };
    std::optional<std::uint32_t> largest;
    for (std::uint32_t heap = 0; heap < count; ++heap) {
        if (deviceLocal(heap) && (!largest || memory.memoryHeaps[heap].size > memory.memoryHeaps[*largest].size)) largest = heap;
    }
    for (std::uint32_t heap = 0; heap < count; ++heap) {
        if (deviceLocal(heap)) capped.memoryHeaps[heap].size = std::min<VkDeviceSize>(capped.memoryHeaps[heap].size, cap);
    }
    if (largest) {
        const auto top = capped.memoryHeaps[*largest].size;
        for (std::uint32_t heap = 0; heap < *largest; ++heap) {
            if (deviceLocal(heap) && top != 0 && capped.memoryHeaps[heap].size >= top) capped.memoryHeaps[heap].size = top - 1u;
        }
    }
    return capped;
}

VkPhysicalDeviceMemoryBudgetPropertiesEXT ReadMemoryBudget(PFN_vkGetPhysicalDeviceMemoryProperties2 query, VkPhysicalDevice physical, const VkPhysicalDeviceMemoryProperties& memory, std::uint64_t cap) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT reported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &reported};
    query(physical, &properties);
    CapDeviceLocalBudget(memory, reported, cap);
    LimitBudgetToProcess(memory, reported, ProcessMemoryLeft());
    return reported;
}

std::optional<GpuWorkingSet> ReadGpuWorkingSet(PFN_vkGetPhysicalDeviceMemoryProperties2 query, VkPhysicalDevice physical, const VkPhysicalDeviceMemoryProperties& memory) {
    static const std::optional<std::uint64_t> forced = []() -> std::optional<std::uint64_t> {
        const char* text = std::getenv("APS5_GPU_WORKING_SET_MIB");
        if (text == nullptr || *text == '\0') return std::nullopt;
        const auto limit = ParseDeviceLocalBudgetCap(text);
        if (!limit.invalid) return limit.bytes;
        std::fprintf(stderr, "[gpu] APS5_GPU_WORKING_SET_MIB=%s is not a whole number of MiB; the reported limit is used\n", text);
        return std::nullopt;
    }();
    if (query == nullptr || physical == VK_NULL_HANDLE || (forced ? *forced == 0 : !ProcessMemoryLimited())) return std::nullopt;
    std::optional<std::uint32_t> largest;
    for (std::uint32_t heap = 0; heap < std::min<std::uint32_t>(memory.memoryHeapCount, VK_MAX_MEMORY_HEAPS); ++heap) {
        if ((memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 && (!largest || memory.memoryHeaps[heap].size > memory.memoryHeaps[*largest].size)) largest = heap;
    }
    if (!largest) return std::nullopt;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT reported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &reported};
    query(physical, &properties);
    const GpuWorkingSet set{reported.heapUsage[*largest], forced.value_or(reported.heapBudget[*largest]), DeviceMemoryFree().value_or(std::numeric_limits<std::uint64_t>::max())};
    if (set.limit == 0) return std::nullopt;
    return set;
}

}
