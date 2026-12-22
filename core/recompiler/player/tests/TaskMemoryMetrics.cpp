#include "../TaskMemoryMetrics.hpp"

#include <cstdint>

int main() {
    constexpr std::uint32_t revisionOneCount = 32;
    constexpr std::uint32_t revisionThreeCount = 88;
    const auto unavailable = rx::player::TaskCurrentFootprintFromInfo(false, revisionThreeCount, revisionOneCount, 10);
    if (unavailable) return 1;
    if (rx::player::TaskCurrentFootprintFromInfo(true, revisionOneCount - 1, revisionOneCount, 10)) return 2;
    const auto current = rx::player::TaskCurrentFootprintFromInfo(true, revisionOneCount, revisionOneCount, 123456);
    if (!current || *current != 123456) return 3;
    const auto validZero = rx::player::TaskCurrentFootprintFromInfo(true, revisionOneCount, revisionOneCount, 0);
    if (!validZero || *validZero != 0) return 4;
    if (rx::player::TaskKernelFootprintPeakFromInfo(true, revisionThreeCount - 1, revisionThreeCount, 500)) return 5;
    const auto peak = rx::player::TaskKernelFootprintPeakFromInfo(true, revisionThreeCount, revisionThreeCount, 789012);
    if (!peak || *peak != 789012) return 6;
    if (rx::player::TaskKernelFootprintPeakFromInfo(true, revisionThreeCount, revisionThreeCount, -1)) return 7;
    if (rx::player::TaskKernelFootprintPeakFromInfo(false, revisionThreeCount, revisionThreeCount, 500)) return 8;
    return 0;
}
