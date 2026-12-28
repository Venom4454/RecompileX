#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_INDIRECTREADSAFETY_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_INDIRECTREADSAFETY_HPP

namespace AgcDriver::Graphics {

constexpr bool IndirectReadNeedsLeaseFinish(bool argumentsSettled, bool hasCountBuffer, bool countSettled) noexcept {
    return !argumentsSettled || (hasCountBuffer && !countSettled);
}

}

#endif
