#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_MEMORYBUDGET_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_MEMORYBUDGET_HPP

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <cstdint>
#include <limits>
#include <optional>

namespace AgcDriver::Graphics {

struct DeviceLocalBudgetCap {
    std::uint64_t bytes = 0;
    bool invalid = false;
};

struct GpuWorkingSet {
    std::uint64_t used = 0;
    std::uint64_t limit = 0;
    std::uint64_t deviceFree = std::numeric_limits<std::uint64_t>::max();
};

DeviceLocalBudgetCap ParseDeviceLocalBudgetCap(const char* text);
std::uint64_t DeviceLocalBudgetCapBytes();
void CapDeviceLocalBudget(const VkPhysicalDeviceMemoryProperties& memory, VkPhysicalDeviceMemoryBudgetPropertiesEXT& reported, std::uint64_t cap);
std::optional<std::uint64_t> DeviceMemoryFree();
std::optional<std::uint64_t> ProcessMemoryLeft();
bool ProcessMemoryLimited();
void OverrideProcessMemoryLeftForTest(std::optional<std::uint64_t> left);
void LimitBudgetToProcess(const VkPhysicalDeviceMemoryProperties& memory, VkPhysicalDeviceMemoryBudgetPropertiesEXT& reported, std::optional<std::uint64_t> left);
std::optional<GpuWorkingSet> AggregateDeviceLocalWorkingSet(const VkPhysicalDeviceMemoryProperties& memory, const VkPhysicalDeviceMemoryBudgetPropertiesEXT& reported, std::optional<std::uint64_t> limitOverride, std::uint64_t deviceFree);
VkPhysicalDeviceMemoryProperties CappedDeviceLocalHeaps(const VkPhysicalDeviceMemoryProperties& memory, std::uint64_t cap = DeviceLocalBudgetCapBytes());
VkPhysicalDeviceMemoryBudgetPropertiesEXT ReadMemoryBudget(PFN_vkGetPhysicalDeviceMemoryProperties2 query, VkPhysicalDevice physical, const VkPhysicalDeviceMemoryProperties& memory, std::uint64_t cap = DeviceLocalBudgetCapBytes());
std::optional<GpuWorkingSet> ReadGpuWorkingSet(PFN_vkGetPhysicalDeviceMemoryProperties2 query, VkPhysicalDevice physical, const VkPhysicalDeviceMemoryProperties& memory);

}

#endif
