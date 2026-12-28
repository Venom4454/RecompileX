#include "prx/libSceAgcDriver/Execution/include/Driver/Memory/CapturedRun.hpp"

#include "prx/libc/include/HostThreadLocal.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace AgcDriver::DriverDetail {

#ifndef _WIN32
namespace {

#ifdef __APPLE__
constexpr std::uint64_t HostPageBytes = 16384;
#else
constexpr std::uint64_t HostPageBytes = 4096;
#endif

struct PageCopy {};

}
#endif

CapturedRun CompareCapturedRun(std::span<const ShaderRecompiler::MemoryRegion> regions, std::size_t first, std::size_t end, std::span<Graphics::GuestMemorySnapshot> compared) {
    CapturedRun run{first};
#ifndef _WIN32
    const auto page = regions[first].guestAddress / HostPageBytes;
    const auto onPage = [&](const ShaderRecompiler::MemoryRegion& region) { return !region.bytes.empty() && region.guestAddress / HostPageBytes == page && (region.guestAddress + region.bytes.size() - 1u) / HostPageBytes == page; };
    if (onPage(regions[first])) {
        auto low = regions[first].guestAddress;
        auto high = low + regions[first].bytes.size();
        while (run.last + 1u < end && onPage(regions[run.last + 1u])) {
            const auto& next = regions[++run.last];
            low = std::min(low, next.guestAddress);
            high = std::max<std::uint64_t>(high, next.guestAddress + next.bytes.size());
        }
        if (run.last > first) {
            auto& copy = HostThreadLocal<std::vector<std::byte>, PageCopy>();
            if (copy.size() < HostPageBytes) copy.resize(HostPageBytes);
            for (auto at = first; at <= run.last; ++at) GuestMemory::NoteCompareMapped(regions[at].guestAddress, regions[at].bytes.size());
            if (GuestMemory::CopyMapped(low, std::span(copy).first(static_cast<std::size_t>(high - low))) == GuestMemory::Compare::Equal) {
                for (auto at = first; at <= run.last; ++at) {
                    if (std::memcmp(copy.data() + (regions[at].guestAddress - low), regions[at].bytes.data(), regions[at].bytes.size()) != 0) {
                        run.outcome = GuestMemory::Compare::Differs;
                        return run;
                    }
                    if (!compared.empty()) compared[at].compared = true;
                }
                return run;
            }
        }
    }
#endif
    for (auto at = first; at <= run.last; ++at) {
        const auto outcome = GuestMemory::CompareMapped(regions[at].guestAddress, regions[at].bytes);
        if (outcome == GuestMemory::Compare::Differs) {
            run.outcome = outcome;
            return run;
        }
        if (outcome == GuestMemory::Compare::Unmapped) run.outcome = outcome;
        else if (!compared.empty()) compared[at].compared = true;
    }
    return run;
}

void MergeCapturedSpans(std::vector<CapturedSpan>& spans) {
    if (spans.empty()) return;
    if (!std::ranges::is_sorted(spans)) std::ranges::sort(spans);
    std::size_t kept = 0;
    for (std::size_t index = 1; index < spans.size(); ++index) {
        if (spans[index].first <= spans[kept].second) spans[kept].second = std::max(spans[kept].second, spans[index].second);
        else spans[++kept] = spans[index];
    }
    spans.resize(kept + 1u);
}

std::size_t CapturedSpanGroup(std::span<const CapturedSpan> spans, std::size_t first) {
    constexpr std::uint64_t GroupBytes = 65536;
    auto last = first + 1u;
    while (last < spans.size() && spans[last].second - spans[first].first <= GroupBytes) ++last;
    return last;
}

}
