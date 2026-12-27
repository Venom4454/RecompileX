#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BdaResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GpuPace.hpp"
#include "prx/libSceAgcDriver/Graphics/include/LoopLimit.hpp"
#include "prx/libSceAgcDriver/Graphics/include/SpirvLoops.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#ifndef _WIN32
#include <sys/mman.h>
#endif
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using AgcDriver::Graphics::UnbackedAccesses;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 64;
constexpr std::uint32_t Limit = 100;
constexpr std::uint32_t StuckGroups = 16;
constexpr std::uint32_t Untouched = 0xdddddddd;
constexpr std::uint64_t Piece = 65536;
constexpr std::uint64_t Mib = std::uint64_t{1} << 20u;
constexpr std::uint64_t SmallBytes = 64 * Mib;
constexpr std::uint64_t LargeBytes = 12 * 1024 * Mib;
constexpr std::uint64_t LatePiece = 4 * Mib;
constexpr std::uint64_t Bytes = Threads * sizeof(std::uint32_t);

alignas(256) constexpr std::array<std::uint32_t, 7> LoadCode{0x34020082, 0xdc308000, 0x03000001, 0xbf8c3f70, 0xe0701000, 0x80010301, 0xbf810000};
alignas(256) constexpr std::array<std::uint32_t, 6> StoreCode{0x34020082, 0x380402ff, 0x5a000000, 0xdc708000, 0x00000201, 0xbf810000};
alignas(256) constexpr auto WorkCode = std::to_array<std::uint32_t>({
    0x7e020281u, 0xe0c80000u, 0x80010100u, 0x34060082u, 0x7e100503u, 0xdc308000u, 0x04000003u, 0xbf8c3f70u,
    0x7e0c0208u, 0x4a0a0887u, 0xe0702040u, 0x80010500u, 0xe0702200u, 0x80010600u, 0x7e0202c1u, 0xe0c80000u,
    0x80010100u, 0x7e040280u, 0xe0e84000u, 0x80010200u, 0xbf8c3f70u, 0x7daa0480u, 0xbf89fffau, 0xbf810000u,
});
alignas(256) constexpr auto StuckCode = std::to_array<std::uint32_t>({
    0x7e020281u, 0xe0c80000u, 0x80010100u, 0x7e040280u, 0x7e080281u, 0xe0e84000u, 0x80010200u, 0xe0c80004u,
    0x80010400u, 0xbf8c3f70u, 0x7daa0480u, 0xbf89fff7u, 0xbf810000u,
});

#ifndef _WIN32

class Area {
public:
    Area() {
        raw = mmap(nullptr, LargeBytes + Piece, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        Require(raw != MAP_FAILED, "partly resident memory: cannot reserve the area");
        base = (reinterpret_cast<std::uintptr_t>(raw) + Piece - 1) / Piece * Piece;
    }
    ~Area() {
        for (const auto offset : std::vector<std::uint64_t>(mapped)) Unmap(offset);
        munmap(raw, LargeBytes + Piece);
    }
    Area(const Area&) = delete;
    Area& operator=(const Area&) = delete;

    void Map(std::uint64_t offset, std::uint32_t first) {
        auto* target = reinterpret_cast<std::uint32_t*>(base + offset);
        Require(mprotect(target, Piece, PROT_READ | PROT_WRITE) == 0, "partly resident memory: cannot map a piece");
        for (std::uint32_t index = 0; index < Piece / 4; ++index) target[index] = first + index;
        GuestAllocations::Mutation().Add(target, Piece, true, true, true);
        mapped.push_back(offset);
    }
    void Unmap(std::uint64_t offset) {
        auto* target = reinterpret_cast<void*>(base + offset);
        GuestAllocations::Mutation().Remove(target);
        Require(mmap(target, Piece, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) != MAP_FAILED, "partly resident memory: cannot unmap a piece");
        std::erase(mapped, offset);
    }
    std::uint64_t At(std::uint64_t offset) const { return base + offset; }

private:
    void* raw = nullptr;
    std::uint64_t base = 0;
    std::vector<std::uint64_t> mapped;
};

struct Aperture {
    Aperture(std::uint64_t begin, std::uint64_t bytes) { GuestAllocations::GuestAllocationsSetAperture_nid_no_patch(1, {begin, begin + bytes}); }
    ~Aperture() { GuestAllocations::GuestAllocationsSetAperture_nid_no_patch(1, {}); }
    Aperture(const Aperture&) = delete;
    Aperture& operator=(const Aperture&) = delete;
};

class Output {
public:
    Output() {
        words = static_cast<std::uint32_t*>(std::aligned_alloc(Piece, Piece));
        Require(words != nullptr, "partly resident memory: cannot allocate the output");
        Fill(Untouched);
        GuestAllocations::Mutation().Add(words, Piece, true, true, true);
    }
    ~Output() {
        GuestAllocations::Mutation().Remove(words);
        std::free(words);
    }
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    void Fill(std::uint32_t value) const { std::fill_n(words, Piece / 4, value); }
    std::uint32_t* words = nullptr;
};

class Runner {
public:
    explicit Runner(AgcDriver::VulkanDevice& device) : device(device) {}

