#include "prx/libSceAgcDriver/Graphics/include/GpuPace.hpp"
#include "prx/libSceAgcDriver/Graphics/include/SpirvLoops.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <spirv/unified1/spirv.hpp>
#include <utility>

namespace AgcDriver::Graphics {

namespace {

constexpr std::int64_t NoOverride = -1;
constexpr double NotTried = 1e12;
constexpr std::size_t MostListed = 12;
std::atomic<std::int64_t> slowBatchForTest{NoOverride};

std::string argumentText(std::uint64_t address, std::size_t count, const GpuPace::ReadArguments& read) {
    std::array<std::uint32_t, 5> values{};
    const auto words = std::span(values).first(std::min(count, values.size()));
    if (!read || address == 0 || !read(address, words)) return {};
    std::string text = " with arguments";
    for (const auto value : words) text += " " + std::to_string(value);
    return text;
}

std::string describe(const GpuWork& work, const GpuPace::ReadArguments& read = {}) {
    char text[200];
    const auto program = static_cast<unsigned long long>(work.program);
    const auto variant = static_cast<unsigned long long>(work.variant);
    if (work.indirect) std::snprintf(text, sizeof(text), "0x%llx indirect, %zu SPIR-V words, variant %llx", program, work.words, variant);
    else std::snprintf(text, sizeof(text), "0x%llx %ux%ux%u in %u parts, %zu SPIR-V words, variant %llx", program, work.x, work.y, work.z, work.parts, work.words, variant);
    return text + (work.indirect ? argumentText(work.arguments, 3, read) : std::string());
}

std::string describe(const GpuDraw& draw, const GpuPace::ReadArguments& read) {
    char text[200];
    std::snprintf(text, sizeof(text), "%ux vertex %llx pixel %llx", draw.repeats, static_cast<unsigned long long>(draw.vertex), static_cast<unsigned long long>(draw.pixel));
    if (draw.arguments != 0) return std::string(text) + " indirect" + argumentText(draw.arguments, 5, read);
    return std::string(text) + " " + std::to_string(draw.count) + "x" + std::to_string(draw.instances);
}

template <typename Item>
std::string lastOf(const std::vector<Item>& items, std::size_t most, const GpuPace::ReadArguments& read) {
    std::string text;
    const auto first = items.size() > most ? items.size() - most : 0;
    for (auto at = first; at < items.size(); ++at) text += (at == first ? " (last " : "; ") + describe(items[at], read);
    if (!items.empty()) text += ")";
    return text;
}

bool tuningEnabled() {
    static const bool enabled = std::getenv("APS5_NO_SLOW_DISPATCH_PARTS") == nullptr;
    return enabled;
}

bool inOneRow(const GpuWork& work) {
    return work.y == 1 && work.z == 1;
}

const char* waitingText(Waiting waiting) {
    return waiting == Waiting::Chain ? "each group waits for the one before it" : waiting == Waiting::Links ? "its loops follow links in memory" : "its groups wait on a shared work list";
}

double milliseconds(GpuPace::Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

}

Waiting FindWaiting(std::span<const std::uint32_t> spirv) {
    const SpirvLoops analysis(spirv);
    const auto& loops = analysis.EntryLoops();
    if (std::any_of(loops.begin(), loops.end(), [&](const SpirvLoop& loop) { return analysis.InLoop(loop).atomics; })) return Waiting::WorkList;
    if (std::any_of(loops.begin(), loops.end(), [&](const SpirvLoop& loop) { return analysis.WaitsForOthers(loop); })) return Waiting::Chain;
    if (std::any_of(loops.begin(), loops.end(), [&](const SpirvLoop& loop) { return analysis.FollowsMemory(loop); })) return Waiting::Links;
    return Waiting::None;
}

std::vector<DispatchPart> SplitDispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint32_t parts) {
    const std::array<std::uint32_t, 3> groups{x, y, z};
    const auto axis = static_cast<std::size_t>(std::max_element(groups.begin(), groups.end()) - groups.begin());
    const auto wanted = std::clamp<std::uint32_t>(parts, 1u, std::max(groups[axis], 1u));
    std::vector<DispatchPart> split;
    split.reserve(wanted);
    std::uint32_t begin = 0;
    for (std::uint32_t part = 0; part < wanted; ++part) {
        const auto end = static_cast<std::uint32_t>(static_cast<std::uint64_t>(groups[axis]) * (part + 1u) / wanted);
        DispatchPart piece{{0u, 0u, 0u}, groups};
        piece.base[axis] = begin;
        piece.count[axis] = end - begin;
        split.push_back(piece);
        begin = end;
    }
    return split;
}

std::chrono::milliseconds GpuPace::SlowBatch() {
    if (const auto forced = slowBatchForTest.load(std::memory_order_relaxed); forced != NoOverride) return std::chrono::milliseconds(forced);
    static const auto configured = [] {
#ifdef __APPLE__
        constexpr long long Default = 250;
#else
        constexpr long long Default = 0;
#endif
        const char* text = std::getenv("APS5_SLOW_BATCH_MS");
        const auto parsed = text != nullptr && *text != '\0' ? std::strtoll(text, nullptr, 10) : Default;
        return std::chrono::milliseconds(std::clamp<long long>(parsed, 0, 60000));
    }();
    return configured;
}

void GpuPace::OverrideSlowBatchForTest(std::optional<std::chrono::milliseconds> slowBatch) {
    slowBatchForTest.store(slowBatch ? slowBatch->count() : NoOverride, std::memory_order_relaxed);
}

void GpuPace::Submitted(std::uint64_t serial, std::vector<GpuWork> work, std::uint32_t draws, Clock::time_point at, std::vector<GpuDraw> drawn, bool costed) {
    std::lock_guard lock(mutex);
    for (const auto& ran : work) {
        trail.push_back(ran);
        std::erase_if(recent, [&](const GpuWork& other) { return other.program == ran.program; });
        recent.push_back(ran);
    }
    if (trail.size() > KeptTrail) trail.erase(trail.begin(), trail.end() - KeptTrail);
    if (recent.size() > KeptRecent) recent.erase(recent.begin(), recent.end() - KeptRecent);
    entries.push_back({serial, std::move(work), draws, at, std::move(drawn), costed});
}

void GpuPace::Completed(std::uint64_t serial, Clock::time_point at) {
    std::lock_guard lock(mutex);
    const auto end = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) { return entry.serial > serial; });
    if (end == entries.begin()) return;
    const auto started = std::max(entries.front().submittedAt, completedAt);
    completedAt = at;
    const auto duration = at > started ? at - started : Clock::duration{};
    if (at > started) settle(entries.begin(), end, duration, at);
    if (finished.size() == KeptGroups) finished.pop_front();
    finished.push_back({{std::make_move_iterator(entries.begin()), std::make_move_iterator(entries.begin() + (end - entries.cbegin()))}, duration, at});
    entries.erase(entries.begin(), end);
}

