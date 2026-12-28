#include "prx/libSceAgcDriver/Graphics/include/GpuPace.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <spirv/unified1/spirv.hpp>
#include <string>
#include <vector>

using namespace AgcDriver::Graphics;

namespace {

int failures = 0;

void Expect(bool condition, const std::string& what) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
}

class Gpu {
public:
    explicit Gpu(std::chrono::milliseconds slow) : pace(slow) {}

    std::uint32_t Parts(std::uint64_t program, std::uint32_t groups = 576) const { return pace.Parts({program, groups, 1, 1}); }

    void RunOne(std::uint64_t program, std::uint32_t groups, long long milliseconds) {
        pace.Submitted(++serial, {{program, groups, 1, 1, false, 100, Parts(program, groups)}}, 0, now);
        now += std::chrono::milliseconds(milliseconds);
        pace.Completed(serial, now);
    }

    void Run(std::vector<std::uint64_t> programs, long long milliseconds, std::uint32_t draws = 0) {
        std::vector<GpuWork> work;
        for (const auto program : programs) work.push_back({program, 1, 2, 3, false, 100});
        pace.Submitted(++serial, std::move(work), draws, now);
        now += std::chrono::milliseconds(milliseconds);
        pace.Completed(serial, now);
    }

    GpuPace pace;
    GpuPace::Clock::time_point now{std::chrono::hours(1)};
    std::uint64_t serial = 0;
};

constexpr std::chrono::milliseconds Slow{250};

void FastBatchesStayTogether() {
    Gpu gpu(Slow);
    for (int batch = 0; batch < 100; ++batch) gpu.Run({1, 2, 3}, 249);
    Expect(!gpu.pace.Alone({1}) && !gpu.pace.Alone({2}) && !gpu.pace.Alone({3}), "a batch under the limit set its programs apart");
}

void SlowProgramStaysAlone() {
    Gpu gpu(Slow);
    gpu.Run({1, 2, 3}, 900);
    Expect(gpu.pace.Alone({1}) && gpu.pace.Alone({2}) && gpu.pace.Alone({3}), "a slow batch did not set all of its programs apart");
    for (std::uint32_t batch = 0; batch < GpuPace::FastBatches; ++batch) {
        gpu.Run({1}, 2);
        gpu.Run({2}, 880);
        gpu.Run({3}, 40);
    }
    Expect(!gpu.pace.Alone({1}), "a program that is fast on its own stays apart");
    Expect(gpu.pace.Alone({2}), "the slow program went back into shared batches");
    Expect(gpu.pace.Alone({3}), "a program that takes a seventh of the limit went back into shared batches");
    Expect(!gpu.pace.Alone({4}), "a program that never ran is set apart");
}

void ProgramThatGrowsIsFound() {
    Gpu gpu(Slow);
    for (int batch = 0; batch < 20; ++batch) gpu.Run({1, 2}, 3);
    gpu.Run({1, 2}, 1125);
    Expect(gpu.pace.Alone({1}) && gpu.pace.Alone({2}), "a program that became slow was not set apart");
}

void WaitingBehindAnotherBatchIsNotCounted() {
    GpuPace pace(Slow);
    const GpuPace::Clock::time_point start{std::chrono::hours(1)};
    pace.Submitted(1, {{1, 1, 1, 1, false, 10}}, 0, start);
    pace.Submitted(2, {{2, 1, 1, 1, true, 10}}, 0, start);
    pace.Completed(1, start + std::chrono::milliseconds(1000));
    pace.Completed(2, start + std::chrono::milliseconds(1005));
    Expect(pace.Alone({1}), "the slow first batch was not found");
    Expect(!pace.Alone({2}), "a batch that waited for the slow one counted the wait as its own");
}

