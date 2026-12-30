#include "prx/libSceAgcDriver/Graphics/include/AddressSpaceTopology.hpp"
#include "../../../../shader/recompiler/BdaAbi.hpp"
#include <cstdio>
#include <limits>
#include <vector>

using AgcDriver::Graphics::AddressSpaceRange;
using AgcDriver::Graphics::CommittedRangesFitImport;
using AgcDriver::Graphics::CommittedRangesStillMatch;
using AgcDriver::Graphics::RetainedAddressSpaceComplete;
using AgcDriver::Graphics::SparseDirectBdaRange;
using AgcDriver::Graphics::SparseDirectImportEnd;

bool BdaRangeAllows(const ShaderRecompiler::BdaAbi::Range& range, std::uint64_t address, std::uint32_t bytes, std::uint32_t permission) {
    return bytes != 0 && address >= range.begin && bytes <= std::numeric_limits<std::uint64_t>::max() - address && address + bytes <= range.end && (range.permissions & permission) == permission;
}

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
    expect(!SparseDirectImportEnd(sparse, begin, begin + 0x5000u).has_value(), "a multi-extent topology was accepted as a direct BDA import");
    const std::vector<AddressSpaceRange> prefix{{begin, begin + 0x1000u}};
    const auto prefixEnd = SparseDirectImportEnd(prefix, begin, begin + 0x5000u);
    expect(prefixEnd == begin + 0x1000u, "a single committed prefix did not retain its exact end");
    expect(!SparseDirectImportEnd(prefix, begin, begin + 0x800u).has_value(), "an import shorter than its committed prefix was accepted");
    const auto fresh = SparseDirectBdaRange(prefix, begin, begin + 0x5000u, 0x900000u, ShaderRecompiler::BdaAbi::Read | ShaderRecompiler::BdaAbi::Write);
    const auto reused = CommittedRangesStillMatch(prefix, prefix, begin, begin + 0x5000u)
        ? SparseDirectBdaRange(prefix, begin, begin + 0x5000u, 0x900000u, ShaderRecompiler::BdaAbi::Read | ShaderRecompiler::BdaAbi::Write)
        : std::nullopt;
    expect(fresh.has_value() && reused.has_value(), "an unchanged committed prefix could not be freshly built and reused");
    const auto& newEntry = fresh.value_or(ShaderRecompiler::BdaAbi::Range{});
    const auto& reusedEntry = reused.value_or(ShaderRecompiler::BdaAbi::Range{});
    expect(newEntry.begin == reusedEntry.begin && newEntry.end == reusedEntry.end && newEntry.deviceAddress == reusedEntry.deviceAddress && newEntry.permissions == reusedEntry.permissions && newEntry.reserved == reusedEntry.reserved, "a reused BDA entry differed from the freshly constructed entry");
    const auto direct = fresh;
    expect(direct.has_value(), "a single committed prefix did not produce its BDA range");
    const auto& entry = direct.value_or(ShaderRecompiler::BdaAbi::Range{});
    expect(entry.begin == begin && entry.end == begin + 0x1000u, "the BDA range included bytes beyond its committed prefix");
    expect(entry.deviceAddress == 0x900000u, "the BDA range changed its imported device address");
    expect(entry.permissions == (ShaderRecompiler::BdaAbi::Read | ShaderRecompiler::BdaAbi::Write), "the BDA range changed its access permissions");
    expect(BdaRangeAllows(entry, begin + 0x800u, 4u, ShaderRecompiler::BdaAbi::Read), "a committed BDA byte was not readable");
    expect(BdaRangeAllows(entry, begin + 0x800u, 4u, ShaderRecompiler::BdaAbi::Write), "a writable committed BDA byte was not writable");
    expect(!BdaRangeAllows(entry, begin + 0x0ffeu, 4u, ShaderRecompiler::BdaAbi::Read), "a BDA access spanning the committed end was accepted");
    expect(!BdaRangeAllows(entry, begin + 0x1800u, 4u, ShaderRecompiler::BdaAbi::Read), "a hole after a committed prefix remained mapped");
    const ShaderRecompiler::BdaAbi::Range unsafe{begin, begin + 0x4000u, 0xa00000u, ShaderRecompiler::BdaAbi::Read, 0};
    expect(BdaRangeAllows(unsafe, begin + 0x1800u, 4u, ShaderRecompiler::BdaAbi::Read), "the test did not detect that a broad table range maps an internal hole");
    expect(!BdaRangeAllows(unsafe, begin + 0x1800u, 4u, ShaderRecompiler::BdaAbi::Write), "a read-only table range allowed writes");
    expect(!RetainedAddressSpaceComplete(true, 12, 11, true), "a batch space was released before its recorder completed the retaining serial");
    expect(RetainedAddressSpaceComplete(true, 12, 12, true), "a batch space remained retained after its recorder completed the retaining serial");
    expect(!RetainedAddressSpaceComplete(false, 12, 100, true), "one live recorder's completion released another recorder's batch space");
    expect(RetainedAddressSpaceComplete(false, 12, 100, false), "a space owned by a dead recorder remained retained");
    if (ok) std::puts("address space topology tests passed");
    return ok ? 0 : 1;
}