void GpuPace::addCost(std::deque<Entry>::const_iterator begin, std::deque<Entry>::const_iterator end, Clock::duration duration) {
    if (!std::all_of(begin, end, [](const Entry& entry) { return entry.costed; })) {
        if (costs.empty()) return;
        costsDone.clear();
        for (auto& [what, cost] : costs) costsDone.push_back(std::move(cost));
        costs.clear();
        std::ranges::sort(costsDone, [](const Cost& left, const Cost& right) { return left.milliseconds > right.milliseconds; });
        return;
    }
    std::string what;
    for (auto entry = begin; entry != end; ++entry) {
        const auto commands = entry->work.size() + entry->draws;
        if (!what.empty()) what += " + ";
        if (commands > 1) what += std::to_string(commands) + " commands together";
        else if (!entry->work.empty()) what += "dispatch " + describe(entry->work.front());
        else if (!entry->drawn.empty()) what += "draw " + describe(entry->drawn.front(), {});
        else what += "copies and labels";
    }
    auto& cost = costs[what];
    cost.what = what;
    cost.milliseconds += milliseconds(duration);
    ++cost.batches;
}

std::vector<GpuPace::Cost> GpuPace::TakeCosts() {
    std::lock_guard lock(mutex);
    return std::exchange(costsDone, {});
}

