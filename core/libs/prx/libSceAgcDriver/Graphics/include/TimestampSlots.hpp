#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_TIMESTAMPSLOTS_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_TIMESTAMPSLOTS_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

namespace AgcDriver::Graphics {

struct TimestampSlot {
    std::uint32_t pool = 0;
    std::uint32_t firstQuery = 0;
};

class TimestampSlots {
public:
    TimestampSlots(std::uint32_t rangesPerSlot, std::uint32_t slotsPerPool, std::uint32_t maxPools) : ranges(rangesPerSlot), slots(slotsPerPool), limit(maxPools) {}

    std::uint32_t RangesPerSlot() const noexcept { return ranges; }
    std::uint32_t QueriesPerSlot() const noexcept { return ranges * 2u; }
    std::uint32_t QueriesPerPool() const noexcept { return QueriesPerSlot() * slots; }
    std::uint32_t Pools() const noexcept { return pools; }
    std::size_t Available() const noexcept { return spare.size(); }
    bool CanGrow() const noexcept { return pools < limit; }

    void AddPool() {
        spare.reserve(static_cast<std::size_t>(pools + 1u) * slots);
        for (auto slot = slots; slot-- != 0u;) spare.push_back({pools, slot * QueriesPerSlot()});
        ++pools;
    }

    bool Take(TimestampSlot& slot) noexcept {
        if (spare.empty()) return false;
        slot = spare.back();
        spare.pop_back();
        return true;
    }

    void Give(const TimestampSlot& slot) noexcept { spare.push_back(slot); }

private:
    std::uint32_t ranges;
    std::uint32_t slots;
    std::uint32_t limit;
    std::uint32_t pools = 0;
    std::vector<TimestampSlot> spare;
};

}

#endif
