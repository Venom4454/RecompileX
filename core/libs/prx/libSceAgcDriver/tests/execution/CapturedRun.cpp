#include "prx/libSceAgcDriver/Execution/include/Driver/Memory/CapturedRun.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

using AgcDriver::DriverDetail::CompareCapturedRun;
using AgcDriver::GuestMemory::Compare;
using AgcDriver::Graphics::GuestMemorySnapshot;
using ShaderRecompiler::MemoryRegion;

constexpr std::size_t Unit = 65536;
constexpr std::size_t Page = 16384;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Range {
public:
    Range() : data(static_cast<std::byte*>(GuestArena::GuestArenaAllocate_nid_postfix(2 * Unit, Unit))) {
        Require(data != nullptr, "captured run: cannot reserve guest memory");
        GuestArena::GuestArenaCommit_nid_postfix(data, Unit, 0x04, Unit);
        for (std::size_t at = 0; at < Unit; ++at) data[at] = static_cast<std::byte>(at * 7u + at / 256u);
    }
    ~Range() {
        GuestArena::GuestArenaReset_nid_postfix(data, Unit);
        GuestAllocations::GuestAllocationsInvalidate_nid_postfix(reinterpret_cast<std::uintptr_t>(data), 2 * Unit);
        GuestArena::GuestArenaRelease_nid_postfix(data, 2 * Unit);
    }
    Range(const Range&) = delete;
    Range& operator=(const Range&) = delete;

    std::byte* const data;
};

struct Capture {
    explicit Capture(const std::byte* data) : data(data), image(data, data + Unit) {}

    void Add(std::size_t offset, std::size_t bytes) {
        regions.push_back({reinterpret_cast<std::uintptr_t>(data) + offset, std::span<const std::byte>(image).subspan(offset % Unit, bytes)});
        snapshots.push_back({regions.back().guestAddress, regions.back().bytes});
    }

    std::size_t Marked() const {
        std::size_t marked = 0;
        for (const auto& snapshot : snapshots) marked += snapshot.compared ? 1u : 0u;
        return marked;
    }

    const std::byte* data;
    std::vector<std::byte> image;
    std::vector<MemoryRegion> regions;
    std::vector<GuestMemorySnapshot> snapshots;
};

void Check() {
    Range range;
    Capture capture(range.data);
    for (std::size_t at = 0; at < 200; ++at) capture.Add((at * 20u) % 4000u, 4);
    capture.Add(Page + 8, 16);
    capture.Add(2 * Page - 8, 16);
    auto run = CompareCapturedRun(capture.regions, 0, capture.regions.size(), capture.snapshots);
    Require(run.outcome == Compare::Equal && run.last == 199 && capture.Marked() == 200, "captured run: regions of one page were not compared together");
    run = CompareCapturedRun(capture.regions, 0, 50);
    Require(run.outcome == Compare::Equal && run.last == 49, "captured run: the end of the run was passed");
    run = CompareCapturedRun(capture.regions, 200, capture.regions.size(), capture.snapshots);
    Require(run.outcome == Compare::Equal && run.last == 200 && capture.Marked() == 201, "captured run: a region across two pages joined a run");
    run = CompareCapturedRun(capture.regions, 201, capture.regions.size(), capture.snapshots);
    Require(run.outcome == Compare::Equal && run.last == 201 && capture.Marked() == 202, "captured run: a region across two pages was not compared");
    range.data[20 * 150 + 3] ^= std::byte{1};
    for (auto& snapshot : capture.snapshots) snapshot.compared = false;
    run = CompareCapturedRun(capture.regions, 0, capture.regions.size(), capture.snapshots);
    Require(run.outcome == Compare::Differs && capture.Marked() == 150, "captured run: a changed region was missed");
    Capture absent(range.data);
    absent.Add(8, 4);
    absent.Add(Unit + 8, 4);
    absent.Add(Unit + 16, 4);
    run = CompareCapturedRun(absent.regions, 1, absent.regions.size(), absent.snapshots);
    Require(run.outcome == Compare::Unmapped && run.last == 2 && absent.Marked() == 0, "captured run: unmapped regions were not reported");
}

void Spans() {
    using AgcDriver::DriverDetail::CapturedSpan;
    using AgcDriver::DriverDetail::CapturedSpanGroup;
    using AgcDriver::DriverDetail::MergeCapturedSpans;
    std::vector<CapturedSpan> spans;
    MergeCapturedSpans(spans);
    Require(spans.empty(), "captured spans: nothing became something");
    spans = {{400, 416}, {100, 116}, {116, 132}, {104, 108}, {300, 316}, {308, 340}, {100, 116}};
    MergeCapturedSpans(spans);
    Require(spans == std::vector<CapturedSpan>{{100, 132}, {300, 340}, {400, 416}}, "captured spans: neighbours and overlaps were not merged, or a gap was closed");
    spans = {{0x10000, 0x10010}, {0x10020, 0x10030}, {0x1fff0, 0x20000}, {0x1fff8, 0x20008}, {0x50000, 0x90000}, {0x90010, 0x90020}};
    Require(CapturedSpanGroup(spans, 0) == 3, "captured spans: a group passed its size or stopped early");
    Require(CapturedSpanGroup(spans, 3) == 4 && CapturedSpanGroup(spans, 4) == 5 && CapturedSpanGroup(spans, 5) == 6, "captured spans: a far or large span joined a group");
}

}

int main() {
    try {
        Check();
        Spans();
        std::cout << "captured run tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
