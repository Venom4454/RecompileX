#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_EXECUTION_INCLUDE_DRIVER_SHADERS_PICTUREPACE_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_EXECUTION_INCLUDE_DRIVER_SHADERS_PICTUREPACE_HPP

#include <chrono>
#include <cstdint>

namespace AgcDriver::DriverDetail {

class PicturePace {
public:
    using Clock = std::chrono::steady_clock;

    bool Late(std::uint64_t presents, Clock::time_point now) noexcept {
        if (!started || presents < firstPresents) {
            started = true;
            firstPresents = presents;
            first = now;
            return late;
        }
        const auto elapsed = now - first;
        if (elapsed < Window) return late;
        const auto shown = static_cast<std::int64_t>(presents - firstPresents);
        late = shown != 0 && shown * std::chrono::nanoseconds(std::chrono::seconds(1)).count() < SmoothPresents * std::chrono::nanoseconds(elapsed).count();
        firstPresents = presents;
        first = now;
        return late;
    }

private:
    static constexpr std::chrono::milliseconds Window{1000};
    static constexpr std::int64_t SmoothPresents = 45;

    Clock::time_point first{};
    std::uint64_t firstPresents = 0;
    bool started = false;
    bool late = false;
};

}

#endif
