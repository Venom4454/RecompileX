#include "prx/libSceAgcDriver/Graphics/include/AddressSpaceTopology.hpp"
#include <cstdio>
#include <vector>

using AgcDriver::Graphics::AddressSpaceRange;
using AgcDriver::Graphics::CommittedRangesFitImport;
using AgcDriver::Graphics::CommittedRangesStillMatch;
using AgcDriver::Graphics::RetainedAddressSpaceComplete;

int main() {
    bool ok = true;
    const auto expect = [&](bool value, const char* text) {
        if (value) return;
        std::fprintf(stderr, "FAIL: %s\n", text);
        ok = false;
    };
    constexpr std::uint64_t begin = 0x10000u;
    const std::vector<AddressSpaceRange> sparse{{begin, begin + 0x1000u}, {begin + 0x2000u, begin + 0x4000u}};
    expect(CommittedRangesFitImport(sparse, begin, begin + 0x5000u), "committed extents separated by a hole did not fit their import");
    expect(CommittedRangesStillMatch(sparse, sparse, begin, begin + 0x5000u), "unchanged sparse committed topology did not revalidate");
    expect(!CommittedRangesFitImport(sparse, begin + 0x1000u, begin + 0x5000u), "a leading hole was accepted as the imported view start");
    expect(!CommittedRangesFitImport(sparse, begin, begin + 0x3000u), "a committed extent beyond the import end was accepted");
    expect(!CommittedRangesFitImport({}, begin, begin + 0x5000u), "an empty sparse view was accepted");
    const std::vector<AddressSpaceRange> filledHole{{begin, begin + 0x4000u}};
    expect(!CommittedRangesStillMatch(sparse, filledHole, begin, begin + 0x5000u), "filling a hole did not invalidate the cached topology");
    const std::vector<AddressSpaceRange> movedHole{{begin, begin + 0x1000u}, {begin + 0x3000u, begin + 0x4000u}};
    expect(!CommittedRangesStillMatch(sparse, movedHole, begin, begin + 0x5000u), "moving a hole did not invalidate the cached topology");
    expect(!CommittedRangesStillMatch(sparse, sparse, begin, begin + 0x3000u), "an import shortened below a committed extent retained the topology proof");
    const std::vector<AddressSpaceRange> unordered{{begin + 0x2000u, begin + 0x3000u}, {begin, begin + 0x1000u}};
    expect(!CommittedRangesFitImport(unordered, begin, begin + 0x5000u), "unordered committed extents were accepted");
    const std::vector<AddressSpaceRange> overlapping{{begin, begin + 0x2000u}, {begin + 0x1000u, begin + 0x3000u}};
    expect(!CommittedRangesFitImport(overlapping, begin, begin + 0x5000u), "overlapping committed extents were accepted");
    expect(!RetainedAddressSpaceComplete(true, 12, 11, true), "a batch space was released before its recorder completed the retaining serial");
    expect(RetainedAddressSpaceComplete(true, 12, 12, true), "a batch space remained retained after its recorder completed the retaining serial");
    expect(!RetainedAddressSpaceComplete(false, 12, 100, true), "one live recorder's completion released another recorder's batch space");
    expect(RetainedAddressSpaceComplete(false, 12, 100, false), "a space owned by a dead recorder remained retained");
    if (ok) std::puts("address space topology tests passed");
    return ok ? 0 : 1;
}