void BatchesThatFinishTogetherAreOne() {
    GpuPace pace(Slow);
    const GpuPace::Clock::time_point start{std::chrono::hours(1)};
    pace.Submitted(1, {{1, 1, 1, 1, false, 10}}, 0, start);
    pace.Submitted(2, {{2, 1, 1, 1, false, 10}}, 0, start);
    pace.Completed(2, start + std::chrono::milliseconds(600));
    Expect(pace.Alone({1}) && pace.Alone({2}), "two batches seen finished at once were not both suspected");
    pace.Completed(2, start + std::chrono::milliseconds(700));
    Expect(pace.Unfinished(start).empty(), "a finished batch is still listed as unfinished");
}

void ReportsNameTheRunningBatch() {
    GpuPace pace(Slow);
    const GpuPace::Clock::time_point start{std::chrono::hours(1)};
    pace.Submitted(7, {{0xabc, 4, 5, 6, false, 1234}}, 2, start);
    pace.Submitted(8, {{0xdef, 0, 0, 0, true, 99}}, 0, start);
    const auto text = pace.Unfinished(start + std::chrono::milliseconds(5000));
    Expect(text.find("running: batch 7, started 5000 ms ago, 2 draws and 1 dispatches (last 0xabc 4x5x6 in 1 parts, 1234 SPIR-V words, variant 0)") == 0, "the running batch is described as: " + text);
    Expect(text.find("then batch 8") != std::string::npos && text.find("0xdef indirect") != std::string::npos, "the waiting batch is missing from: " + text);
}

