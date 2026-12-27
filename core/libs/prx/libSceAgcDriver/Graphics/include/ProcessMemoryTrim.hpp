#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_PROCESSMEMORYTRIM_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_PROCESSMEMORYTRIM_HPP

#include "prx/libSceAgcDriver/Graphics/include/Context.hpp"
#include <chrono>
#include <cstdint>

namespace AgcDriver::Graphics {

class ProcessMemoryTrim {
public:
    std::uint64_t ReleaseIdle(const Context& context, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    std::uint64_t ReleaseHeap(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

private:
    std::uint64_t returnEmpty(std::chrono::steady_clock::time_point now);
    std::uint64_t setTexturesAside(std::chrono::steady_clock::time_point now);

    std::chrono::steady_clock::time_point idleReleased{};
    std::chrono::steady_clock::time_point heapReleased{};
    std::chrono::steady_clock::time_point reported{};
    std::chrono::steady_clock::time_point emptyNext{};
    std::chrono::steady_clock::duration emptyInterval{};
    std::chrono::steady_clock::time_point asideNext{};
    std::chrono::steady_clock::duration asideInterval{};
    std::uint64_t imageBytes = 0;
    std::uint64_t bufferBytes = 0;
};

}

#endif