    ShaderRecompiler::RecompileResult Translate(std::span<const std::uint32_t> code, std::uint64_t address, const std::uint32_t* output, std::uint32_t wave = 32) const {
        const auto buffer = reinterpret_cast<std::uintptr_t>(output);
        const bool indexed = code.data() == WorkCode.data() || code.data() == StuckCode.data();
        const std::vector<std::uint32_t> userData = indexed ? std::vector<std::uint32_t>{static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32u), 0u, 0u, static_cast<std::uint32_t>(buffer), static_cast<std::uint32_t>((buffer >> 32u) & 0xffffu) | 4u << 16u, 4 * Threads, 0x31016facu}
                                                            : std::vector<std::uint32_t>{static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32u), 0u, 0u, static_cast<std::uint32_t>(buffer), static_cast<std::uint32_t>((buffer >> 32u) & 0xffffu), static_cast<std::uint32_t>(Bytes), 0x31016facu};
        const std::array<ShaderRecompiler::MemoryRegion, 1> regions{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
        const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
        ShaderRecompiler::RecompileRequest request{{ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}}, {wave, 0, userData, compute, std::nullopt, std::nullopt, regions}, device.Target(), {0, 0, 0, 128}};
        request.useCache = false;
        return ShaderRecompiler::Recompile(request);
    }

    void Record(std::span<const std::uint32_t> code, std::uint64_t address, const Output& output, std::uint32_t wave = 32, std::uint32_t groups = 1) {
        device.Dispatch(Translate(code, address, output.words, wave), groups, 1, 1, {}, reinterpret_cast<std::uintptr_t>(code.data()));
    }
    void Wait() { device.WaitIdle(); }
    void Run(std::span<const std::uint32_t> code, std::uint64_t address, const Output& output, std::uint32_t wave = 32, std::uint32_t groups = 1) {
        Record(code, address, output, wave, groups);
        Wait();
    }

    void Load(std::uint64_t address, const std::function<std::uint32_t(std::uint32_t)>& wanted, const std::string& what) {
        output.Fill(Untouched);
        Run(LoadCode, address, output);
        for (std::uint32_t thread = 0; thread < Threads; ++thread) {
            if (output.words[thread] != wanted(thread)) throw std::runtime_error("partly resident memory: " + what + ": thread " + std::to_string(thread) + " read " + std::to_string(output.words[thread]) + ", expected " + std::to_string(wanted(thread)));
        }
    }

    Output output;

private:
    AgcDriver::VulkanDevice& device;
};

void ReadTests(Runner& run) {
    Area area;
    area.Map(0, 1000);
    area.Map(LatePiece, 50000);
    const Aperture aperture(area.At(0), SmallBytes);
    const auto zero = [](std::uint32_t) { return 0u; };
    const auto before = UnbackedAccesses();
    run.Load(area.At(256), [](std::uint32_t thread) { return 1000 + 64 + thread; }, "a piece with memory");
    run.Load(area.At(Piece + 256), zero, "a piece without memory");
    run.Load(area.At(Piece - Bytes / 2), [](std::uint32_t thread) { return thread < Threads / 2 ? 1000 + Piece / 4 - Threads / 2 + thread : 0u; }, "the end of a piece with memory");
    run.Load(area.At(LatePiece - Bytes / 2), [](std::uint32_t thread) { return thread < Threads / 2 ? 0u : 50000 + thread - Threads / 2; }, "the start of a piece with memory");
    for (const std::uint64_t at : {8 * Mib, 12 * Mib, 40 * Mib, SmallBytes - Mib}) {
        for (const std::uint64_t back : {std::uint64_t{0}, Bytes / 2, Piece}) run.Load(area.At(LatePiece + at - 5 * Mib - back), zero, "a gap " + std::to_string(at) + " bytes in");
    }
    Require(UnbackedAccesses() == before, "partly resident memory: reads near pieces with memory were not served from the address table");
    area.Map(8 * Mib, 90000);
    run.Load(area.At(8 * Mib), [](std::uint32_t thread) { return 90000 + thread; }, "a piece that got memory later");
    area.Unmap(8 * Mib);
    run.Load(area.At(8 * Mib), zero, "a piece that lost its memory");
    run.Run(StoreCode, area.At(16 * Mib), run.output);
    Require(UnbackedAccesses() > before, "partly resident memory: a store to a piece without memory was not noticed");
    run.Load(area.At(16 * Mib), zero, "a piece without memory after a store");
}