void LostDeviceNamesTheBatchThatRanLongest() {
    GpuPace pace(Slow);
    const GpuPace::Clock::time_point start{std::chrono::hours(1)};
    const auto at = [&](int milliseconds) { return start + std::chrono::milliseconds(milliseconds); };
    std::uint64_t serial = 0;
    for (int batch = 0; batch < 6; ++batch) {
        pace.Submitted(++serial, {{0x100u + serial, 1, 1, 1}}, 0, at(batch));
        pace.Completed(serial, at(batch + 1));
    }
    GpuWork spinning{0xabc, 0, 0, 0, true, 77};
    spinning.arguments = 0x4000;
    spinning.variant = 0x1234;
    pace.Submitted(++serial, {{0xdef, 8, 8, 1}, spinning, {0xdef, 9, 9, 1}}, 5, at(10), {{0x11, 0x22, 300, 1, 0, 4}, {0x33, 0x44, 0, 0, 0x8000, 1}});
    pace.Submitted(++serial, {{0x999, 1, 1, 1}}, 0, at(20));
    pace.Completed(serial, at(2010));
    const auto text = pace.Finished(at(2015), [](std::uint64_t address, std::span<std::uint32_t> words) {
        std::fill(words.begin(), words.end(), static_cast<std::uint32_t>(address / 0x1000));
        return true;
    });
    Expect(text.find("[slow-gpu] finished 5 ms ago after 2000 ms: batch 7, 5 draws (last 4x vertex 11 pixel 22 300x1; 1x vertex 33 pixel 44 indirect with arguments 8 8 8 8 8) and 3 dispatches (last 0xdef 8x8x1") == 0, "the lost batch is described as: " + text);
    Expect(text.find("0xabc indirect, 77 SPIR-V words, variant 1234 with arguments 4 4 4; 0xdef 9x9x1") != std::string::npos, "the dispatches of the lost batch are missing from: " + text);
    Expect(text.find("; batch 8, 0 draws") != std::string::npos, "the batch after the lost one is missing from: " + text);
    Expect(static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n')) == GpuPace::KeptGroups, "the history has the wrong length: " + text);
    const auto suspects = pace.Suspects();
    Expect(suspects.size() == 9 && suspects[0].program == 0xdef && suspects[1].program == 0xabc && suspects[2].program == 0x999 && suspects[3].program == 0x106, "the code of the wrong programs is reported");
    const auto trail = pace.Trail();
    Expect(trail.ends_with("0x105 1x1x1, 0x106 1x1x1, 0xdef 8x8x1, 0xabc indirect, 0xdef 9x9x1, 0x999 1x1x1"), "the last dispatches are listed as: " + trail);
    int reported = 0;
    pace.ReportLost(at(2015), {}, [&](const GpuWork&) {
        ++reported;
        pace.ReportLost(at(2015));
    });
    pace.ReportLost(at(2016), {}, [&](const GpuWork&) { ++reported; });
    Expect(reported == 9, "the code was reported " + std::to_string(reported) + " times");
}

void TrailKeepsTheLastDispatches() {
    GpuPace pace(Slow);
    const GpuPace::Clock::time_point start{std::chrono::hours(1)};
    std::vector<GpuWork> work;
    for (std::uint64_t program = 1; program <= 300; ++program) work.push_back({program, 1, 1, 1});
    for (int repeat = 0; repeat < 5; ++repeat) work.push_back({7, 2, 1, 1});
    pace.Submitted(1, work, 0, start);
    const auto trail = pace.Trail();
    Expect(static_cast<std::size_t>(std::count(trail.begin(), trail.end(), ',')) == GpuPace::ListedTrail - 5, "the trail has the wrong length: " + trail);
    Expect(trail.ends_with("0x12c 1x1x1, 0x7 2x1x1 (5 times)"), "the end of the trail is wrong: " + trail);
    const auto suspects = pace.Suspects();
    Expect(suspects.size() == GpuPace::MostSuspects, "the suspects of an unfinished batch are " + std::to_string(suspects.size()));
}

void ProgramsRunOnceOnTheirOwn() {
    Gpu gpu(Slow);
    Expect(gpu.pace.Untried(1), "a program that never ran counts as tried");
    gpu.Run({1, 2}, 100);
    Expect(gpu.pace.Untried(1) && gpu.pace.Untried(2), "a batch that was not fast proved its programs");
    gpu.Run({1}, 100);
    gpu.Run({2, 3}, 10);
    Expect(!gpu.pace.Untried(1) && !gpu.pace.Untried(2) && !gpu.pace.Untried(3), "programs that ran are still untried");
}

std::vector<std::uint32_t> loopModule(std::uint32_t storage, std::vector<std::vector<std::uint32_t>> before, std::vector<std::vector<std::uint32_t>> inside, std::vector<std::vector<std::uint32_t>> after, bool exitWaits = true, bool links = false) {
    std::vector<std::vector<std::uint32_t>> instructions{
        {spv::OpEntryPoint, spv::ExecutionModelGLCompute, 50, 0x6e69616d, 0}, {spv::OpTypeVoid, 1}, {spv::OpTypeInt, 2, 32, 0}, {spv::OpTypeBool, 3}, {spv::OpTypePointer, 4, storage, 2},
        {spv::OpTypeFunction, 5, 1}, {spv::OpConstant, 2, 6, 0}, {spv::OpVariable, 4, 7, storage}, {spv::OpFunction, 1, 50, 0, 5}, {spv::OpLabel, 10}
    };
    const auto add = [&](const std::vector<std::vector<std::uint32_t>>& more) { instructions.insert(instructions.end(), more.begin(), more.end()); };
    add(before);
    add({{spv::OpBranch, 11}, {spv::OpLabel, 11}});
    if (links) add({{spv::OpPhi, 2, 22, 6, 10, 20, 13}});
    add({{spv::OpLoopMerge, 14, 13, 0}, {spv::OpBranch, 12}, {spv::OpLabel, 12}});
    add(inside);
    add({{spv::OpIEqual, 3, 30, exitWaits ? 20u : 6u, 6}, {spv::OpBranchConditional, 30, 14, 13}, {spv::OpLabel, 13}, {spv::OpBranch, 11}, {spv::OpLabel, 14}});
    add(after);
    add({{spv::OpReturn}, {spv::OpFunctionEnd}});
    std::vector<std::uint32_t> words{spv::MagicNumber, 0x10300u, 0u, 100u, 0u};
    for (const auto& instruction : instructions) {
        words.push_back(static_cast<std::uint32_t>(instruction.size() << 16u) | instruction[0]);
        words.insert(words.end(), instruction.begin() + 1, instruction.end());
    }
    return words;
}

void WaitingLoopsAreFound() {
    const std::vector<std::uint32_t> atomic{spv::OpAtomicIAdd, 2, 21, 7, 6, 6, 6}, coherent{spv::OpLoad, 2, 20, 7, spv::MemoryAccessVolatileMask}, atomicLoad{spv::OpAtomicLoad, 2, 20, 7, 6, 6}, plain{spv::OpLoad, 2, 20, 7}, store{spv::OpStore, 7, 6};
    const auto buffer = static_cast<std::uint32_t>(spv::StorageClassStorageBuffer);
    const auto address = static_cast<std::uint32_t>(spv::StorageClassPhysicalStorageBuffer);
    const auto shared = static_cast<std::uint32_t>(spv::StorageClassWorkgroup);
    Expect(FindWaiting(loopModule(buffer, {}, {atomic, plain}, {})) == Waiting::WorkList, "an atomic in a loop was not found");
    Expect(FindWaiting(loopModule(buffer, {atomic}, {plain}, {atomic})) == Waiting::None, "an atomic outside of the loop counts");
    Expect(FindWaiting({}) == Waiting::None, "an empty module waits");
    Expect(FindWaiting(loopModule(buffer, {atomic}, {coherent}, {})) == Waiting::Chain, "a coherent load in a loop was not found");
    Expect(FindWaiting(loopModule(address, {}, {atomicLoad}, {})) == Waiting::Chain, "an atomic load through an address in a loop was not found");
    Expect(FindWaiting(loopModule(buffer, {}, {coherent}, {}, false)) == Waiting::Chain, "a coherent load in a loop that ends on something else was not found");
    Expect(FindWaiting(loopModule(buffer, {}, {coherent, store}, {})) == Waiting::None, "a loop that stores counts as a wait");
    Expect(FindWaiting(loopModule(buffer, {}, {plain}, {})) == Waiting::None, "an ordinary load in a loop counts");
    Expect(FindWaiting(loopModule(buffer, {}, {coherent, atomic}, {})) == Waiting::WorkList, "a work list that also loads coherently is a chain");
    Expect(FindWaiting(loopModule(shared, {}, {atomic, atomicLoad}, {})) == Waiting::None, "an atomic in the memory of its own group counts");
    const std::vector<std::uint32_t> element{spv::OpAccessChain, 4, 23, 7, 6, 22}, next{spv::OpLoad, 2, 20, 23};
    Expect(FindWaiting(loopModule(buffer, {}, {element, next}, {}, true, true)) == Waiting::Links, "a loop that loads its next place was not found");
    Expect(FindWaiting(loopModule(buffer, {}, {plain}, {}, true, true)) == Waiting::None, "a loop that loads from one place follows links");
    auto cut = loopModule(buffer, {}, {coherent}, {});
    cut.pop_back();
    cut.back() = 0x00020000u | spv::OpReturn;
    Expect(FindWaiting(cut) == Waiting::None, "a module that is cut off waits");
}

void EndedLoopIsDescribed() {
    Gpu gpu(Slow);
    const auto inputs = std::make_shared<const std::vector<std::uint32_t>>(std::vector<std::uint32_t>{GpuInput::Buffers, 4u, 0x1000u, 0x00040000u, 3u, 0x16204u, GpuInput::Constants, 2u, 0x2001u, 0x1u});
    GpuWork ended{5, 2, 1, 1};
    ended.code = 77;
    ended.inputs = inputs;
    gpu.pace.Submitted(1, {{4, 1, 1, 1}, ended}, 0, gpu.now);
    gpu.pace.Completed(1, gpu.now += std::chrono::milliseconds(1));
    Expect(!gpu.pace.Alone({4}) && !gpu.pace.Alone(ended), "a fast batch keeps its programs alone");
    std::vector<std::uint64_t> asked;
    const auto read = [&](std::uint64_t address, std::span<std::uint32_t> words) {
        asked.push_back(address);
        std::fill(words.begin(), words.end(), 0xabcd1234u);
        return address == 0x1000u;
    };
    gpu.pace.LoopEnded(76, read);
    Expect(!gpu.pace.Alone(ended) && asked.empty(), "a loop of an unknown program changed the batches");
    gpu.pace.LoopEnded(77, read);
    Expect(gpu.pace.Alone({4}) && gpu.pace.Alone(ended), "the programs of a batch with an endless loop still share batches");
    Expect(asked == std::vector<std::uint64_t>{0x1000u, 0x100002000u}, "the memory of the program was not read");
    const auto text = gpu.pace.Describe(std::span(&ended, 1), read);
    Expect(text.find("inputs of 0x5 2x1x1 buffers 1000 40000 3 16204 constants 2001 1\n") != std::string::npos, "the inputs are missing: " + text);
    Expect(text.find("region 0x1000+0xc\n") != std::string::npos && text.find(" abcd1234abcd1234abcd1234\n") != std::string::npos, "the memory is missing: " + text);
    Expect(text.find("region 0x100002000+0x100 left out\n") != std::string::npos, "memory that cannot be read is not named: " + text);
    const auto bound = [](std::uint32_t address) { return std::make_shared<const std::vector<std::uint32_t>>(std::vector<std::uint32_t>{GpuInput::Buffers, 4u, address, 0x00040000u, 3u, 0x16204u}); };
    std::array<GpuWork, 3> works{ended, ended, ended};
    works[0].inputs = bound(0x1000u);
    works[1].inputs = bound(0x3000u);
    works[2].inputs = bound(0x2000u);
    asked.clear();
    const auto cut = gpu.pace.Describe(works, read, 24u);
    Expect(asked == std::vector<std::uint64_t>{0x2000u, 0x3000u, 0x1000u} && cut.find("region 0x1000+0xc\n") != std::string::npos, "the memory of the last dispatches does not come first");
    asked.clear();
    static_cast<void>(gpu.pace.Describe(works, [&](std::uint64_t address, std::span<std::uint32_t>) { asked.push_back(address); return true; }, 24u));
    Expect(asked == std::vector<std::uint64_t>{0x2000u, 0x3000u}, "more memory was read than the limit allows");
    works[0].waiting = Waiting::Chain;
    asked.clear();
    static_cast<void>(gpu.pace.Describe(works, read, 24u));
    Expect(asked.size() == 3 && asked.front() == 0x1000u, "the memory of groups that wait for each other does not come first");
}

void WaitingProgramStartsInParts() {
    Gpu gpu(Slow);
    const auto work = [](std::uint32_t x, std::uint32_t y, Waiting waiting, std::uint32_t parts = 1) {
        GpuWork described{1, x, y, 1, false, 100, parts};
        described.waiting = waiting;
        return described;
    };
    Expect(gpu.pace.Parts(work(576, 1, Waiting::WorkList)) == 8, "a program with a work list starts whole");
    Expect(gpu.pace.Parts(work(576, 1, Waiting::Links)) == 8, "a program that follows links starts whole");
    Expect(gpu.pace.Parts(work(576, 1, Waiting::None)) == 1 && gpu.pace.Parts(work(32, 1, Waiting::WorkList)) == 1 && gpu.pace.Parts(work(120, 68, Waiting::WorkList)) == 1, "a dispatch that does not wait on a work list starts in parts");
    std::vector<std::uint32_t> tried;
    for (int frame = 0; frame < 5; ++frame) {
        const auto parts = gpu.pace.Parts(work(576, 1, Waiting::WorkList));
        tried.push_back(parts);
        gpu.pace.Submitted(++gpu.serial, {work(576, 1, Waiting::WorkList, parts)}, 0, gpu.now);
        gpu.now += std::chrono::milliseconds(parts == 16 ? 20 : 90);
        gpu.pace.Completed(gpu.serial, gpu.now);
    }
    Expect(tried == std::vector<std::uint32_t>{8, 32, 16, 4, 16}, "the parts of a slow work list were not timed without the whole dispatch");
}

void ChainedGroupsNeverRunTogether() {
    Gpu gpu(Slow);
    const auto work = [](std::uint32_t x, std::uint32_t y, std::uint32_t parts = 1) {
        GpuWork described{1, x, y, 1, false, 100, parts};
        described.waiting = Waiting::Chain;
        return described;
    };
    Expect(gpu.pace.Parts(work(33, 1)) == 33 && gpu.pace.Parts(work(1, 1)) == 1 && gpu.pace.Parts(work(0, 1)) == 1, "groups in a chain run together");
    Expect(gpu.pace.Parts(work(40, 30)) == 1, "a chain over two dimensions is divided");
    for (int frame = 0; frame < 10; ++frame) {
        const auto parts = gpu.pace.Parts(work(33, 1));
        Expect(parts == 33, "a slow chain was timed in " + std::to_string(parts) + " parts");
        gpu.pace.Submitted(++gpu.serial, {work(33, 1, parts)}, 0, gpu.now);
        gpu.now += std::chrono::milliseconds(400);
        gpu.pace.Completed(gpu.serial, gpu.now);
    }
}

void CodeIsReportedOnce() {
    Gpu gpu(Slow);
    gpu.Run({1, 2}, 900);
    Expect(!gpu.pace.TakeReport(1), "a program that was only suspected is reported");
    for (std::uint64_t program = 1; program <= 7; ++program) gpu.Run({program}, 900);
    gpu.Run({8}, 900, 3);
    Expect(!gpu.pace.TakeReport(8), "a batch with draws counted as the program alone");
    std::size_t reported = 0;
    for (std::uint64_t program = 1; program <= 7; ++program) reported += gpu.pace.TakeReport(program) ? 1u : 0u;
    Expect(reported == GpuPace::ReportedPrograms, std::to_string(reported) + " programs were reported");
    Expect(!gpu.pace.TakeReport(1), "a program was reported twice");
}

void PartsCoverTheDispatchOnce() {
    for (const auto& groups : std::vector<std::array<std::uint32_t, 3>>{{576, 1, 1}, {1, 1, 1}, {5, 3, 2}, {120, 68, 1}, {1, 1, 9}, {0, 0, 0}, {65535, 65535, 1}}) {
        for (const auto parts : GpuPace::PartCounts) {
            const auto split = SplitDispatch(groups[0], groups[1], groups[2], parts);
            const std::string what = std::to_string(groups[0]) + "x" + std::to_string(groups[1]) + "x" + std::to_string(groups[2]) + " in " + std::to_string(parts);
            std::uint64_t covered = 0;
            std::array<std::uint32_t, 3> next{};
            for (const auto& part : split) {
                bool adjacent = true;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    adjacent = adjacent && part.base[axis] == next[axis];
                    if (part.count[axis] != groups[axis]) next[axis] = part.base[axis] + part.count[axis];
                }
                Expect(adjacent, "a gap or an overlap between the parts of " + what);
                covered += static_cast<std::uint64_t>(part.count[0]) * part.count[1] * part.count[2];
            }
            Expect(covered == static_cast<std::uint64_t>(groups[0]) * groups[1] * groups[2], "the parts of " + what + " cover " + std::to_string(covered) + " groups");
            Expect(split.size() <= parts, "too many parts of " + what);
        }
    }
}

