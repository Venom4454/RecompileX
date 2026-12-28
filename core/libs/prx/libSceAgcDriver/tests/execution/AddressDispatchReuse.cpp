#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestBufferMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ShaderResources.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace AgcDriver {

struct VulkanDeviceTestAccess {
    static Graphics::Context ContextOf(const VulkanDevice& device) { return device.graphicsContext(); }
};

}

namespace {

using AgcDriver::Graphics::AddressDrawReuse;
using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 64;
constexpr std::uint32_t OutputBytes = Threads * 4u;
constexpr std::size_t BlockBytes = 65536;

alignas(256) constexpr std::array<std::uint32_t, 7> CopyCode{0x34060082, 0xdc308000, 0x04080003, 0xbf8c3f70, 0xe0701000, 0x80010403, 0xbf810000};
alignas(256) constexpr std::array<std::uint32_t, 9> SumCode{0x34060082, 0xdc308000, 0x04080003, 0xe0301000, 0x80000503, 0xbf8c3f70, 0x4a080b04, 0xe0701000, 0x80010403};

class Block {
public:
    explicit Block(std::size_t bytes = BlockBytes) : bytes(bytes) {
#ifdef _WIN32
        data = static_cast<std::uint32_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
        data = static_cast<std::uint32_t*>(std::aligned_alloc(BlockBytes, bytes));
#endif
        Require(data != nullptr, "address dispatch reuse: cannot allocate a guest block");
        std::memset(data, 0, bytes);
        GuestAllocations::Mutation().Add(data, bytes, true, true, true);
    }

    ~Block() {
        GuestAllocations::Mutation().Remove(data);
#ifdef _WIN32
        VirtualFree(data, 0, MEM_RELEASE);
#else
        std::free(data);
#endif
    }

    Block(const Block&) = delete;
    Block& operator=(const Block&) = delete;

    std::uint32_t* Words(std::size_t offset = 0) const { return data + offset / 4u; }
    std::uint64_t Address(std::size_t offset = 0) const { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(data)) + offset; }

private:
    std::uint32_t* data = nullptr;
    std::size_t bytes;
};

std::array<std::uint32_t, 4> Descriptor(std::uint64_t address, std::uint32_t bytes) {
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32u), bytes, 0x31016facu};
}

struct Scene {
    AgcDriver::VulkanDevice& device;
    bool sums = false;
    std::vector<std::uint32_t> code;

    explicit Scene(AgcDriver::VulkanDevice& device, bool sums = false) : device(device), sums(sums) {
        if (sums) code.assign(SumCode.begin(), SumCode.end());
        else code.assign(CopyCode.begin(), CopyCode.end());
        if (sums) code.push_back(0xbf810000);
        aligned.resize(code.size() + 64);
        auto* start = reinterpret_cast<std::uint32_t*>((reinterpret_cast<std::uintptr_t>(aligned.data()) + 255u) & ~std::uintptr_t{255u});
        std::copy(code.begin(), code.end(), start);
        program = std::span<const std::uint32_t>(start, code.size());
    }

    void Dispatch(std::uint64_t source, std::uint64_t target, std::uint64_t addend = 0) {
        std::vector<std::uint32_t> userData(16, 0u);
        if (addend != 0) {
            const auto words = Descriptor(addend, OutputBytes);
            std::copy(words.begin(), words.end(), userData.begin());
        }
        const auto words = Descriptor(target, OutputBytes);
        std::copy(words.begin(), words.end(), userData.begin() + 4);
        userData[8] = static_cast<std::uint32_t>(source);
        userData[9] = static_cast<std::uint32_t>(source >> 32u);
        const auto at = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(program.data()));
        const std::array<ShaderRecompiler::MemoryRegion, 1> regions{{{at, std::as_bytes(program)}}};
        const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
        ShaderRecompiler::RecompileRequest request{
            {ShaderStage::Compute, at, program, 0, {}},
            {32, 0, userData, compute, std::nullopt, std::nullopt, regions},
            device.Target(),
            {0, 0, 0, 128}
        };
        const auto result = ShaderRecompiler::Recompile(request);
        device.Dispatch(result, 1, 1, 1, {}, at);
    }

private:
    std::vector<std::uint32_t> aligned;
    std::span<const std::uint32_t> program;
};

class StderrCapture {
public:
    StderrCapture() {
        std::fflush(stderr);
        file = std::tmpfile();
        Require(file != nullptr, "cannot open a temporary file for stderr");
#ifdef _WIN32
        saved = _dup(_fileno(stderr));
        _dup2(_fileno(file), _fileno(stderr));
#else
        saved = dup(fileno(stderr));
        dup2(fileno(file), fileno(stderr));
#endif
    }

