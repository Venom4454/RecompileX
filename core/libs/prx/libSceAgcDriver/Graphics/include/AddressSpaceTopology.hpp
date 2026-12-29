#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>

namespace AgcDriver::Graphics {

using AddressSpaceRange = std::pair<std::uint64_t, std::uint64_t>;

inline bool CommittedRangesFitImport(std::span<const AddressSpaceRange> ranges, std::uint64_t begin, std::uint64_t importEnd) {
    if (ranges.empty() || begin >= importEnd || ranges.front().first != begin) return false;
    auto previousEnd = begin;
    for (const auto& [rangeBegin, rangeEnd] : ranges) {
        if (rangeBegin < previousEnd || rangeBegin >= rangeEnd || rangeEnd > importEnd) return false;
        previousEnd = rangeEnd;
    }
    return true;
}

inline bool CommittedRangesStillMatch(std::span<const AddressSpaceRange> expected, std::span<const AddressSpaceRange> current, std::uint64_t begin, std::uint64_t importEnd) {
    return !expected.empty() && std::ranges::equal(expected, current) && CommittedRangesFitImport(current, begin, importEnd);
}

inline bool RetainedAddressSpaceComplete(bool sameRecorder, std::uint64_t retainedSerial, std::uint64_t completedThrough, bool ownerAlive) {
    return sameRecorder ? retainedSerial <= completedThrough : !ownerAlive;
}

}