long long spinning(std::uint32_t parts) {
    switch (parts) {
    case 1: return 1200;
    case 4: return 300;
    case 8: return 90;
    case 16: return 40;
    default: return 60;
    }
}

void SlowDispatchKeepsItsFastestParts() {
    Gpu gpu(Slow);
    Expect(gpu.Parts(1) == 1, "an unknown program runs in parts");
    gpu.Run({1, 2}, 1200);
    for (int frame = 0; frame < 8; ++frame) gpu.RunOne(1, 576, spinning(gpu.Parts(1)));
    Expect(gpu.Parts(1) == 16, "the program settled on " + std::to_string(gpu.Parts(1)) + " parts");
    for (int frame = 0; frame < 40; ++frame) gpu.RunOne(1, 576, 5);
    Expect(!gpu.pace.Alone({1}), "a program that became fast in parts stays alone");
    Expect(gpu.Parts(1) == 16, "a program that became fast in parts forgot them");
}

void PartsThatDoNotHelpAreDropped() {
    Gpu gpu(Slow);
    gpu.Run({1, 2}, 900);
    for (int frame = 0; frame < 8; ++frame) gpu.RunOne(1, 576, gpu.Parts(1) == 1 ? 800 : 760);
    Expect(gpu.Parts(1) == 1, "parts that save five percent were kept");
    Expect(gpu.pace.Alone({1}), "the slow program shares batches again");
}