    std::string Finish() {
        std::fflush(stderr);
#ifdef _WIN32
        _dup2(saved, _fileno(stderr));
        _close(saved);
#else
        dup2(saved, fileno(stderr));
        close(saved);
#endif
        std::rewind(file);
        std::string text;
        char buffer[4096];
        for (std::size_t read = 0; (read = std::fread(buffer, 1, sizeof(buffer), file)) != 0;) text.append(buffer, read);
        std::fclose(file);
        std::fwrite(text.data(), 1, text.size(), stderr);
        return text;
    }

private:
    std::FILE* file = nullptr;
    int saved = -1;
};

class Unmapped {
public:
    Unmapped() {
#ifdef _WIN32
        data = VirtualAlloc(nullptr, BlockBytes, MEM_RESERVE, PAGE_NOACCESS);
#else
        data = mmap(nullptr, BlockBytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (data == MAP_FAILED) data = nullptr;
#endif
        Require(data != nullptr, "address dispatch reuse: cannot reserve an inaccessible range");
    }

    ~Unmapped() {
#ifdef _WIN32
        VirtualFree(data, 0, MEM_RELEASE);
#else
        munmap(data, BlockBytes);
#endif
    }

    Unmapped(const Unmapped&) = delete;
    Unmapped& operator=(const Unmapped&) = delete;

    std::uint64_t Address(std::size_t offset) const { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(data)) + offset; }

private:
    void* data = nullptr;
};

std::size_t Occurrences(const std::string& text, const std::string& what) {
    std::size_t count = 0;
    for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++count;
    return count;
}

std::uint64_t Counted(AddressDrawReuse outcome) {
    return AgcDriver::Graphics::AddressDispatchReuseCounters()[static_cast<std::size_t>(outcome)];
}

std::string Counts() {
    std::string text;
    const auto counts = AgcDriver::Graphics::AddressDispatchReuseCounters();
    for (std::size_t outcome = 0; outcome < counts.size(); ++outcome) text += std::string(outcome == 0 ? "" : ", ") + AgcDriver::Graphics::AddressDrawReuseName(static_cast<AddressDrawReuse>(outcome)) + " " + std::to_string(counts[outcome]);
    return text;
}

void Fill(const Block& block, std::size_t offset, std::uint32_t seed) {
    for (std::uint32_t word = 0; word < Threads; ++word) block.Words(offset)[word] = seed + word * 0x101u;
}

void Expect(const Block& block, std::size_t offset, std::uint32_t seed, const std::string& what, std::uint32_t scale = 1u) {
    for (std::uint32_t word = 0; word < Threads; ++word) {
        const auto expected = seed + word * 0x101u * scale;
        Require(block.Words(offset)[word] == expected, "address dispatch reuse: " + what + ": word " + std::to_string(word) + " is " + std::to_string(block.Words(offset)[word]) + ", not " + std::to_string(expected));
    }
}

void ExpectReused(std::uint64_t before, std::uint64_t least, bool enabled, const std::string& what) {
    const auto reused = Counted(AddressDrawReuse::Reused) - before;
    Require(enabled ? reused >= least : reused == 0, "address dispatch reuse: " + what + ": " + std::to_string(reused) + " builds were reused, " + (enabled ? "not " + std::to_string(least) : "though reuse is off") + " (" + Counts() + ")");
}

void RepeatedDispatches(AgcDriver::VulkanDevice& device, bool enabled) {
    Scene scene(device);
    Block source;
    Block target;
    const auto before = Counted(AddressDrawReuse::Reused);
    for (std::uint32_t round = 0; round < 4; ++round) {
        Fill(source, 256, 0x1000u * (round + 1u));
        std::memset(target.Words(), 0, OutputBytes);
        scene.Dispatch(source.Address(256), target.Address());
        device.WaitIdle();
        Expect(target, 0, 0x1000u * (round + 1u), "round " + std::to_string(round));
    }
    ExpectReused(before, 3, enabled, "repeated dispatches");
}

