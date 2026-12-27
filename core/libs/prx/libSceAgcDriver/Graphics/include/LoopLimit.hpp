#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_LOOPLIMIT_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_LOOPLIMIT_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace AgcDriver::Graphics {

inline constexpr std::uint32_t MostSharedLoopRounds = 128;
inline constexpr std::uint32_t LeastSharedLoopRounds = 4;
inline constexpr std::size_t SharedLoopWords = 16384;

struct LimitedModule {
    std::vector<std::uint32_t> words;
    std::size_t loops = 0;
    std::size_t sharedLoops = 0;
    std::size_t keptWrites = 0;
};

std::uint32_t LoopLimit();
std::uint32_t SharedLoopRounds(std::size_t words);
std::optional<LimitedModule> LimitLoops(std::span<const std::uint32_t> spirv, std::uint32_t limit, std::uint64_t name);

}

#endif
