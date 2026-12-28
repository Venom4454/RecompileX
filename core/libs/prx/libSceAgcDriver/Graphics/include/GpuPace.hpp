#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_GPUPACE_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_GPUPACE_HPP

#include "prx/libSceAgcDriver/Execution/include/Mutex.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace AgcDriver::Graphics {

enum class Waiting : std::uint8_t { None, Links, WorkList, Chain };

struct GpuWork {
    std::uint64_t program = 0;
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t z = 0;
    bool indirect = false;
    std::size_t words = 0;
    std::uint32_t parts = 1;
    bool divisible = true;
    Waiting waiting = Waiting::None;
    std::uint64_t variant = 0;
    std::uint64_t arguments = 0;
    std::uint64_t code = 0;
    std::shared_ptr<const std::vector<std::uint32_t>> inputs;
};

struct GpuInput {
    static constexpr std::uint32_t Buffers = 0;
    static constexpr std::uint32_t Constants = 1;
    static constexpr std::size_t DescriptorWords = 4;
};

struct GpuDraw {
    std::uint64_t vertex = 0;
    std::uint64_t pixel = 0;
    std::uint32_t count = 0;
    std::uint32_t instances = 0;
    std::uint64_t arguments = 0;
    std::uint32_t repeats = 1;
};

Waiting FindWaiting(std::span<const std::uint32_t> spirv);

struct DispatchPart {
    std::array<std::uint32_t, 3> base{};
    std::array<std::uint32_t, 3> count{};
};

std::vector<DispatchPart> SplitDispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint32_t parts);

class GpuPace {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint32_t FastBatches = 8;
    static constexpr std::uint32_t FastShare = 8;
    static constexpr std::uint32_t MeasuredShare = 4;
    static constexpr std::size_t ReportedPrograms = 5;
    static constexpr std::uint32_t MostRepeats = 3;
    static constexpr std::uint32_t WorkListGroups = 64;
    static constexpr std::uint32_t MostChainParts = 4096;
    static constexpr std::size_t KeptGroups = 4;
    static constexpr std::size_t KeptTrail = 256;
    static constexpr std::size_t ListedTrail = 96;
    static constexpr std::size_t DescribedTrail = 120;
    static constexpr std::size_t MostDescribed = 1;
    static constexpr std::size_t MostRegionBytes = std::size_t{4} << 20u;
    static constexpr std::size_t MostDescribedBytes = std::size_t{8} << 20u;
    static constexpr std::size_t MostLostBytes = std::size_t{2} << 20u;
    static constexpr std::size_t KeptRecent = 40;
    static constexpr std::size_t MostSuspects = 48;
    static constexpr std::array<std::uint32_t, 5> PartCounts{1, 8, 32, 16, 4};

    explicit GpuPace(std::chrono::milliseconds slowBatch) : slowBatch(slowBatch) {}

    static std::chrono::milliseconds SlowBatch();
    static void OverrideSlowBatchForTest(std::optional<std::chrono::milliseconds> slowBatch);

    using ReadArguments = std::function<bool(std::uint64_t, std::span<std::uint32_t>)>;

    void Submitted(std::uint64_t serial, std::vector<GpuWork> work, std::uint32_t draws, Clock::time_point at, std::vector<GpuDraw> drawn = {}, bool costed = false);
    void Completed(std::uint64_t serial, Clock::time_point at);
    bool Alone(const GpuWork& work) const;
    bool Untried(std::uint64_t program) const;
    struct Cost {
        std::string what;
        double milliseconds = 0.0;
        std::uint32_t batches = 0;
    };
    std::vector<Cost> TakeCosts();
    std::uint32_t Parts(const GpuWork& work) const;
    bool TakeReport(std::uint64_t program);
    std::string Unfinished(Clock::time_point now) const;
    std::string Finished(Clock::time_point now, const ReadArguments& read = {}) const;
    std::string Trail() const;
    std::vector<GpuWork> Suspects() const;
    void LoopEnded(std::uint64_t code, const ReadArguments& read = {});
    static std::string Describe(std::span<const GpuWork> works, const ReadArguments& read, std::size_t mostBytes = MostDescribedBytes);
    void ReportLost(Clock::time_point now, const ReadArguments& read = {}, const std::function<void(const GpuWork&)>& reportCode = {});

private:
    struct Entry {
        std::uint64_t serial;
        std::vector<GpuWork> work;
        std::uint32_t draws;
        Clock::time_point submittedAt;
        std::vector<GpuDraw> drawn;
        bool costed = false;
    };
    struct Group {
        std::vector<Entry> batches;
        Clock::duration duration{};
        Clock::time_point at{};
    };
    struct Program {
        std::uint32_t fast = 0;
        bool measured = false;
        Clock::time_point printed{};
    };

    struct Tuning {
        std::array<double, PartCounts.size()> milliseconds{};
        std::size_t next = 1;
        std::size_t best = 0;
        bool wholeAgain = false;
        std::uint32_t repeats = 0;
        bool Done() const { return next == PartCounts.size() && !wholeAgain; }
        std::size_t Current() const { return next == PartCounts.size() ? (wholeAgain ? 0u : best) : next; }
    };

    static std::array<std::uint64_t, 4> tuningKey(const GpuWork& work) { return {work.program, work.x, work.y, work.z}; }
    std::vector<GpuWork> lastWorks(std::uint64_t code) const;
    void tune(const GpuWork& work, Clock::duration duration);
    void addCost(std::deque<Entry>::const_iterator begin, std::deque<Entry>::const_iterator end, Clock::duration duration);
    void settle(std::deque<Entry>::const_iterator begin, std::deque<Entry>::const_iterator end, Clock::duration duration, Clock::time_point at);

    const std::chrono::milliseconds slowBatch;
    mutable AgcDriver::Mutex mutex;
    std::deque<Entry> entries;
    std::deque<Group> finished;
    std::deque<GpuWork> trail;
    std::vector<GpuWork> recent;
    std::unordered_set<std::uint64_t> tried;
    std::unordered_map<std::uint64_t, Program> programs;
    std::unordered_set<std::uint64_t> reports;
    std::map<std::array<std::uint64_t, 4>, Tuning> tunings;
    std::map<std::string, Cost> costs;
    std::vector<Cost> costsDone;
    std::atomic<std::size_t> alone{0};
    std::recursive_timed_mutex lostMutex;
    bool lost = false;
    std::size_t described = 0;
    std::uint64_t endedLoops = 0;
    Clock::time_point completedAt{};
};

}

#endif
