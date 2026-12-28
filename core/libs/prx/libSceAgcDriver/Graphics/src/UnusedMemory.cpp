#include "prx/libSceAgcDriver/Graphics/include/UnusedMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/Mutex.hpp"
#include "prx/libSceAgcDriver/Execution/include/ProfileOutput.hpp"
#include "prx/libSceAgcDriver/Graphics/include/FileMemory.hpp"
#include "prx/libc/include/GuardedWriteRing.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "prx/libkernel/include/Api.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach/mach.h>
#endif

namespace AgcDriver::Graphics {

namespace {

using GuestAllocations::KeptOut;
using GuestAllocations::Use;
using GuestAllocations::UseEntry;
using GuestAllocations::UseSpan;
using GuestWriteWatch::ZeroPages;
using Spans = std::vector<std::pair<std::uint64_t, std::uint64_t>>;

constexpr std::uint64_t BlockBytes = 65536;
constexpr std::uint32_t StaysInUse = 0x40000000u;
constexpr std::uint64_t DefaultCellBytes = std::uint64_t{2} << 20u;

struct Monitor {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint64_t watchBegin = 0;
    std::uint64_t watchEnd = 0;
    bool aside = false;
};

struct Stamp {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint64_t generation = 0;
};

struct State {
    AgcDriver::Mutex mutex;
    std::uint64_t listed = 0;
    std::uint64_t guardedWrites = 0;
    std::vector<Monitor> monitors;
    std::vector<Stamp> stamps;
    std::unordered_map<std::uint64_t, std::uint64_t> known;
    std::unordered_map<std::uint64_t, std::uint32_t> returns;
    std::unordered_map<std::uint64_t, std::uint32_t> setAside;
    std::vector<UseEntry> entries;
    Spans changes;
    Spans open;
    UnusedMemoryCounts counts;
    std::uint32_t largeAccesses = 0;
    std::chrono::steady_clock::time_point reported = std::chrono::steady_clock::now();
};

State& Shared() {
    static auto* state = new State;
    return *state;
}

std::uint64_t environmentBytes(const char* name, std::uint64_t missing) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::strtoull(value, nullptr, 10) << 20u : missing;
}

std::atomic<std::uint64_t> thresholdBytes{environmentBytes("APS5_UNUSED_MEMORY_FROM_MIB", 0)};
std::atomic<std::uint64_t> configuredCellBytes{DefaultCellBytes};
std::atomic<bool> crossed{false};
std::atomic<std::uint64_t> unusedBytes{0};

std::uint64_t cellOf(std::uint64_t address) {
    const auto bytes = configuredCellBytes.load(std::memory_order_relaxed);
    return address / bytes * bytes;
}

bool continues(const UseEntry& before, const UseEntry& after) {
    return before.address + before.bytes == after.address && before.access == after.access;
}

double footprintMib() {
#ifdef __APPLE__
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return 0.0;
    return static_cast<double>(info.phys_footprint) / 1048576.0;
#else
    return 0.0;
#endif
}

class ReleaseMeter {
public:
    explicit ReleaseMeter(UnusedMemoryCounts& counts) : counts(counts), released(counts.releasedBytes), footprint(footprintMib()) {}
    ~ReleaseMeter() {
        if (counts.releasedBytes != released) counts.footprintFellMib += footprint - footprintMib();
    }
    ReleaseMeter(const ReleaseMeter&) = delete;
    ReleaseMeter& operator=(const ReleaseMeter&) = delete;

private:
    UnusedMemoryCounts& counts;
    std::uint64_t released;
    double footprint;
};

bool writtenToFile([[maybe_unused]] std::uint64_t begin, [[maybe_unused]] std::uint64_t end) {
#ifdef __APPLE__
    using GuestWriteWatch::ZeroPages;
    if (!DirectMemoryFileBacked_nid_no_patch(static_cast<std::uintptr_t>(begin), static_cast<std::uintptr_t>(end))) return false;
    const auto outcome = GuestWriteWatch::GuestWriteWatchZeros_nid_no_patch(static_cast<std::uintptr_t>(begin), static_cast<std::size_t>(end - begin), GuestWriteWatch::ZeroScan::All, nullptr, nullptr);
    return outcome == ZeroPages::Unknown || outcome == ZeroPages::Written;
#else
    return false;
#endif
}

bool probeTouched(std::uint64_t begin, std::uint64_t end, std::vector<bool>& touched) {
#ifdef _WIN32
    static_cast<void>(begin);
    static_cast<void>(end);
    static_cast<void>(touched);
    return false;
#else
    constexpr std::size_t MostPages = 4096;
    static const auto page = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
#ifdef __APPLE__
    std::array<char, MostPages> states{};
    constexpr int Touched = MINCORE_INCORE | MINCORE_REFERENCED | MINCORE_MODIFIED | MINCORE_REFERENCED_OTHER | MINCORE_MODIFIED_OTHER | MINCORE_PAGED_OUT;
#else
    std::array<unsigned char, MostPages> states{};
    constexpr int Touched = 1;
#endif
    const auto firstBlock = begin / BlockBytes;
    for (auto at = begin / page * page; at < end;) {
        const auto pages = std::min<std::uint64_t>(MostPages, (end - at + page - 1) / page);
        if (::mincore(reinterpret_cast<void*>(at), static_cast<std::size_t>(pages * page), states.data()) != 0) return false;
        for (std::uint64_t index = 0; index < pages; ++index) {
            if ((states[static_cast<std::size_t>(index)] & Touched) == 0) continue;
            touched[static_cast<std::size_t>(std::max(at + index * page, begin) / BlockBytes - firstBlock)] = true;
        }
        at += pages * page;
    }
    return true;
#endif
}

void appendSpan(std::vector<UseSpan>& spans, const State& state, std::size_t first, std::size_t last, std::uint64_t begin, std::uint64_t end, Use use) {
    for (auto index = first; index <= last; ++index) {
        const auto& entry = state.entries[index];
        const auto from = std::max(begin, entry.address);
        const auto to = std::min(end, entry.address + entry.bytes);
        if (from < to) spans.push_back({from, to, entry.serial, use});
    }
}

bool guard(std::uint64_t begin, std::uint64_t end, bool guarded) {
    return GuestWriteWatch::GuestWriteWatchGuard_nid_no_patch(static_cast<std::uintptr_t>(begin), static_cast<std::size_t>(end - begin), guarded);
}

bool recognized(const State& state, const UseEntry& entry) {
    const auto found = state.known.find(entry.address);
    return found != state.known.end() && found->second == entry.serial;
}

bool unsettled(const State& state, const UseEntry& entry) {
    return entry.candidate && entry.use == Use::Unsettled && !recognized(state, entry);
}

bool listMonitors(State& state) {
    const auto previous = std::exchange(state.stamps, {});
    state.monitors.clear();
    std::vector<UseSpan> changes;
    std::uint64_t mapped = 0;
    GuestAllocations::GuestAllocationsUseEntries_nid_no_patch(state.entries, state.listed, mapped);
    const auto& entries = state.entries;
    const auto keepStamps = [&](std::uint64_t begin, std::uint64_t end) {
        const auto kept = state.stamps.size();
        auto reached = begin;
        for (auto it = std::lower_bound(previous.begin(), previous.end(), begin, [](const Stamp& stamp, std::uint64_t address) { return stamp.end <= address; }); it != previous.end() && it->begin <= reached && reached < end; ++it) {
            const auto to = std::min(end, it->end);
            state.stamps.push_back({reached, to, it->generation});
            reached = to;
        }
        if (reached == end) return true;
        state.stamps.resize(kept);
        return false;
    };
    std::uint64_t bytes = 0;
    std::uint64_t aside = 0;
    std::uint64_t asideSpans = 0;
    bool fresh = false;
    for (std::size_t index = 0; index < entries.size(); ++index) {
        fresh = fresh || unsettled(state, entries[index]);
        const auto use = entries[index].use;
        if (!KeptOut(use)) continue;
        const auto first = index;
        while (index + 1 < entries.size() && entries[index + 1].use == use && continues(entries[index], entries[index + 1])) ++index;
        const auto begin = entries[first].address;
        const auto end = entries[index].address + entries[index].bytes;
        const auto* before = first > 0 && continues(entries[first - 1], entries[first]) ? &entries[first - 1] : nullptr;
        const auto* after = index + 1 < entries.size() && continues(entries[index], entries[index + 1]) ? &entries[index + 1] : nullptr;
        const auto marginBefore = before != nullptr && before->use == Use::Margin ? std::min(before->bytes, UnusedMemoryMarginBytes) : 0;
        const auto marginAfter = after != nullptr && after->use == Use::Margin ? std::min(after->bytes, UnusedMemoryMarginBytes) : 0;
        const auto cutBefore = before != nullptr && marginBefore == 0 ? UnusedMemoryMarginBytes : 0;
        const auto cutAfter = after != nullptr && marginAfter == 0 ? UnusedMemoryMarginBytes : 0;
        if (end - begin < cutBefore + cutAfter + BlockBytes || !keepStamps(begin - marginBefore, end + marginAfter)) {
            changes.push_back({begin, end, 0, Use::Used});
            guard(begin, end, false);
            continue;
        }
        if (cutBefore != 0) changes.push_back({begin, begin + cutBefore, 0, Use::Margin});
        if (cutAfter != 0) changes.push_back({end - cutAfter, end, 0, Use::Margin});
        state.monitors.push_back({begin + cutBefore, end - cutAfter, begin - marginBefore, end + marginAfter, use == Use::Aside});
        (use == Use::Aside ? aside : bytes) += end - cutAfter - begin - cutBefore;
        asideSpans += use == Use::Aside ? 1u : 0u;
    }
    const bool changed = !changes.empty() && GuestAllocations::GuestAllocationsSetUse_nid_no_patch(changes);
    if (changed || fresh) state.listed = 0;
    state.counts.unusedBytes = bytes;
    state.counts.spans = state.monitors.size() - asideSpans;
    state.counts.asideBytes = aside;
    state.counts.asideSpans = asideSpans;
    unusedBytes.store(bytes + aside, std::memory_order_release);
    return changed;
}

void relist(State& state) {
    for (int attempt = 0; attempt < 4 && listMonitors(state); ++attempt) {}
}

void takeIntoUse(State& state, const Spans& spans, std::uint64_t& bytes, std::uint64_t* changes) {
    if (spans.empty()) return;
    std::vector<UseSpan> used;
    for (const auto& [begin, end] : spans) {
        used.push_back({begin, end, 0, Use::Used});
        guard(begin, end, false);
        bytes += end - begin;
    }
    if (changes != nullptr) ++*changes;
    GuestAllocations::GuestAllocationsSetUse_nid_no_patch(used);
    relist(state);
}

void addCells(const Monitor& monitor, std::uint64_t begin, std::uint64_t end, Spans& spans) {
    const auto cellBytes = configuredCellBytes.load(std::memory_order_relaxed);
    auto from = std::max(cellOf(begin), monitor.begin);
    auto to = std::min(cellOf(end - 1) + cellBytes, monitor.end);
    if (from >= monitor.end) from = std::max(cellOf(monitor.end - 1), monitor.begin);
    if (to <= monitor.begin) to = std::min(cellOf(monitor.begin) + cellBytes, monitor.end);
    if (!spans.empty() && from <= spans.back().second && to >= spans.back().first) {
        spans.back().first = std::min(spans.back().first, from);
        spans.back().second = std::max(spans.back().second, to);
    } else spans.emplace_back(from, to);
}

template<typename Visit>
void visitMonitors(const State& state, std::uint64_t begin, std::uint64_t end, Visit&& visit) {
    auto it = std::lower_bound(state.monitors.begin(), state.monitors.end(), begin, [](const Monitor& monitor, std::uint64_t address) { return monitor.watchEnd <= address; });
    for (; it != state.monitors.end() && it->watchBegin < end; ++it) visit(*it, std::max(begin, it->watchBegin), std::min(end, it->watchEnd));
}

bool stillZeros(State& state, std::uint64_t begin, std::uint64_t end, std::uint64_t low, std::uint64_t high) {
#ifdef __APPLE__
    if (PiecesPinned(begin - std::min(begin, FilePieceBytes), end + FilePieceBytes)) low = high = 0;
    std::uint64_t renewed = 0;
    const auto outcome = static_cast<ZeroPages>(DirectMemoryZeros_nid_no_patch(static_cast<std::uintptr_t>(begin), static_cast<std::uintptr_t>(end), static_cast<std::uintptr_t>(low), static_cast<std::uintptr_t>(high), &renewed));
    state.counts.releasedBytes += renewed;
#else
    static_cast<void>(low);
    static_cast<void>(high);
    const auto outcome = GuestWriteWatch::GuestWriteWatchZeros_nid_no_patch(static_cast<std::uintptr_t>(begin), static_cast<std::size_t>(end - begin), GuestWriteWatch::ZeroScan::All, nullptr, nullptr);
#endif
    if (outcome == ZeroPages::Unknown || outcome == ZeroPages::Written) return false;
    if (outcome == ZeroPages::Open) state.open.emplace_back(begin, end);
    state.counts.zeroBytes += end - begin;
    return true;
}

bool storedSinceSetAside(const State& state, std::uint64_t begin, std::uint64_t end) {
    auto reached = begin;
    for (auto it = std::lower_bound(state.stamps.begin(), state.stamps.end(), begin, [](const Stamp& stamp, std::uint64_t address) { return stamp.end <= address; }); it != state.stamps.end() && it->begin <= reached && reached < end; ++it) {
        const auto to = std::min(end, it->end);
        if (!GuestMemory::StoreUnchangedSinceLastCollect(reached, static_cast<std::size_t>(to - reached), it->generation)) return true;
        reached = to;
    }
    return reached < end;
}

void checkWritten(State& state, std::uint64_t begin, std::uint64_t end, Spans& used) {
    const auto cellBytes = configuredCellBytes.load(std::memory_order_relaxed);
    visitMonitors(state, begin, end, [&](const Monitor& monitor, std::uint64_t from, std::uint64_t to) {
        for (auto at = from; at < to;) {
            const auto next = std::min(to, cellOf(at) + cellBytes);
            if (monitor.aside ? storedSinceSetAside(state, at, next) : !stillZeros(state, at, next, monitor.begin, monitor.end)) addCells(monitor, at, next, used);
            else if (monitor.aside) state.counts.asideUntouchedBytes += next - at;
            at = next;
        }
    });
}

void replaceStamps(State& state, const std::vector<Stamp>& fresh) {
    std::vector<Stamp> kept(fresh);
    for (const auto& stamp : state.stamps) {
        auto cursor = stamp.begin;
        for (auto it = std::lower_bound(fresh.begin(), fresh.end(), stamp.begin, [](const Stamp& entry, std::uint64_t address) { return entry.end <= address; }); it != fresh.end() && it->begin < stamp.end; ++it) {
            if (cursor < it->begin) kept.push_back({cursor, it->begin, stamp.generation});
            cursor = std::max(cursor, it->end);
        }
        if (cursor < stamp.end) kept.push_back({cursor, stamp.end, stamp.generation});
    }
    std::sort(kept.begin(), kept.end(), [](const Stamp& left, const Stamp& right) { return left.begin < right.begin; });
    state.stamps = std::move(kept);
}

bool settleEntries(State& state) {
    const auto& entries = state.entries;
    if (std::none_of(entries.begin(), entries.end(), [&](const UseEntry& entry) { return unsettled(state, entry); })) return false;
    const ReleaseMeter meter(state.counts);
    std::vector<UseSpan> settled;
    std::vector<Stamp> stamps;
    std::vector<bool> touched;
    Spans written;
    const auto cellBytes = configuredCellBytes.load(std::memory_order_relaxed);
    for (std::size_t index = 0; index < entries.size(); ++index) {
        if (!unsettled(state, entries[index])) continue;
        const auto first = index;
        while (index + 1 < entries.size() && unsettled(state, entries[index + 1]) && continues(entries[index], entries[index + 1])) ++index;
        const auto last = index;
        const auto begin = entries[first].address;
        const auto end = entries[last].address + entries[last].bytes;
        const auto bytes = static_cast<std::size_t>(end - begin);
        const auto used = [&] {
            for (auto at = first; at <= last; ++at) state.known.insert_or_assign(entries[at].address, entries[at].serial);
        };
        const auto low = (begin + BlockBytes - 1) / BlockBytes * BlockBytes;
        const auto high = end / BlockBytes * BlockBytes;
        if (low >= high || !GuestMemory::Watched(begin, bytes)) {
            used();
            continue;
        }
        guard(begin, end, true);
        const auto generation = GuestMemory::CollectWrites(begin, bytes);
        touched.assign(static_cast<std::size_t>((end - 1) / BlockBytes - begin / BlockBytes + 1), false);
        state.counts.probedBytes += bytes;
        if (generation == 0 || !probeTouched(begin, end, touched) || GuestMemory::ChangedSince(begin, bytes, generation, written) == 0) {
            guard(begin, end, false);
            used();
            continue;
        }
        for (const auto& [from, to] : written) {
            for (auto at = from / BlockBytes; at <= (to - 1) / BlockBytes; ++at) touched[static_cast<std::size_t>(at - begin / BlockBytes)] = true;
        }
        Spans unused;
        for (auto cell = cellOf(low); cell < high; cell += cellBytes) {
            const auto from = std::max(cell, low);
            const auto to = std::min(cell + cellBytes, high);
            bool any = false;
            for (auto at = from; at < to && !any; at += BlockBytes) any = touched[static_cast<std::size_t>(at / BlockBytes - begin / BlockBytes)];
            if (from >= to || any || writtenToFile(from, to)) continue;
            if (!unused.empty() && unused.back().second == from) unused.back().second = to;
            else unused.emplace_back(from, to);
        }
        const bool neighborBefore = first > 0 && continues(entries[first - 1], entries[first]);
        const bool neighborAfter = last + 1 < entries.size() && continues(entries[last], entries[last + 1]);
        const bool afterUnused = neighborBefore && entries[first - 1].use == Use::Unused;
        const bool beforeUnused = neighborAfter && entries[last + 1].use == Use::Unused;
        auto reached = begin;
        bool found = false;
        std::vector<UseSpan> pieces;
        for (const auto& [from, to] : unused) {
            const bool marginBefore = from != begin || (neighborBefore && !afterUnused);
            const bool marginAfter = to != end || (neighborAfter && !beforeUnused);
            const auto coreFrom = marginBefore ? from + UnusedMemoryMarginBytes : from;
            const auto coreTo = marginAfter ? to - UnusedMemoryMarginBytes : to;
            if (coreFrom >= coreTo || coreTo - coreFrom < BlockBytes) continue;
            appendSpan(pieces, state, first, last, reached, from, Use::Used);
            appendSpan(pieces, state, first, last, from, coreFrom, Use::Margin);
            appendSpan(pieces, state, first, last, coreFrom, coreTo, Use::Unused);
            appendSpan(pieces, state, first, last, coreTo, to, Use::Margin);
            stamps.push_back({from, to, generation});
            state.counts.foundUnusedBytes += coreTo - coreFrom;
            reached = to;
            found = true;
        }
        if (!found) {
            guard(begin, end, false);
            used();
            continue;
        }
        appendSpan(pieces, state, first, last, reached, end, Use::Used);
        settled.insert(settled.end(), pieces.begin(), pieces.end());
    }
    if (settled.empty()) return false;
    GuestAllocations::GuestAllocationsSetUse_nid_no_patch(settled);
    replaceStamps(state, stamps);
    return true;
}

bool inUse(const State& state, std::size_t index) {
    const auto& entries = state.entries;
    const auto& entry = entries[index];
    if (!entry.candidate) return false;
    if (entry.use == Use::Unsettled) return recognized(state, entry);
    if (entry.use != Use::Margin) return entry.use == Use::Used;
    const bool before = index > 0 && continues(entries[index - 1], entry) && KeptOut(entries[index - 1].use);
    const bool after = index + 1 < entries.size() && continues(entry, entries[index + 1]) && KeptOut(entries[index + 1].use);
    return !before && !after;
}

template<typename Visit>
void visitUsed(const State& state, Visit&& visit) {
    const auto& entries = state.entries;
    for (std::size_t index = 0; index < entries.size(); ++index) {
        if (!inUse(state, index)) continue;
        const auto first = index;
        while (index + 1 < entries.size() && inUse(state, index + 1) && continues(entries[index], entries[index + 1])) ++index;
        visit(first, index, entries[first].address, entries[index].address + entries[index].bytes);
    }
}

bool holdsZeros(std::uint64_t begin, std::uint64_t end, bool closed) {
    const auto outcome = GuestWriteWatch::GuestWriteWatchZeros_nid_no_patch(static_cast<std::uintptr_t>(begin), static_cast<std::size_t>(end - begin), GuestWriteWatch::ZeroScan::All, nullptr, nullptr);
    return outcome != ZeroPages::Unknown && outcome != ZeroPages::Written && (!closed || outcome != ZeroPages::Open);
}

Spans emptySpans(const State& state) {
    constexpr std::uint32_t MostReturns = 3;
    constexpr std::uint64_t LeastCells = 2;
    const auto cellBytes = configuredCellBytes.load(std::memory_order_relaxed);
    Spans spans;
    visitUsed(state, [&](std::size_t, std::size_t, std::uint64_t begin, std::uint64_t end) {
        std::uint64_t from = 0;
        std::uint64_t to = 0;
        const auto close = [&] {
            if (to - from >= LeastCells * cellBytes) spans.emplace_back(from, to);
            from = to = 0;
        };
        for (auto cell = (begin + cellBytes - 1) / cellBytes * cellBytes; cell + cellBytes <= end; cell += cellBytes) {
            const auto found = state.returns.find(cell);
            const bool empty = (found == state.returns.end() || found->second < MostReturns) && GuestMemory::Watched(cell, static_cast<std::size_t>(cellBytes)) && holdsZeros(cell, cell + cellBytes, false);
            if (!empty) {
                close();
                continue;
            }
            if (to == 0) from = cell;
            to = cell + cellBytes;
        }
        close();
    });
    return spans;
}

void listEntries(State& state) {
    std::uint64_t listed = 0;
    std::uint64_t mapped = 0;
    GuestAllocations::GuestAllocationsUseEntries_nid_no_patch(state.entries, listed, mapped);
}

std::uint64_t keepSpansOut(State& state, const Spans& spans, Use use) {
    const auto cellBytes = configuredCellBytes.load(std::memory_order_relaxed);
    std::vector<UseSpan> pieces;
    std::vector<Stamp> stamps;
    Spans written;
    std::uint64_t bytes = 0;
    visitUsed(state, [&](std::size_t first, std::size_t last, std::uint64_t begin, std::uint64_t end) {
        auto reached = begin;
        for (auto it = std::lower_bound(spans.begin(), spans.end(), begin, [](const auto& span, std::uint64_t address) { return span.first < address; }); it != spans.end() && it->second <= end; ++it) {
            const auto [from, to] = *it;
            const auto size = static_cast<std::size_t>(to - from);
            guard(from, to, true);
            const auto generation = GuestMemory::CollectWrites(from, size);
            if (generation == 0 || (use == Use::Unused && !holdsZeros(from, to, true)) || GuestMemory::ChangedSince(from, size, generation, written) == 0 || !written.empty()) {
                guard(from, to, false);
                continue;
            }
            appendSpan(pieces, state, first, last, reached, from, Use::Used);
            appendSpan(pieces, state, first, last, from, from + UnusedMemoryMarginBytes, Use::Margin);
            appendSpan(pieces, state, first, last, from + UnusedMemoryMarginBytes, to - UnusedMemoryMarginBytes, use);
            appendSpan(pieces, state, first, last, to - UnusedMemoryMarginBytes, to, Use::Margin);
            stamps.push_back({from, to, generation});
            bytes += to - from - 2 * UnusedMemoryMarginBytes;
            for (auto cell = cellOf(from); cell < to; cell += cellBytes) ++(use == Use::Aside ? state.setAside : state.returns)[cell];
            reached = to;
        }
        if (reached != begin) appendSpan(pieces, state, first, last, reached, end, Use::Used);
    });
    if (stamps.empty()) return 0;
    for (auto& piece : pieces) piece.returned = true;
    GuestAllocations::GuestAllocationsSetUse_nid_no_patch(pieces);
    replaceStamps(state, stamps);
    relist(state);
    (use == Use::Aside ? state.counts.setAsideBytes : state.counts.returnedBytes) += bytes;
    ++(use == Use::Aside ? state.counts.setAsideChanges : state.counts.returnedChanges);
    return bytes;
}

Spans asideSpans(const State& state, const Spans& wanted) {
    constexpr std::uint32_t MostTimes = 6;
    const auto cellBytes = configuredCellBytes.load(std::memory_order_relaxed);
    Spans spans;
    visitUsed(state, [&](std::size_t, std::size_t, std::uint64_t begin, std::uint64_t end) {
        std::uint64_t from = 0;
        std::uint64_t to = 0;
        const auto close = [&] {
            if (to - from >= cellBytes) spans.emplace_back(from, to);
            from = to = 0;
        };
        auto it = std::lower_bound(wanted.begin(), wanted.end(), begin, [](const auto& span, std::uint64_t address) { return span.second <= address; });
        for (; it != wanted.end() && it->first < end; ++it) {
            const auto low = (std::max(begin, it->first) + BlockBytes - 1) / BlockBytes * BlockBytes;
            const auto high = std::min(end, it->second) / BlockBytes * BlockBytes;
            for (auto at = low; at < high;) {
                const auto next = std::min(high, cellOf(at) + cellBytes);
                const auto found = state.setAside.find(cellOf(at));
                if ((found != state.setAside.end() && found->second >= MostTimes) || !GuestMemory::Watched(at, static_cast<std::size_t>(next - at))) {
                    close();
                } else {
                    if (at != to) close();
                    if (to == 0) from = at;
                    to = next;
                }
                at = next;
            }
        }
        close();
    });
    return spans;
}

void joinSpans(Spans& spans) {
    std::sort(spans.begin(), spans.end());
    std::size_t kept = 0;
    for (const auto& span : spans) {
        if (span.first >= span.second) continue;
        if (kept != 0 && span.first <= spans[kept - 1].second) spans[kept - 1].second = std::max(spans[kept - 1].second, span.second);
        else spans[kept++] = span;
    }
    spans.resize(kept);
}

bool touchesMonitor(const State& state, std::uint64_t begin, std::uint64_t end) {
    const auto it = std::lower_bound(state.monitors.begin(), state.monitors.end(), begin, [](const Monitor& monitor, std::uint64_t address) { return monitor.watchEnd < address; });
    return it != state.monitors.end() && it->watchBegin <= end;
}

bool classifyChanges(State& state) {
    constexpr std::size_t MostKnown = 262144;
    if (state.listed == 0 || state.known.size() > MostKnown) return false;
    state.changes.clear();
    std::uint64_t changed = 0;
    if (!GuestAllocations::GuestAllocationsChangesSince_nid_no_patch(state.listed, state.changes, changed)) return false;
    std::sort(state.changes.begin(), state.changes.end());
    std::size_t kept = 0;
    for (const auto& change : state.changes) {
        if (touchesMonitor(state, change.first, change.second)) return false;
        if (kept != 0 && change.first <= state.changes[kept - 1].second) state.changes[kept - 1].second = std::max(state.changes[kept - 1].second, change.second);
        else state.changes[kept++] = change;
    }
    state.changes.resize(kept);
    std::uint64_t listed = 0;
    GuestAllocations::GuestAllocationsUseEntriesIn_nid_no_patch(state.changes, state.entries, listed);
    if (listed != changed) return false;
    if (!state.monitors.empty() && std::any_of(state.changes.begin(), state.changes.end(), [](const auto& change) { return DirectMemoryAliased_nid_postfix(static_cast<std::uintptr_t>(change.first), static_cast<std::size_t>(change.second - change.first)); })) return false;
    if (settleEntries(state)) relist(state);
    else state.listed = listed;
    return true;
}

void classify(State& state) {
    const auto from = thresholdBytes.load(std::memory_order_relaxed);
    if (from == 0 || GuestAllocations::GuestAllocationsGeneration_nid_postfix() == state.listed) return;
    if (crossed.load(std::memory_order_relaxed) && classifyChanges(state)) return;
    std::uint64_t mapped = 0;
    std::uint64_t listed = 0;
    GuestAllocations::GuestAllocationsUseEntries_nid_no_patch(state.entries, listed, mapped);
    if (!crossed.load(std::memory_order_relaxed)) {
        std::uint64_t total = 0;
        for (const auto& entry : state.entries) total += entry.gpu ? entry.bytes : 0;
        if (total < from) {
            state.listed = listed;
            return;
        }
        crossed.store(true, std::memory_order_release);
    }
    std::unordered_map<std::uint64_t, std::uint64_t> known;
    for (const auto& entry : state.entries) {
        if (entry.use == Use::Unsettled && recognized(state, entry)) known.emplace(entry.address, entry.serial);
    }
    state.known = std::move(known);
    settleEntries(state);
    relist(state);
    Spans unwatched;
    for (const auto& monitor : state.monitors) {
        if (!GuestMemory::Watched(monitor.watchBegin, static_cast<std::size_t>(monitor.watchEnd - monitor.watchBegin))) unwatched.emplace_back(monitor.begin, monitor.end);
    }
    takeIntoUse(state, unwatched, state.counts.unwatchedBytes, nullptr);
}

void settleWritten(State& state) {
    if (state.monitors.empty()) return;
    Spans used;
    Spans written;
    bool walk = true;
#ifdef __APPLE__
    const auto reopened = std::exchange(state.open, {});
    if (reopened.empty() && GuestWriteWatch::GuestWriteWatchGuardedWrites_nid_no_patch() == state.guardedWrites) return;
    const ReleaseMeter meter(state.counts);
    static std::array<std::uintptr_t, GuestWriteWatch::GuardedWriteRing::Slots> blocks;
    std::size_t count = 0;
    walk = !GuestWriteWatch::GuestWriteWatchTakeGuardedWrites_nid_no_patch(&state.guardedWrites, blocks.data(), blocks.size(), &count);
    std::sort(blocks.begin(), blocks.begin() + static_cast<std::ptrdiff_t>(count));
    for (std::size_t index = 0; index < count; ++index) {
        if (!written.empty() && blocks[index] <= written.back().second) written.back().second = std::max<std::uint64_t>(written.back().second, blocks[index] + BlockBytes);
        else written.emplace_back(blocks[index], blocks[index] + BlockBytes);
    }
    written.insert(written.end(), reopened.begin(), reopened.end());
    for (const auto& [begin, end] : written) {
        visitMonitors(state, begin, end, [&](const Monitor& monitor, std::uint64_t from, std::uint64_t to) {
            guard(from, to, true);
            if (GuestMemory::CollectWritesUncached(from, static_cast<std::size_t>(to - from)) == 0) addCells(monitor, from, to, used);
        });
        checkWritten(state, begin, end, used);
    }
#endif
    if (walk) {
        for (const auto& monitor : state.monitors) guard(monitor.watchBegin, monitor.watchEnd, true);
        for (auto& stamp : state.stamps) {
            bool aside = false;
            visitMonitors(state, stamp.begin, stamp.end, [&](const Monitor& monitor, std::uint64_t, std::uint64_t) { aside = aside || monitor.aside; });
            if (aside) {
                if (GuestMemory::CollectWritesUncached(stamp.begin, static_cast<std::size_t>(stamp.end - stamp.begin)) == 0) visitMonitors(state, stamp.begin, stamp.end, [&](const Monitor& monitor, std::uint64_t from, std::uint64_t to) { addCells(monitor, from, to, used); });
                else if (storedSinceSetAside(state, stamp.begin, stamp.end)) checkWritten(state, stamp.begin, stamp.end, used);
                continue;
            }
            const auto generation = GuestMemory::ChangedSince(stamp.begin, static_cast<std::size_t>(stamp.end - stamp.begin), stamp.generation, written);
            if (generation == 0) {
                visitMonitors(state, stamp.begin, stamp.end, [&](const Monitor& monitor, std::uint64_t from, std::uint64_t to) { addCells(monitor, from, to, used); });
                continue;
            }
            stamp.generation = generation;
            for (const auto& [begin, end] : written) checkWritten(state, begin, end, used);
        }
    }
    std::sort(used.begin(), used.end());
    Spans cells;
    for (const auto& [begin, end] : used) {
        if (!cells.empty() && begin <= cells.back().second) cells.back().second = std::max(cells.back().second, end);
        else cells.emplace_back(begin, end);
    }
    takeIntoUse(state, cells, state.counts.writtenBytes, &state.counts.writtenChanges);
}

std::uint64_t keepOut(State& state, const std::function<void()>& finishGpuWork, std::uint64_t leastBytes, Use use, const std::function<Spans(const State&)>& find) {
    Spans spans;
    {
        std::lock_guard lock(state.mutex);
        classify(state);
        listEntries(state);
        spans = find(state);
    }
    std::uint64_t bytes = 0;
    for (const auto& [begin, end] : spans) bytes += end - begin;
    if (bytes == 0 || bytes < leastBytes) return 0;
    finishGpuWork();
    std::lock_guard lock(state.mutex);
    classify(state);
    settleWritten(state);
    listEntries(state);
    const auto kept = keepSpansOut(state, spans, use);
    if (kept != 0) GuestMemory::BreakProofs();
    return kept;
}

bool profiled() {
    static const bool enabled = std::getenv("APS5_PROFILE_DRAW") != nullptr;
    return enabled;
}

void noteAccess(State& state, std::uint64_t address, std::uint64_t bytes, std::uint64_t taken, const char* user) {
    constexpr std::uint64_t LargeBytes = std::uint64_t{8} << 20u;
    constexpr std::uint32_t MostLines = 64;
    if (taken < LargeBytes || state.largeAccesses >= MostLines || !profiled()) return;
    ++state.largeAccesses;
    AgcDriver::ProfilePrint_nid_no_patch("[unused-memory] 0x%llx+0x%llx took %.1f MiB into use for %s\n", static_cast<unsigned long long>(address), static_cast<unsigned long long>(bytes), static_cast<double>(taken) / 1048576.0, user);
}

void report(State& state) {
    if (!profiled()) return;
    const auto now = std::chrono::steady_clock::now();
    if (now - state.reported < std::chrono::seconds(10)) return;
    state.reported = now;
    const auto mib = [](std::uint64_t bytes) { return static_cast<double>(bytes) / 1048576.0; };
    const auto& counts = state.counts;
    AgcDriver::ProfilePrint_nid_no_patch("[unused-memory] %.1f MiB in %llu spans kept out of the imports; so far probed %.1f MiB, found unused %.1f MiB; taken into use after a write %.1f MiB (%llu times), for an access %.1f MiB (%llu times), unwatched %.1f MiB; found zeros after writes in %.1f MiB, gave back %.1f MiB while the footprint fell by %.1f MiB; returned %.1f MiB of zeros %llu times; %.1f MiB of textures in %llu spans set aside, %.1f MiB in %llu times so far, %llu read through an address, %.1f MiB of them seen as written without a store\n", mib(counts.unusedBytes),
        static_cast<unsigned long long>(counts.spans), mib(counts.probedBytes), mib(counts.foundUnusedBytes), mib(counts.writtenBytes), static_cast<unsigned long long>(counts.writtenChanges), mib(counts.accessedBytes), static_cast<unsigned long long>(counts.accessedChanges),
        mib(counts.unwatchedBytes), mib(counts.zeroBytes), mib(counts.releasedBytes), counts.footprintFellMib, mib(counts.returnedBytes), static_cast<unsigned long long>(counts.returnedChanges), mib(counts.asideBytes), static_cast<unsigned long long>(counts.asideSpans), mib(counts.setAsideBytes), static_cast<unsigned long long>(counts.setAsideChanges), static_cast<unsigned long long>(counts.asideReads), mib(counts.asideUntouchedBytes));
}

}