void MovedSource(AgcDriver::VulkanDevice& device, bool enabled) {
    Scene scene(device);
    Block source;
    Block target;
    for (std::uint32_t part = 0; part < 16; ++part) Fill(source, 1024u * part, 0x10000u * (part + 1u));
    scene.Dispatch(source.Address(), target.Address());
    device.WaitIdle();
    const auto before = Counted(AddressDrawReuse::Reused);
    for (std::uint32_t part = 0; part < 16; ++part) scene.Dispatch(source.Address(1024u * part), target.Address());
    device.WaitIdle();
    Expect(target, 0, 0x100000u, "the last of 16 dispatches in flight");
    ExpectReused(before, 16, enabled, "dispatches that read other addresses");
}

void ChainedDispatches(AgcDriver::VulkanDevice& device, bool enabled) {
    Scene scene(device, true);
    Block values;
    Block totals;
    Fill(values, 0, 3u);
    const auto before = Counted(AddressDrawReuse::Reused);
    for (std::uint32_t round = 0; round < 3; ++round) {
        std::memset(totals.Words(), 0, 4096);
        for (std::uint32_t step = 0; step < 8; ++step) scene.Dispatch(values.Address(), totals.Address(1024u * ((step + 1u) % 2u)), totals.Address(1024u * (step % 2u)));
        device.WaitIdle();
        Expect(totals, 0, 24u, "eight sums in a row", 8u);
    }
    ExpectReused(before, 16, enabled, "chained dispatches");
}

void ChangedAllocations(AgcDriver::VulkanDevice& device, bool enabled) {
    Scene scene(device);
    auto target = std::make_unique<Block>();
    auto source = std::make_unique<Block>();
    for (std::uint32_t round = 0; round < 3; ++round) {
        Fill(*source, 0, 0x50u + round);
        scene.Dispatch(source->Address(), target->Address());
        scene.Dispatch(source->Address(), target->Address());
        device.WaitIdle();
        Expect(*target, 0, 0x50u + round, "after " + std::to_string(round) + " changed allocations");
        const Block other;
        source = std::make_unique<Block>(2 * BlockBytes);
    }
    const auto before = Counted(AddressDrawReuse::Reused);
    Fill(*source, BlockBytes, 0x77u);
    scene.Dispatch(source->Address(BlockBytes), target->Address());
    scene.Dispatch(source->Address(BlockBytes), target->Address());
    device.WaitIdle();
    Expect(*target, 0, 0x77u, "after the last allocation");
    ExpectReused(before, 1, enabled, "dispatches after changed allocations");
}

void FaultPerUse(AgcDriver::VulkanDevice& device, bool enabled) {
    Scene scene(device);
    Block source;
    Block target;
    Fill(source, 0, 9u);
    const auto good = source.Address();
    const auto dispatch = [&](std::uint64_t address) { scene.Dispatch(address, target.Address()); };
    dispatch(good);
    device.WaitIdle();
    Expect(target, 0, 9u, "before the faults");
    const Unmapped gone;
    const auto unmapped = gone.Address(0);
    const auto batch = [&](std::uint64_t first, std::uint64_t second) {
        StderrCapture log;
        try {
            dispatch(first);
            dispatch(second);
            device.WaitIdle();
        } catch (...) {
            static_cast<void>(log.Finish());
            throw;
        }
        return log.Finish();
    };
    const auto reports = [](const std::string& text, std::size_t faults, const std::string& what) {
        const auto found = Occurrences(text, "BDA access failed");
        Require(found == faults, "address dispatch reuse: " + what + ": " + std::to_string(found) + " faults were reported, not " + std::to_string(faults));
    };
    static_cast<void>(batch(good, good));
    const auto before = Counted(AddressDrawReuse::Reused);
    reports(batch(unmapped, good), 1, "a faulting use before a clean one");
    Expect(target, 0, 9u, "after a fault in the use before");
    reports(batch(good, unmapped), 1, "a clean use before a faulting one");
    reports(batch(unmapped, unmapped + 4096u), 2, "two faulting uses");
    reports(batch(good, good), 0, "two clean uses after the faults");
    Expect(target, 0, 9u, "after the faults");
    ExpectReused(before, 8, enabled, "uses with faults");
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        const auto context = AgcDriver::VulkanDeviceTestAccess::ContextOf(*device);
        if (context.hostImportAlignment == 0) {
            std::puts("skipped, the device does not import guest memory");
            return VulkanTestSkipped;
        }
        const bool enabled = !AgcDriver::Graphics::ShaderResources::DispatchSpaceReuseDisabled();
        RepeatedDispatches(*device, enabled);
        MovedSource(*device, enabled);
        ChainedDispatches(*device, enabled);
        ChangedAllocations(*device, enabled);
        FaultPerUse(*device, enabled);
        std::printf("address dispatch reuse tests passed (%s)\n", Counts().c_str());
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