void SmallGainIsCheckedAgainstTheWholeAgain() {
    for (const bool firstRunWasSlow : {true, false}) {
        Gpu gpu(Slow);
        gpu.Run({1, 2}, 900);
        std::vector<std::uint32_t> tried;
        for (int frame = 0; frame < 6; ++frame) {
            const auto parts = gpu.Parts(1);
            tried.push_back(parts);
            const long long whole = frame == 0 || !firstRunWasSlow ? 800 : 480;
            gpu.RunOne(1, 576, parts == 1 ? whole : 500);
        }
        Expect(tried == std::vector<std::uint32_t>{1, 8, 32, 16, 4, 1}, "the whole dispatch was not timed a second time");
        Expect((gpu.Parts(1) == 1) == firstRunWasSlow, "the second time of the whole dispatch did not decide");
    }
}

void LargeGainSkipsTheWholeDispatch() {
    Gpu gpu(Slow);
    gpu.Run({1, 2}, 1200);
    int whole = 0;
    for (int frame = 0; frame < 12; ++frame) {
        whole += gpu.Parts(1) == 1 ? 1 : 0;
        gpu.RunOne(1, 576, spinning(gpu.Parts(1)));
    }
    Expect(whole == 1, "the slow whole dispatch ran " + std::to_string(whole) + " times while the parts were timed");
}