void SetUnusedMemory(std::uint64_t fromBytes, std::uint64_t cellBytes) {
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    if (fromBytes == 0) {
        Spans all;
        for (const auto& monitor : state.monitors) all.emplace_back(monitor.begin, monitor.end);
        std::uint64_t bytes = 0;
        takeIntoUse(state, all, bytes, nullptr);
        state.returns.clear();
        state.setAside.clear();
        crossed.store(false, std::memory_order_release);
    }
    thresholdBytes.store(fromBytes, std::memory_order_release);
    configuredCellBytes.store(cellBytes != 0 ? cellBytes : DefaultCellBytes, std::memory_order_release);
    state.listed = 0;
}

bool UnusedMemoryActive() {
    return thresholdBytes.load(std::memory_order_acquire) != 0 && crossed.load(std::memory_order_acquire);
}

bool UnusedMemorySettled() {
    if (thresholdBytes.load(std::memory_order_acquire) == 0) return true;
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    return state.listed == GuestAllocations::GuestAllocationsGeneration_nid_postfix();
}

void ClassifyUnusedMemory() {
    if (thresholdBytes.load(std::memory_order_acquire) == 0) return;
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    classify(state);
}

void SettleUnusedMemory() {
    if (thresholdBytes.load(std::memory_order_acquire) == 0) return;
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    classify(state);
    settleWritten(state);
    report(state);
}

