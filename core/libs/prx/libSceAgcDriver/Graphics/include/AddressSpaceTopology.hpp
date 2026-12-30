#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include "../../../../../shader/recompiler/BdaAbi.hpp"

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

inline std::optional<std::uint64_t> SparseDirectImportEnd(std::span<const AddressSpaceRange> committed, std::uint64_t begin, std::uint64_t importEnd) {
    if (committed.size() != 1 || !CommittedRangesFitImport(committed, begin, importEnd)) return std::nullopt;
    return committed.front().second;
}

inline std::optional<ShaderRecompiler::BdaAbi::Range> SparseDirectBdaRange(std::span<const AddressSpaceRange> committed, std::uint64_t begin, std::uint64_t importEnd, std::uint64_t deviceAddress, std::uint32_t permissions) {
    const auto end = SparseDirectImportEnd(committed, begin, importEnd);
    if (!end.has_value()) return std::nullopt;
    return ShaderRecompiler::BdaAbi::Range{begin, *end, deviceAddress, permissions, 0};
}

inline bool RetainedAddressSpaceComplete(bool sameRecorder, std::uint64_t retainedSerial, std::uint64_t completedThrough, bool ownerAlive) {
    return sameRecorder ? retainedSerial <= completedThrough : !ownerAlive;
}

}
