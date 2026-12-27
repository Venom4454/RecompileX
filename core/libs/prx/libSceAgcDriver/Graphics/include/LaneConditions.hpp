#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_LANECONDITIONS_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_LANECONDITIONS_HPP

#include <cstdint>
#include <span>

namespace AgcDriver::Graphics {

bool SelectsLaneResults(std::span<const std::uint32_t> spirv);
std::uint32_t ShaderModuleGeneration(std::span<const std::uint32_t> spirv);

}

#endif