bool OverlapsUnusedMemory(std::uint64_t address, std::uint64_t bytes) {
    if (bytes == 0 || unusedBytes.load(std::memory_order_acquire) == 0) return false;
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    bool overlaps = false;
    visitMonitors(state, address, address + bytes, [&](const Monitor&, std::uint64_t, std::uint64_t) { overlaps = true; });
    return overlaps;
}

bool TakeMemoryIntoUse(std::uint64_t address, std::uint64_t bytes, const char* user) {
    if (bytes == 0 || unusedBytes.load(std::memory_order_acquire) == 0) return false;
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    Spans used;
    visitMonitors(state, address, address + bytes, [&](const Monitor& monitor, std::uint64_t from, std::uint64_t to) { addCells(monitor, from, to, used); });
    const auto before = state.counts.accessedBytes;
    takeIntoUse(state, used, state.counts.accessedBytes, &state.counts.accessedChanges);
    noteAccess(state, address, bytes, state.counts.accessedBytes - before, user);
    return !used.empty();
}

bool TakeReadMemoryIntoUse(std::uint64_t address, std::uint64_t bytes) {
    if (bytes == 0 || address > std::numeric_limits<std::uint64_t>::max() - bytes) return false;
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    const auto cellBytes = configuredCellBytes.load(std::memory_order_relaxed);
    bool known = false;
    for (auto cell = cellOf(address); cell < address + bytes; cell += cellBytes) {
        const auto found = state.setAside.find(cell);
        if (found == state.setAside.end()) continue;
        found->second = StaysInUse;
        known = true;
    }
    if (!known) return false;
    ++state.counts.asideReads;
    Spans used;
    visitMonitors(state, address, address + bytes, [&](const Monitor& monitor, std::uint64_t from, std::uint64_t to) {
        if (monitor.aside) addCells(monitor, from, to, used);
    });
    takeIntoUse(state, used, state.counts.accessedBytes, &state.counts.accessedChanges);
    return true;
}

