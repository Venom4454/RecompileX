#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_DESCRIPTORBINDINGMEMO_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_DESCRIPTORBINDINGMEMO_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace AgcDriver::Graphics {

template<typename TLayout, typename TSet>
class DescriptorBindingMemo {
public:
    bool NeedsBind(bool suppress, std::uint32_t bindPoint, TLayout layout, std::uint32_t setIndex, TSet set) noexcept {
        if (!suppress) {
            InvalidatePoint(bindPoint);
            return true;
        }
        return NeedsBind(bindPoint, layout, setIndex, set);
    }

    bool NeedsBind(std::uint32_t bindPoint, TLayout layout, std::uint32_t setIndex, TSet set) noexcept {
        bool foundPoint = false;
        bool changedLayout = false;
        for (std::size_t i = 0; i < count; ++i) {
            if (entries[i].bindPoint != bindPoint) continue;
            foundPoint = true;
            if (entries[i].layout != layout) {
                changedLayout = true;
                break;
            }
        }
        if (changedLayout) InvalidatePoint(bindPoint);
        else if (foundPoint) {
            for (std::size_t i = 0; i < count; ++i) {
                auto& entry = entries[i];
                if (entry.bindPoint != bindPoint || entry.setIndex != setIndex) continue;
                if (entry.layout != layout) continue;
                if (entry.set == set) return false;
                entry.set = set;
                return true;
            }
        }
        if (count == entries.size()) return true;
        entries[count++] = Entry{bindPoint, layout, setIndex, set};
        return true;
    }

    void InvalidatePoint(std::uint32_t bindPoint) noexcept {
        std::size_t output = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (entries[i].bindPoint == bindPoint) continue;
            if (output != i) entries[output] = entries[i];
            ++output;
        }
        count = output;
    }

    void Invalidate() noexcept { count = 0; }

private:
    struct Entry {
        std::uint32_t bindPoint{};
        TLayout layout{};
        std::uint32_t setIndex{};
        TSet set{};
    };
    std::array<Entry, 64> entries{};
    std::size_t count = 0;
};

}

#endif
