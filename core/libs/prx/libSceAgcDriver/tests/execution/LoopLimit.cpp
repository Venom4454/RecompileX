#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BdaResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GpuPace.hpp"
#include "prx/libSceAgcDriver/Graphics/include/LoopLimit.hpp"
#include "prx/libSceAgcDriver/Graphics/include/SpirvLoops.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "Recompiler.hpp"
#include "TestEnvironment.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <new>
#include <span>
#include <string>
#include <vector>

namespace AgcDriver {

struct VulkanDeviceTestAccess {
    static void SetWorkGroupCountLimitX(VulkanDevice& device, std::uint32_t limit) { device.setWorkGroupCountLimitX(limit); }
};

}

namespace {

using AgcDriver::Graphics::FindWaiting;
using AgcDriver::Graphics::LimitLoops;
using AgcDriver::Graphics::Require;
using AgcDriver::Graphics::SpirvLoops;
using AgcDriver::Graphics::Waiting;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 64;
constexpr std::uint32_t Limit = 1000;
constexpr std::size_t BlockBytes = 65536;
constexpr std::uint32_t CycleBegin = 40;
constexpr std::uint32_t CycleEnd = 50;
constexpr std::uint32_t Links = 4096;
constexpr std::uint32_t ChainBegin = 3u * Limit;
constexpr std::uint32_t AfterWait = 256;

alignas(256) constexpr std::array<std::uint32_t, 17> WalkCode{
    0x7e020300u, 0x7e060280u, 0xdc308000u, 0x02000003u, 0xbf8c3f70u, 0xbe8c047eu, 0x7daa0280u, 0xbf880005u,
    0xe0302000u, 0x80020101u, 0xbf8c3f70u, 0x4a040481u, 0xbf82fff9u, 0xbefe040cu, 0xe0702000u, 0x80010200u,
    0xbf810000u,
};

alignas(256) constexpr auto WaitCode = std::to_array<std::uint32_t>({
    0x7e040281u, 0x34060082u, 0xdc319000u, 0x01000003u, 0xbf8c3f70u, 0x7d840280u, 0xbf87fffbu, 0xdc718400u,
    0x00000203u, 0xbf810000u,
});

struct Block {
    std::array<std::uint32_t, Links> links;
    alignas(256) std::array<std::uint32_t, Threads> counts;
};

std::vector<std::uint32_t> UserData(const Block& block) {
    const auto links = reinterpret_cast<std::uintptr_t>(block.links.data());
    std::vector<std::uint32_t> words{static_cast<std::uint32_t>(links), static_cast<std::uint32_t>(links >> 32u), 0u, 0u};
    for (const std::span<const std::uint32_t> buffer : {std::span<const std::uint32_t>(block.counts), std::span<const std::uint32_t>(block.links)}) {
        const auto address = reinterpret_cast<std::uintptr_t>(buffer.data());
        words.insert(words.end(), {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu) | 4u << 16u, static_cast<std::uint32_t>(buffer.size()), 0x31016facu});
    }
    return words;
}

ShaderRecompiler::RecompileResult Translate(const AgcDriver::VulkanDevice& device, const Block& block, std::span<const std::uint32_t> code, bool twoSubgroupsPerWave = false) {
    const auto userData = UserData(block);
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
    auto target = device.Target();
    if (twoSubgroupsPerWave) {
        target.subgroupSize = Threads / 2u;
        target.spannedWaves = true;
    }
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {64, 0, userData, compute, std::nullopt, std::nullopt, memory},
        target,
        {0, 0, 0, 128}
    };
    request.useCache = false;
    return ShaderRecompiler::Recompile(request);
}

void RequireModules(const AgcDriver::VulkanDevice& device, const Block& block) {
    const auto walk = Translate(device, block, WalkCode);
    const auto limited = LimitLoops(walk.spirv.Words(), Limit, 1);
    Require(limited.has_value() && limited->loops == 1u && limited->sharedLoops == 0u, "loop limit: the loop that follows links was not found");
    Require(!LimitLoops(walk.spirv.Words(), 0, 1).has_value(), "loop limit: a limit of zero changed a module");
    const SpirvLoops loops(limited->words);
    Require(loops.Valid() && loops.EntryLoops().size() == SpirvLoops(walk.spirv.Words()).EntryLoops().size(), "loop limit: the module lost its loops");
    Require(FindWaiting(walk.spirv.Words()) == Waiting::Links, "loop limit: a loop that follows links counts as a wait");
    const auto wait = Translate(device, block, WaitCode);
    Require(FindWaiting(wait.spirv.Words()) == Waiting::Chain, "loop limit: a wait for a value behind an address was not found");
    const auto spanned = Translate(device, block, WaitCode, true);
    Require(FindWaiting(spanned.spirv.Words()) == Waiting::Chain, "loop limit: a wait that two subgroups decide together was not found");
    for (const auto* waiting : {&wait, &spanned}) {
        const auto patient = LimitLoops(waiting->spirv.Words(), Limit, 1);
        Require(patient.has_value() && patient->loops == 1u && patient->sharedLoops == 1u, "loop limit: a loop that waits for another group has no limit");
        Require(FindWaiting(patient->words) == Waiting::Chain, "loop limit: a wait with a limit is no wait");
    }
    using namespace AgcDriver::Graphics;
    Require(SharedLoopRounds(0) == MostSharedLoopRounds && SharedLoopRounds(SharedLoopWords) == MostSharedLoopRounds && SharedLoopRounds(2u * SharedLoopWords) == MostSharedLoopRounds / 2u && SharedLoopRounds(std::size_t{1} << 30u) == LeastSharedLoopRounds, "loop limit: large programs may wait as long as small ones");
    const auto words = walk.spirv.Words();
    Require(!LimitLoops(words.first(6u), Limit, 1).has_value(), "loop limit: a module that is cut off was changed");
}