void HeavierWorkIsTimedAgain() {
    Gpu gpu(Slow);
    gpu.Run({1, 2}, 900);
    for (int frame = 0; frame < 8; ++frame) gpu.RunOne(1, 576, spinning(gpu.Parts(1)) / 3);
    Expect(gpu.Parts(1) == 16, "the first timing settled on " + std::to_string(gpu.Parts(1)));
    gpu.RunOne(1, 576, 400);
    std::vector<std::uint32_t> tried;
    for (int frame = 0; frame < 4; ++frame) {
        tried.push_back(gpu.Parts(1));
        gpu.RunOne(1, 576, gpu.Parts(1) == 32 ? 100 : 380);
    }
    Expect(tried == std::vector<std::uint32_t>{8, 32, 16, 4}, "the second timing did not try the parts again without the whole dispatch");
    Expect(gpu.Parts(1) == 32, "the second timing settled on " + std::to_string(gpu.Parts(1)));
}

void SizesOfOneProgramAreTimedApart() {
    Gpu gpu(Slow);
    gpu.Run({1, 2}, 900);
    for (int frame = 0; frame < 8; ++frame) {
        gpu.RunOne(1, 576, spinning(gpu.Parts(1)));
        gpu.RunOne(1, 128, gpu.Parts(1, 128) == 4 ? 70 : 200);
    }
    Expect(gpu.Parts(1) == 16, "the larger dispatch settled on " + std::to_string(gpu.Parts(1)));
    Expect(gpu.Parts(1, 128) == 4, "the smaller dispatch settled on " + std::to_string(gpu.Parts(1, 128)));
    Expect(gpu.Parts(1, 64) == 1, "a size that never ran is divided");
}

