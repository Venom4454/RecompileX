#ifndef CORE_RECOMPILER_SRC_CHECKEDSIZE_HPP
#define CORE_RECOMPILER_SRC_CHECKEDSIZE_HPP

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

namespace rx {

template <typename Size>
std::uint64_t CheckedSizeToUint64(Size value, std::string_view description) {
    static_assert(std::is_integral_v<Size> && std::is_unsigned_v<Size>);
    if constexpr (std::numeric_limits<Size>::digits > std::numeric_limits<std::uint64_t>::digits) {
        if (value > static_cast<Size>(std::numeric_limits<std::uint64_t>::max()))
            throw std::overflow_error(std::string(description) + " exceeds the 64-bit size range");
    }
    return static_cast<std::uint64_t>(value);
}

}

#endif