void Walk(Block& block) {
    constexpr std::uint32_t SetShaderRegister = 0xc0017600u;
    block.counts.fill(0xdeadbeefu);
    const auto userData = UserData(block);
    const auto code = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(WalkCode.data()));
    static std::vector<std::uint32_t> words;
    words = {SetShaderRegister, 0x20cu, static_cast<std::uint32_t>(code >> 8u), SetShaderRegister, 0x20du, static_cast<std::uint32_t>(code >> 40u) & 0xffu, SetShaderRegister, 0x207u, Threads, SetShaderRegister, 0x208u, 1u, SetShaderRegister, 0x209u, 1u, SetShaderRegister, 0x212u, 0u, SetShaderRegister, 0x213u, static_cast<std::uint32_t>(userData.size()) << 1u};
    for (std::uint32_t index = 0; index < userData.size(); ++index) words.insert(words.end(), {SetShaderRegister, 0x240u + index, userData[index]});
    words.insert(words.end(), {0xc0031500u, 1u, 1u, 1u, 0x41u});
    Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
    AgcDriver::Submit(&packet, 0);
    AgcDriverWaitIdle_nid_postfix();
    AgcDriver::GuestMemory::FlushGpuWrites(reinterpret_cast<std::uintptr_t>(&block), sizeof(block));
}

void WalkInParts(AgcDriver::VulkanDevice& device, Block& block) {
    block.counts.fill(0xdeadbeefu);
    AgcDriver::VulkanDeviceTestAccess::SetWorkGroupCountLimitX(device, 1);
    device.Dispatch(Translate(device, block, WalkCode), 2, 1, 1, {}, reinterpret_cast<std::uintptr_t>(WalkCode.data()));
    device.WaitIdle();
}

void RequireCounts(const Block& block, bool cycle) {
    for (std::uint32_t thread = 0; thread < Threads; ++thread) {
        const auto count = block.counts[thread];
        const auto text = "loop limit: thread " + std::to_string(thread) + " followed " + std::to_string(count) + " links";
        if (!cycle || thread < CycleBegin) Require(count == thread, text + " of " + std::to_string(thread));
        else Require(count >= Limit - 1u && count <= Limit, text + " in a circle");
    }
}

}

int main() {
    try {
        setenv("APS5_LOOP_LIMIT", std::to_string(Limit).c_str(), 1);
        auto* block = static_cast<Block*>(::operator new(BlockBytes, std::align_val_t{BlockBytes}));
        for (std::uint32_t link = 0; link < Links; ++link) block->links[link] = link % Threads == 0u && link <= Threads ? 0u : link - 1u;
        auto* mutation = GuestAllocations::GuestAllocationsBegin_nid_postfix();
        GuestAllocations::GuestAllocationsAdd_nid_postfix(mutation, block, BlockBytes, true, true, true);
        GuestAllocations::GuestAllocationsEnd_nid_postfix(mutation);
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
            RequireModules(*device, *block);
        }
        Walk(*block);
        RequireCounts(*block, false);
        Require(!AgcDriver::Graphics::LoopGuardTripped(), "loop limit: links that end reached the limit");
        block->links[CycleBegin] = CycleEnd;
        Walk(*block);
        RequireCounts(*block, true);
        Require(AgcDriver::Graphics::LoopGuardTripped(), "loop limit: links in a circle were not reported");
        block->links[CycleBegin] = CycleBegin - 1u;
        Walk(*block);
        RequireCounts(*block, false);
        AgcDriverShutdown_nid_postfix();
        block->links[CycleBegin] = ChainBegin;
        {
            const auto device = OpenVulkanTestDevice();
            Require(device != nullptr, "loop limit: the test device did not open again");
            WalkInParts(*device, *block);
            device->Dispatch(Translate(*device, *block, WaitCode), 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(WaitCode.data()));
            device->WaitIdle();
        }
        RequireCounts(*block, true);
        for (std::uint32_t thread = 0; thread < Threads; ++thread) Require(block->links[AfterWait + thread] == 1u, "loop limit: thread " + std::to_string(thread) + " still waits for a value that never comes");
        std::puts("loop limit tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