void GpuPace::settle(std::deque<Entry>::const_iterator begin, std::deque<Entry>::const_iterator end, Clock::duration duration, Clock::time_point at) {
    addCost(begin, end, duration);
    const bool slow = duration >= slowBatch;
    const bool fast = duration < slowBatch / FastShare;
    std::unordered_map<std::uint64_t, std::pair<const GpuWork*, std::uint32_t>> ran;
    std::uint32_t draws = 0;
    for (auto entry = begin; entry != end; ++entry) {
        draws += entry->draws;
        for (const auto& work : entry->work) {
            auto& [first, count] = ran[work.program];
            if (first == nullptr) first = &work;
            ++count;
        }
    }
    const bool single = ran.size() == 1 && draws == 0;
    if (single || duration < slowBatch / MeasuredShare) {
        for (const auto& [address, seen] : ran) {
            if (tried.insert(address).second && seen.first->waiting != Waiting::None) std::fprintf(stderr, "[slow-gpu] program %s: %s\n", describe(*seen.first).c_str(), waitingText(seen.first->waiting));
        }
    }
    if (single && ran.begin()->second.second == 1) tune(*ran.begin()->second.first, duration);
    for (const auto& [address, seen] : ran) {
        if (slow || (single && duration >= slowBatch / MeasuredShare)) {
            auto& program = programs[address];
            program.fast = 0;
            if (!single) continue;
            program.measured = true;
            if (program.printed != Clock::time_point{} && at - program.printed < std::chrono::seconds(10)) continue;
            program.printed = at;
            std::fprintf(stderr, "[slow-gpu] program %s: %.0f ms in %u dispatches alone in a batch\n", describe(*seen.first).c_str(), milliseconds(duration), seen.second);
        } else if (const auto found = programs.find(address); found != programs.end()) {
            found->second.fast = fast ? found->second.fast + 1 : 0;
            if (found->second.fast >= FastBatches) programs.erase(found);
        }
    }
    alone.store(programs.size() + tunings.size(), std::memory_order_release);
}

void GpuPace::tune(const GpuWork& work, Clock::duration duration) {
    if (work.indirect || !work.divisible || work.waiting == Waiting::Chain || !tuningEnabled()) return;
    auto found = tunings.find(tuningKey(work));
    if (found == tunings.end()) {
        if (duration < slowBatch / MeasuredShare || std::max({work.x, work.y, work.z}) < PartCounts[1]) return;
        if (work.parts == 1) {
            tunings[tuningKey(work)].milliseconds[0] = milliseconds(duration);
        } else if (work.parts == PartCounts[1]) {
            auto& tuning = tunings[tuningKey(work)];
            tuning.milliseconds[0] = NotTried;
            tuning.milliseconds[1] = milliseconds(duration);
            tuning.next = 2;
        }
        return;
    }
    auto& tuning = found->second;
    const auto taken = milliseconds(duration);
    if (tuning.Done()) {
        if (tuning.repeats == MostRepeats || work.parts != PartCounts[tuning.best] || duration < slowBatch / MeasuredShare || taken < tuning.milliseconds[tuning.best] * 2) return;
        tuning.milliseconds[0] = tuning.best == 0 ? taken : NotTried;
        tuning.next = 1;
        ++tuning.repeats;
        return;
    }
    if (work.parts != PartCounts[tuning.Current()]) return;
    const bool checked = tuning.wholeAgain;
    if (checked) {
        tuning.milliseconds[0] = std::min(tuning.milliseconds[0], taken);
        tuning.wholeAgain = false;
    } else {
        tuning.milliseconds[tuning.next++] = taken;
    }
    if (!tuning.Done()) return;
    tuning.best = static_cast<std::size_t>(std::min_element(tuning.milliseconds.begin(), tuning.milliseconds.end()) - tuning.milliseconds.begin());
    if (tuning.best != 0 && !checked && tuning.milliseconds[tuning.best] > tuning.milliseconds[0] * 0.5) {
        tuning.wholeAgain = true;
        return;
    }
    if (tuning.milliseconds[tuning.best] > tuning.milliseconds[0] * 0.8) tuning.best = 0;
    std::string times;
    for (std::size_t index = 0; index < PartCounts.size(); ++index) {
        char text[48];
        if (tuning.milliseconds[index] >= NotTried) std::snprintf(text, sizeof(text), "%u: not tried", PartCounts[index]);
        else std::snprintf(text, sizeof(text), "%s%u: %.0f ms", index == 0 ? "" : ", ", PartCounts[index], tuning.milliseconds[index]);
        times += text;
    }
    std::fprintf(stderr, "[slow-gpu] program %s: time by parts %s; keeps %u\n", describe(work).c_str(), times.c_str(), PartCounts[tuning.best]);
}