void ChangingWorkIsNotTimedForEver() {
    Gpu gpu(Slow);
    gpu.Run({1, 2}, 900);
    int changes = 0;
    auto last = gpu.Parts(1);
    for (int frame = 0; frame < 400; ++frame) {
        gpu.RunOne(1, 576, frame % 7 == 0 ? 600 : 70);
        const auto parts = gpu.Parts(1);
        changes += parts != last ? 1 : 0;
        last = parts;
    }
    Expect(changes <= 6 * (static_cast<int>(GpuPace::MostRepeats) + 1), "the parts of a dispatch with changing work changed " + std::to_string(changes) + " times");
}

void IndirectAndSmallDispatchesStayWhole() {
    GpuPace pace(Slow);
    GpuPace::Clock::time_point now{std::chrono::hours(1)};
    std::uint64_t serial = 0;
    const auto run = [&](GpuWork work) {
        pace.Submitted(++serial, {work}, 0, now);
        now += std::chrono::milliseconds(900);
        pace.Completed(serial, now);
    };
    for (int frame = 0; frame < 4; ++frame) {
        run({1, 0, 0, 0, true, 100});
        run({2, 4, 1, 1, false, 100});
        run({3, 576, 1, 1, false, 100, 1, false});
    }
    Expect(pace.Parts({1, 0, 0, 0, true}) == 1 && pace.Parts({2, 4, 1, 1}) == 1 && pace.Parts({3, 576, 1, 1, false, 100, 1, false}) == 1, "a dispatch that cannot be divided is timed in parts");
}

}

