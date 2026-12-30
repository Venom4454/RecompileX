#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_WORKINGSETROOM_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_WORKINGSETROOM_HPP

#include "prx/libSceAgcDriver/Graphics/include/MemoryBudget.hpp"
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>

namespace AgcDriver::Graphics {

struct WorkingSetSteps {
    std::function<std::optional<GpuWorkingSet>()> read;
    std::function<void(std::uint64_t)> releaseUnused;
    std::function<void()> finishGpuWork;
};

class WorkingSetRoom {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint64_t Reserve = std::uint64_t{768} << 20u;
    static constexpr std::uint64_t MaximumReserve = std::uint64_t{1536} << 20u;
    static constexpr std::uint64_t Extra = std::uint64_t{64} << 20u;
    static constexpr std::uint64_t Close = std::uint64_t{1} << 30u;
    static constexpr std::uint64_t DeviceReserve = std::uint64_t{704} << 20u;
    static constexpr std::uint64_t EmergencyAvailable = Reserve;
    static constexpr auto EmergencyCheckInterval = std::chrono::milliseconds(50);
    static constexpr auto EmergencyReclaimInterval = std::chrono::seconds(1);
    static constexpr std::uint64_t EmergencyRearmAvailable = Reserve + (std::uint64_t{256} << 20u);
    static constexpr auto CloseInterval = std::chrono::milliseconds(1);
    static constexpr auto FarInterval = std::chrono::milliseconds(20);
    static constexpr auto ShortestPause = std::chrono::milliseconds(100);
    static constexpr auto LongestPause = std::chrono::milliseconds(1600);
    static constexpr auto ReportInterval = std::chrono::seconds(10);

    static constexpr std::uint64_t ReserveFor(std::uint64_t limit) noexcept {
        const auto scaled = limit / 8u + limit / 16u;
        const auto target = scaled < Reserve ? Reserve : scaled > MaximumReserve ? MaximumReserve : scaled;
        return target < limit / 4u ? target : limit / 4u;
    }

    struct Counts {
        std::uint64_t rounds = 0;
        std::uint64_t finished = 0;
        std::uint64_t without = 0;
        std::uint64_t freed = 0;
        std::uint64_t most = 0;
        std::uint64_t deviceShort = 0;
        std::uint64_t leastFree = std::numeric_limits<std::uint64_t>::max();
    };

    static std::uint64_t Missing(const GpuWorkingSet& set) noexcept;
    static std::uint64_t Spare(const GpuWorkingSet& set) noexcept;
    bool Due(Clock::time_point now) const noexcept { return now >= next; }
    bool EmergencyPollDue(Clock::time_point now) noexcept;
    bool EmergencyReclaimDue(std::optional<std::uint64_t> available, Clock::time_point now) noexcept;
    static bool EmergencyPressure(std::optional<std::uint64_t> available) noexcept { return available && *available <= EmergencyAvailable; }
    void Keep(Clock::time_point now, const WorkingSetSteps& steps, bool emergency = false);
    void ReportLost(const std::optional<GpuWorkingSet>& set) const;
    const Counts& Totals() const noexcept { return totals; }

private:
    void report(Clock::time_point now, const GpuWorkingSet& set);

    Clock::time_point next{};
    Clock::time_point nextEmergencyCheck{};
    Clock::time_point nextEmergencyReclaim{};
    Clock::duration pause = ShortestPause;
    bool waitedRecently = false;
    std::optional<Clock::time_point> reported;
    Counts totals;
    Counts told;
    bool working = false;
};

}

#endif