bool GpuPace::Alone(const GpuWork& work) const {
    if (alone.load(std::memory_order_acquire) == 0) return false;
    std::lock_guard lock(mutex);
    if (programs.contains(work.program)) return true;
    if (work.indirect) return false;
    const auto tuning = tunings.find(tuningKey(work));
    return tuning != tunings.end() && !tuning->second.Done();
}

bool GpuPace::Untried(std::uint64_t program) const {
    std::lock_guard lock(mutex);
    return !tried.contains(program);
}

std::uint32_t GpuPace::Parts(const GpuWork& work) const {
    if (work.indirect || !work.divisible || !tuningEnabled()) return 1;
    if (work.waiting == Waiting::Chain) return inOneRow(work) ? std::clamp(work.x, 1u, MostChainParts) : 1;
    if (work.waiting == Waiting::None && alone.load(std::memory_order_acquire) == 0) return 1;
    std::lock_guard lock(mutex);
    const auto tuning = tunings.find(tuningKey(work));
    if (tuning == tunings.end()) return (work.waiting == Waiting::WorkList || work.waiting == Waiting::Links) && inOneRow(work) && work.x >= WorkListGroups ? PartCounts[1] : 1;
    return PartCounts[tuning->second.Current()];
}

bool GpuPace::TakeReport(std::uint64_t program) {
    if (alone.load(std::memory_order_acquire) == 0) return false;
    std::lock_guard lock(mutex);
    const auto found = programs.find(program);
    if (found == programs.end() || !found->second.measured || reports.size() >= ReportedPrograms) return false;
    return reports.insert(program).second;
}

std::string GpuPace::Unfinished(Clock::time_point now) const {
    constexpr std::size_t MostBatches = 4;
    std::lock_guard lock(mutex);
    std::string text;
    for (std::size_t index = 0; index < std::min(entries.size(), MostBatches); ++index) {
        const auto& entry = entries[index];
        const auto started = index == 0 ? std::max(entry.submittedAt, completedAt) : entry.submittedAt;
        char line[200];
        std::snprintf(line, sizeof(line), "%s batch %llu, %s %.0f ms ago, %u draws", index == 0 ? "running:" : "; then", static_cast<unsigned long long>(entry.serial), index == 0 ? "started" : "submitted", milliseconds(now - started), entry.draws);
        text += line + lastOf(entry.drawn, MostListed, {}) + " and " + std::to_string(entry.work.size()) + " dispatches" + lastOf(entry.work, MostListed, {});
    }
    if (entries.size() > MostBatches) text += "; " + std::to_string(entries.size() - MostBatches) + " more batches";
    return text;
}

std::string GpuPace::Finished(Clock::time_point now, const ReadArguments& read) const {
    constexpr std::size_t MostBatches = 3;
    std::lock_guard lock(mutex);
    std::string text;
    for (auto group = finished.rbegin(); group != finished.rend(); ++group) {
        char line[200];
        std::snprintf(line, sizeof(line), "[slow-gpu] finished %.0f ms ago after %.0f ms:", milliseconds(now - group->at), milliseconds(group->duration));
        text += line;
        for (std::size_t index = 0; index < std::min(group->batches.size(), MostBatches); ++index) {
            const auto& batch = group->batches[index];
            text += std::string(index == 0 ? " batch " : "; batch ") + std::to_string(batch.serial) + ", " + std::to_string(batch.draws) + " draws" + lastOf(batch.drawn, MostListed, read) + " and " + std::to_string(batch.work.size()) + " dispatches" + lastOf(batch.work, MostListed, read);
        }
        if (group->batches.size() > MostBatches) text += "; " + std::to_string(group->batches.size() - MostBatches) + " more batches";
        text += "\n";
    }
    return text;
}

std::string GpuPace::Trail() const {
    std::lock_guard lock(mutex);
    std::string text;
    for (std::size_t at = trail.size() - std::min(trail.size(), ListedTrail); at < trail.size();) {
        const auto& work = trail[at];
        std::size_t repeats = 1;
        const auto same = [&](const GpuWork& other) { return other.program == work.program && other.x == work.x && other.y == work.y && other.z == work.z && other.indirect == work.indirect; };
        while (at + repeats < trail.size() && same(trail[at + repeats])) ++repeats;
        char part[96];
        if (work.indirect) std::snprintf(part, sizeof(part), "%s0x%llx indirect", text.empty() ? "" : ", ", static_cast<unsigned long long>(work.program));
        else std::snprintf(part, sizeof(part), "%s0x%llx %ux%ux%u", text.empty() ? "" : ", ", static_cast<unsigned long long>(work.program), work.x, work.y, work.z);
        text += part;
        if (repeats > 1) text += " (" + std::to_string(repeats) + " times)";
        at += repeats;
    }
    return text;
}