void CommandsOfOneFrameAreCosted() {
    Gpu gpu(Slow);
    const auto run = [&](std::vector<GpuWork> work, std::vector<GpuDraw> drawn, long long milliseconds, bool costed) {
        const auto draws = static_cast<std::uint32_t>(drawn.size());
        gpu.pace.Submitted(++gpu.serial, std::move(work), draws, gpu.now, std::move(drawn), costed);
        gpu.now += std::chrono::milliseconds(milliseconds);
        gpu.pace.Completed(gpu.serial, gpu.now);
    };
    run({{1, 8, 8, 1, false, 100}}, {}, 50, false);
    run({{1, 8, 8, 1, false, 100}}, {}, 7, true);
    run({}, {}, 2, true);
    run({}, {{0x10, 0x20, 3, 1}}, 11, true);
    run({}, {}, 3, true);
    Expect(gpu.pace.TakeCosts().empty(), "costs were reported before the frame was over");
    run({{1, 8, 8, 1, false, 100}, {2, 1, 1, 1, false, 100}}, {}, 90, false);
    const auto costs = gpu.pace.TakeCosts();
    Expect(costs.size() == 3, "the frame has " + std::to_string(costs.size()) + " kinds of commands");
    if (costs.size() != 3) return;
    Expect(costs[0].milliseconds == 11.0 && costs[0].what.find("draw") == 0 && costs[0].what.find("pixel 20") != std::string::npos, "the longest command is " + costs[0].what);
    Expect(costs[1].milliseconds == 7.0 && costs[1].what.find("dispatch 0x1 8x8x1") == 0, "the second command is " + costs[1].what);
    Expect(costs[2].milliseconds == 5.0 && costs[2].batches == 2 && costs[2].what == "copies and labels", "the copies are " + costs[2].what);
    Expect(gpu.pace.TakeCosts().empty(), "costs were reported twice");
}

int main() {
    FastBatchesStayTogether();
    CommandsOfOneFrameAreCosted();
    SlowProgramStaysAlone();
    ProgramThatGrowsIsFound();
    WaitingBehindAnotherBatchIsNotCounted();
    BatchesThatFinishTogetherAreOne();
    ReportsNameTheRunningBatch();
    LostDeviceNamesTheBatchThatRanLongest();
    TrailKeepsTheLastDispatches();
    ProgramsRunOnceOnTheirOwn();
    WaitingLoopsAreFound();
    EndedLoopIsDescribed();
    WaitingProgramStartsInParts();
    ChainedGroupsNeverRunTogether();
    CodeIsReportedOnce();
    PartsCoverTheDispatchOnce();
    SlowDispatchKeepsItsFastestParts();
    PartsThatDoNotHelpAreDropped();
    SmallGainIsCheckedAgainstTheWholeAgain();
    LargeGainSkipsTheWholeDispatch();
    HeavierWorkIsTimedAgain();
    SizesOfOneProgramAreTimedApart();
    ChangingWorkIsNotTimedForEver();
    IndirectAndSmallDispatchesStayWhole();
    if (failures != 0) {
        std::fprintf(stderr, "%d GPU pace checks failed\n", failures);
        return 1;
    }
    std::printf("GPU pace tests passed\n");
    return 0;
}
