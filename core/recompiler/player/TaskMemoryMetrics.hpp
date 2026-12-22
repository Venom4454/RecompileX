#ifndef RECOMPILEX_TASK_MEMORY_METRICS_HPP
#define RECOMPILEX_TASK_MEMORY_METRICS_HPP

#include <cstdint>
#include <optional>

namespace rx::player {

inline std::optional<std::uint64_t> TaskCurrentFootprintFromInfo(bool succeeded, std::uint32_t returnedCount,
                                                                 std::uint32_t requiredCount, std::uint64_t value) noexcept {
    if (!succeeded || returnedCount < requiredCount) return std::nullopt;
    return value;
}

inline std::optional<std::uint64_t> TaskKernelFootprintPeakFromInfo(bool succeeded, std::uint32_t returnedCount,
                                                                    std::uint32_t requiredCount, std::int64_t value) noexcept {
    if (!succeeded || returnedCount < requiredCount || value < 0) return std::nullopt;
    return static_cast<std::uint64_t>(value);
}

}

#endif