std::vector<GpuWork> GpuPace::Suspects() const {
    std::lock_guard lock(mutex);
    const auto longest = std::max_element(finished.begin(), finished.end(), [](const Group& left, const Group& right) { return left.duration < right.duration; });
    const Entry* batch = !entries.empty() ? &entries.front() : longest != finished.end() && longest->duration >= slowBatch && !longest->batches.empty() ? &longest->batches.front() : nullptr;
    std::vector<GpuWork> suspects;
    const auto add = [&](const GpuWork& work) {
        if (suspects.size() < MostSuspects && std::none_of(suspects.begin(), suspects.end(), [&](const GpuWork& other) { return other.program == work.program; })) suspects.push_back(work);
    };
    if (batch != nullptr) std::for_each(batch->work.rbegin(), batch->work.rend(), add);
    std::for_each(recent.rbegin(), recent.rend(), add);
    return suspects;
}

std::vector<GpuWork> GpuPace::lastWorks(std::uint64_t code) const {
    const auto found = code == 0 ? trail.rbegin() : std::find_if(trail.rbegin(), trail.rend(), [&](const GpuWork& work) { return work.code == code; });
    const auto count = std::min<std::size_t>(static_cast<std::size_t>(trail.rend() - found), DescribedTrail);
    return {found.base() - static_cast<std::ptrdiff_t>(count), found.base()};
}

std::string GpuPace::Describe(std::span<const GpuWork> works, const ReadArguments& read, std::size_t mostBytes) {
    constexpr std::size_t ConstantBytes = 256;
    constexpr std::size_t LineWords = 48;
    std::string text;
    std::map<std::uint64_t, std::size_t> regions;
    std::vector<std::vector<std::uint64_t>> bound;
    const auto add = [&](std::uint64_t address, std::size_t bytes) {
        auto& known = regions[address];
        known = std::max(known, bytes);
        bound.back().push_back(address);
    };
    for (const auto& work : works) {
        bound.emplace_back();
        char line[160];
        std::snprintf(line, sizeof(line), "[slow-gpu] inputs of 0x%llx%s", static_cast<unsigned long long>(work.program), work.indirect ? " indirect" : "");
        text += line + (work.indirect ? argumentText(work.arguments, 3, read) : " " + std::to_string(work.x) + "x" + std::to_string(work.y) + "x" + std::to_string(work.z));
        const auto inputs = work.inputs != nullptr ? std::span<const std::uint32_t>(*work.inputs) : std::span<const std::uint32_t>{};
        for (std::size_t at = 0; at + 1u < inputs.size() && at + 2u + inputs[at + 1u] <= inputs.size(); at += 2u + inputs[at + 1u]) {
            const auto words = inputs.subspan(at + 2u, inputs[at + 1u]);
            text += inputs[at] == GpuInput::Buffers ? " buffers" : " constants";
            for (const auto word : words) {
                std::snprintf(line, sizeof(line), " %x", word);
                text += line;
            }
            if (inputs[at] == GpuInput::Buffers) {
                for (std::size_t index = 0; index + GpuInput::DescriptorWords <= words.size(); index += GpuInput::DescriptorWords) {
                    const auto stride = (words[index + 1u] >> 16u) & 0x3fffu;
                    add(words[index] | static_cast<std::uint64_t>(words[index + 1u] & 0xffffu) << 32u, static_cast<std::size_t>(words[index + 2u]) * std::max(stride, 1u));
                }
            } else if (words.size() > 1u && words[1] != 0u && words[1] < 0x10000u) add((words[0] & ~std::uint64_t{3}) | static_cast<std::uint64_t>(words[1]) << 32u, ConstantBytes);
        }
        text += "\n";
    }
    std::size_t total = 0;
    std::vector<std::uint32_t> words;
    std::vector<std::pair<std::uint64_t, std::size_t>> nearest;
    for (const bool chains : {true, false}) {
        for (auto index = works.size(); index-- != 0;) {
            if (chains && works[index].waiting != Waiting::Chain) continue;
            for (const auto address : bound[index]) {
                if (const auto region = regions.extract(address); !region.empty()) nearest.emplace_back(address, region.mapped());
            }
        }
    }
    for (const auto& [address, bytes] : nearest) {
        char line[120];
        const auto size = bytes / sizeof(std::uint32_t);
        words.assign(size, 0u);
        const bool kept = size != 0 && address % sizeof(std::uint32_t) == 0 && bytes <= MostRegionBytes && total + bytes <= mostBytes && read && read(address, words);
        std::snprintf(line, sizeof(line), "[slow-gpu] region 0x%llx+0x%zx%s\n", static_cast<unsigned long long>(address), bytes, kept ? "" : " left out");
        text += line;
        if (!kept) continue;
        total += bytes;
        for (std::size_t at = 0; at < words.size(); at += LineWords) {
            const auto row = std::span(words).subspan(at, std::min(LineWords, words.size() - at));
            if (std::all_of(row.begin(), row.end(), [](std::uint32_t word) { return word == 0u; })) continue;
            std::snprintf(line, sizeof(line), "[slow-gpu] shader part of region 0x%llx %zx ", static_cast<unsigned long long>(address), at * sizeof(std::uint32_t));
            text += line;
            for (const auto word : row) {
                std::snprintf(line, sizeof(line), "%08x", word);
                text += line;
            }
            text += "\n";
        }
    }
    return text;
}

