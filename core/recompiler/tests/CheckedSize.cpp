#include "../src/CheckedSize.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace {

using DistinctUnsignedSize = std::conditional_t<std::is_same_v<std::uint64_t, unsigned long>, unsigned long long, unsigned long>;

static_assert(std::is_unsigned_v<DistinctUnsignedSize>);
static_assert(!std::is_same_v<DistinctUnsignedSize, std::uint64_t>);

}

int main() {
    const auto filesystemSize = rx::CheckedSizeToUint64(std::uintmax_t{2048}, "filesystem-size type");
    const auto normalized = rx::CheckedSizeToUint64(DistinctUnsignedSize{4096}, "synthetic file");
    std::uint64_t largest = 1024;
    largest = std::max(largest, filesystemSize);
    largest = std::max(largest, normalized);
    if (largest != 4096) return 1;
    if constexpr (std::numeric_limits<DistinctUnsignedSize>::digits >= std::numeric_limits<std::uint64_t>::digits) {
        const auto maximum = static_cast<DistinctUnsignedSize>(std::numeric_limits<std::uint64_t>::max());
        if (rx::CheckedSizeToUint64(maximum, "maximum synthetic file") != std::numeric_limits<std::uint64_t>::max()) return 2;
    }
    if constexpr (std::numeric_limits<std::uintmax_t>::digits > std::numeric_limits<std::uint64_t>::digits) {
        try {
            static_cast<void>(rx::CheckedSizeToUint64(std::numeric_limits<std::uintmax_t>::max(), "oversized filesystem file"));
            return 3;
        } catch (const std::overflow_error&) {
        }
    }
    return 0;
}
