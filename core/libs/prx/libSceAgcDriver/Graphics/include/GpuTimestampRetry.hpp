#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_GPUTIMESTAMPRETRY_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_GPUTIMESTAMPRETRY_HPP

#include <chrono>
#include <cstdint>
#include <limits>

namespace AgcDriver::Graphics {

class GpuTimestampRetry {
public:
    using Clock = std::chrono::steady_clock;
    struct Failure {
        std::uint32_t count;
        Clock::duration delay;
        bool report;
    };

    bool Ready(Clock::time_point now) const noexcept { return failures == 0 || now >= retryAt; }

    Failure Failed(Clock::time_point now) noexcept {
        if (failures != std::numeric_limits<std::uint32_t>::max()) ++failures;
        const auto exponent = failures == 0 ? 0u : failures - 1u < 5u ? failures - 1u : 5u;
        const auto delay = std::chrono::milliseconds(100u * (1u << exponent));
        retryAt = now + delay;
        return {failures, delay, failures == 1u || (failures & (failures - 1u)) == 0u};
    }

    void Succeeded() noexcept {
        failures = 0;
        retryAt = Clock::time_point{};
    }

    std::uint32_t Failures() const noexcept { return failures; }

private:
    std::uint32_t failures = 0;
    Clock::time_point retryAt{};
};

}

#endif
