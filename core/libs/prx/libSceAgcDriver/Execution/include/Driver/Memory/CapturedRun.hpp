#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_EXECUTION_INCLUDE_DRIVER_MEMORY_CAPTUREDRUN_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_EXECUTION_INCLUDE_DRIVER_MEMORY_CAPTUREDRUN_HPP

#include "Recompiler.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestBufferMemory.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace AgcDriver::DriverDetail {

struct CapturedRun {
    std::size_t last = 0;
    GuestMemory::Compare outcome = GuestMemory::Compare::Equal;
};

CapturedRun CompareCapturedRun(std::span<const ShaderRecompiler::MemoryRegion> regions, std::size_t first, std::size_t end, std::span<Graphics::GuestMemorySnapshot> compared = {});

using CapturedSpan = std::pair<std::uint64_t, std::uint64_t>;

void MergeCapturedSpans(std::vector<CapturedSpan>& spans);

std::size_t CapturedSpanGroup(std::span<const CapturedSpan> spans, std::size_t first);

}

#endif
