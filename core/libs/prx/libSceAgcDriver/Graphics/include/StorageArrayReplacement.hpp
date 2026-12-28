#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_STORAGEARRAYREPLACEMENT_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_STORAGEARRAYREPLACEMENT_HPP

#include <cstdint>

namespace AgcDriver::Graphics {

struct StorageArrayExtent {
    bool array = false;
    bool arrayOr2D = false;
    std::uint64_t baseAddress = 0;
    std::uint32_t baseArray = 0;
    std::uint32_t lastArray = 0;
    std::uint32_t pipeBankXor = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t tileMode = 0;
    std::uint32_t format = 0;
    std::uint32_t mipCount = 0;
    std::uint64_t dccAddress = 0;
};

constexpr bool StorageArraySupersedes(const StorageArrayExtent& held, const StorageArrayExtent& larger) noexcept {
    return larger.array && larger.baseArray == 0u && held.arrayOr2D && held.baseArray == 0u && held.lastArray < larger.lastArray &&
        held.baseAddress == larger.baseAddress && held.pipeBankXor == larger.pipeBankXor && held.width == larger.width &&
        held.height == larger.height && held.tileMode == larger.tileMode && held.format == larger.format &&
        held.mipCount == larger.mipCount && held.dccAddress == larger.dccAddress;
}

}

#endif
