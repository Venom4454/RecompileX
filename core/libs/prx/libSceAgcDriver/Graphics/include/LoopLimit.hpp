#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_LOOPLIMIT_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_LOOPLIMIT_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace AgcDriver::Graphics {

inline constexpr std::uint32_t SharedLoopRounds = 128;

struct LimitedModule {
    std::vector<std::uint32_t> words;
    std::size_t loops = 0;
    std::size_t sharedLoops = 0;
};

std::uint32_t LoopLimit();
std::optional<LimitedModule> LimitLoops(std::span<const std::uint32_t> spirv, std::uint32_t limit, std::uint64_t name);

}

#endif