void LargeTests(Runner& run) {
    Area area;
    area.Map(0, 1000);
    area.Map(LargeBytes - Piece, 50000);
    const Aperture aperture(area.At(0), LargeBytes);
    const auto zero = [](std::uint32_t) { return 0u; };
    const auto before = UnbackedAccesses();
    run.Load(area.At(Piece + 60 * Mib), zero, "a large gap near its start");
    run.Load(area.At(LargeBytes - 60 * Mib), zero, "a large gap near its end");
    Require(UnbackedAccesses() == before, "partly resident memory: a large gap was not served near its ends");
    run.Run(LoadCode, area.At(LargeBytes / 2), run.output);
    Require(UnbackedAccesses() > before, "partly resident memory: a read far from any memory was not noticed");
}

void SharedWorkTests(Runner& run) {
    using namespace AgcDriver::Graphics;
    Area area;
    area.Map(0, 1000);
    const Aperture aperture(area.At(0), LargeBytes);
    const Output work;
    const auto module = run.Translate(WorkCode, area.At(LargeBytes / 2), work.words, 64);
    const auto limited = LimitLoops(module.spirv.Words(), Limit, 1);
    Require(limited.has_value() && limited->sharedLoops == 1u && limited->keptWrites != 0u, "partly resident memory: the writes after a failed read were not kept");
    Require(SpirvLoops(limited->words).Valid(), "partly resident memory: the module with kept writes is damaged");
    for (const std::uint64_t at : {std::uint64_t{0}, Piece, LargeBytes / 2}) {
        work.Fill(0u);
        const auto before = UnbackedAccesses();
        run.Run(WorkCode, area.At(at), work, 64, 4);
        Require(!LoopGuardTripped(), "partly resident memory: a group waited for threads whose read failed at " + std::to_string(at));
        Require((UnbackedAccesses() != before) == (at == LargeBytes / 2), "partly resident memory: the reads at " + std::to_string(at) + " took the wrong way");
        Require(work.words[0] == 0u, "partly resident memory: " + std::to_string(work.words[0]) + " threads never signed off");
        for (std::uint32_t thread = 0; thread < Threads; ++thread) Require(work.words[16 + thread] == (at == 0 ? 1007u + thread : 7u), "partly resident memory: thread " + std::to_string(thread) + " stored " + std::to_string(work.words[16 + thread]) + " for the read at " + std::to_string(at));
    }
    work.Fill(0u);
    run.Run(StuckCode, area.At(0), work, 64, 1);
    Require(LoopGuardTripped(), "partly resident memory: a wait that never ends reached no limit");
    const auto rounds = work.words[1] / Threads;
    Require(rounds != 0u, "partly resident memory: the rounds of a wait were not counted");
    work.Fill(0u);
    run.Run(StuckCode, area.At(0), work, 64, StuckGroups);
    Require(work.words[1] / Threads < rounds * StuckGroups / 2, "partly resident memory: " + std::to_string(StuckGroups) + " groups waited " + std::to_string(work.words[1] / Threads) + " rounds after one had reached the limit of " + std::to_string(rounds));
}

void OutsideTests(Runner& run) {
    Area area;
    area.Map(0, 1000);
    run.Load(area.At(0), [](std::uint32_t thread) { return 1000 + thread; }, "a piece outside any aperture");
    const auto before = UnbackedAccesses();
    run.Record(LoadCode, area.At(2 * Mib), run.output);
    area.Map(2 * Mib, 70000);
    run.Wait();
    Require(UnbackedAccesses() == before + 1, "partly resident memory: a read of a piece mapped after the work was recorded was refused");
    run.Load(area.At(2 * Mib), [](std::uint32_t thread) { return 70000 + thread; }, "a piece mapped after work that read it");
    run.Run(LoadCode, area.At(4 * Mib), run.output);
    Require(UnbackedAccesses() == before + 1, "partly resident memory: a read of unmapped memory outside every aperture was accepted");
}

#endif

}

int main() {
    try {
#ifdef _WIN32
        std::puts("partly resident memory tests need POSIX mappings");
        return VulkanTestSkipped;
#else
        setenv("APS5_LOOP_LIMIT", std::to_string(Limit).c_str(), 1);
        setenv("APS5_UNMAPPED_READS_ZERO", "0", 1);
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        Runner run(*device);
        ReadTests(run);
        LargeTests(run);
        SharedWorkTests(run);
        OutsideTests(run);
        std::puts("partly resident memory tests passed");
        return 0;
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