std::uint64_t ReturnEmptyMemory(const std::function<void()>& finishGpuWork, std::uint64_t leastBytes) {
    if (!UnusedMemoryActive()) return 0;
    const auto started = std::chrono::steady_clock::now();
    const auto returned = keepOut(Shared(), finishGpuWork, leastBytes, Use::Unused, emptySpans);
    if (returned != 0) std::fprintf(stderr, "[unused-memory] gave back %.1f MiB of the title's memory that holds only zeros, in %.0f ms\n", static_cast<double>(returned) / 1048576.0, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    return returned;
}

std::uint64_t SetMemoryAside(MemorySpans spans, const std::function<void()>& finishGpuWork, std::uint64_t leastBytes) {
    if (!UnusedMemoryActive()) return 0;
    const auto started = std::chrono::steady_clock::now();
    joinSpans(spans);
    std::uint64_t wanted = 0;
    for (const auto& [begin, end] : spans) wanted += end - begin;
    const auto kept = keepOut(Shared(), finishGpuWork, leastBytes, Use::Aside, [&](const State& state) { return asideSpans(state, spans); });
    if (kept != 0) std::fprintf(stderr, "[unused-memory] set %.1f MiB aside that hold only textures, of %.1f MiB the sampled textures were read from, in %.0f ms\n", static_cast<double>(kept) / 1048576.0, static_cast<double>(wanted) / 1048576.0, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    return kept;
}

UnusedMemoryCounts UnusedMemoryTotals() {
    auto& state = Shared();
    std::lock_guard lock(state.mutex);
    return state.counts;
}

}