void GpuPace::LoopEnded(std::uint64_t code, const ReadArguments& read) {
    std::vector<GpuWork> works;
    std::string text;
    {
        std::lock_guard lock(mutex);
        const auto holds = [&](const Entry& entry) { return std::any_of(entry.work.begin(), entry.work.end(), [&](const GpuWork& work) { return work.code == code; }); };
        const Entry* batch = nullptr;
        for (const auto& group : finished) {
            for (const auto& entry : group.batches) {
                if (holds(entry)) batch = &entry;
            }
        }
        if (batch == nullptr) {
            const auto found = std::find_if(entries.begin(), entries.end(), holds);
            if (found == entries.end()) return;
            batch = &*found;
        }
        ++endedLoops;
        for (const auto& work : batch->work) programs[work.program].fast = 0;
        alone.store(programs.size() + tunings.size(), std::memory_order_release);
        const auto ended = std::find_if(batch->work.begin(), batch->work.end(), [&](const GpuWork& work) { return work.code == code; });
        const bool rare = endedLoops <= 16 || (endedLoops & (endedLoops - 1u)) == 0;
        if (rare) text = "[slow-gpu] program " + describe(*ended) + " left a loop that did not end, time " + std::to_string(endedLoops) + ", one of " + std::to_string(std::count_if(batch->work.begin(), batch->work.end(), [&](const GpuWork& work) { return work.code == code; })) + " dispatches of it; batch " + std::to_string(batch->serial) + " with " + std::to_string(batch->work.size()) + " dispatches" + lastOf(batch->work, MostListed, read) + "\n";
        if (described < MostDescribed) {
            ++described;
            works = lastWorks(code);
        }
    }
    if (!works.empty()) text += Describe(works, read);
    if (!text.empty()) std::fprintf(stderr, "%s", text.c_str());
}

void GpuPace::ReportLost(Clock::time_point now, const ReadArguments& read, const std::function<void(const GpuWork&)>& reportCode) {
    const std::unique_lock once(lostMutex, std::chrono::seconds(2));
    if (!once.owns_lock() || std::exchange(lost, true)) return;
    const auto text = Unfinished(now);
    std::fprintf(stderr, "[slow-gpu] the GPU stopped; %s\n%s", text.empty() ? "no batch was unfinished" : text.c_str(), Finished(now, read).c_str());
    std::fprintf(stderr, "[slow-gpu] last dispatches in order: %s\n", Trail().c_str());
    std::fflush(stderr);
    if (!reportCode) return;
    std::vector<GpuWork> works;
    {
        std::lock_guard lock(mutex);
        works = lastWorks(0);
    }
    std::fprintf(stderr, "%s", Describe(works, read, MostLostBytes).c_str());
    for (const auto& work : Suspects()) reportCode(work);
    std::fflush(stderr);
}

}
