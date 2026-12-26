#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestBufferMemory.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#ifndef _WIN32
#include <sys/mman.h>
#endif
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 64;
constexpr std::size_t HeapBytes = std::size_t{8} << 20u;
constexpr std::uint32_t ViewBytes = 3u << 20u;
constexpr std::size_t OutputAt = std::size_t{6} << 20u;
constexpr std::size_t ConstantAt = std::size_t{7} << 20u;
constexpr std::uint32_t Constant = 0x01000000u;

alignas(256) constexpr std::array<std::uint32_t, 9> DescribedCode{0xe0302000u, 0x80020100u, 0xbf8c3f70u, 0xe0302000u, 0x80020101u, 0xbf8c3f70u, 0xe0702000u, 0x80010100u, 0xbf810000u};
alignas(256) constexpr std::array<std::uint32_t, 13> AddressedCode{0x7e060280u, 0xdc308000u, 0x02000003u, 0xe0302000u, 0x80020100u, 0xbf8c3f70u, 0xe0302000u, 0x80020101u, 0xbf8c3f70u, 0x4a020302u, 0xe0702000u, 0x80010100u, 0xbf810000u};

#ifndef _WIN32

struct Heap {
    std::uint8_t* base = nullptr;
    Heap() {
        void* mapped = mmap(nullptr, HeapBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        Require(mapped != MAP_FAILED, "shifted buffer: cannot map the guest heap");
        base = static_cast<std::uint8_t*>(mapped);
        GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(base, HeapBytes);
        GuestAllocations::Mutation().Add(base, HeapBytes, true, true, true);
        auto* words = reinterpret_cast<std::uint32_t*>(base);
        for (std::size_t index = 0; index < HeapBytes / 4; ++index) words[index] = static_cast<std::uint32_t>(index);
        words[ConstantAt / 4] = Constant;
    }
    ~Heap() {
        GuestAllocations::Mutation().Remove(base);
        GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(base, HeapBytes);
        munmap(base, HeapBytes);
    }
    Heap(const Heap&) = delete;
    Heap& operator=(const Heap&) = delete;
    std::uint64_t Address(std::size_t offset) const { return reinterpret_cast<std::uintptr_t>(base) + offset; }
    std::uint32_t Word(std::size_t offset) const { return reinterpret_cast<const std::uint32_t*>(base)[offset / 4]; }
};

void Run(AgcDriver::VulkanDevice& device, const Heap& heap, std::span<const std::uint32_t> code, std::size_t shift) {
    const auto constant = heap.Address(ConstantAt);
    std::vector<std::uint32_t> userData{static_cast<std::uint32_t>(constant), static_cast<std::uint32_t>(constant >> 32u), 0u, 0u};
    const std::array<std::pair<std::uint64_t, std::uint32_t>, 2> buffers{{{heap.Address(OutputAt), Threads}, {heap.Address(shift), ViewBytes / 4u}}};
    for (const auto& [address, records] : buffers) userData.insert(userData.end(), {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu) | 4u << 16u, records, 0x31016facu});
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {64, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = false;
    device.Dispatch(ShaderRecompiler::Recompile(request), 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(code.data()));
    device.WaitIdle();
    AgcDriver::GuestMemory::FlushGpuWrites(heap.Address(OutputAt), Threads * 4u);
}

void Check(AgcDriver::VulkanDevice& device, std::span<const std::uint32_t> code, std::uint32_t added, const std::string& what) {
    const Heap heap;
    for (std::size_t shift = 4096; shift < 4096 + 32; shift += 4) {
        const auto before = AgcDriver::Graphics::UploadCopyTotals().copiedBytes;
        for (std::uint32_t round = 0; round < 2; ++round) {
            auto* changed = heap.base + shift + 8;
            const std::uint32_t value = 500000u + round;
            std::copy_n(reinterpret_cast<const std::uint8_t*>(&value), 4, changed);
            std::fill_n(heap.base + OutputAt, Threads * 4u, std::uint8_t{0xdd});
            Run(device, heap, code, shift);
            for (std::uint32_t thread = 0; thread < Threads; ++thread) {
                const auto wanted = heap.Word(shift + heap.Word(shift + thread * 4u) * std::size_t{4}) + added;
                const auto got = heap.Word(OutputAt + thread * 4u);
                Require(got == wanted, "shifted buffer: " + what + " at offset " + std::to_string(shift) + " gave thread " + std::to_string(thread) + " " + std::to_string(got) + ", expected " + std::to_string(wanted));
            }
        }
        Require(AgcDriver::Graphics::UploadCopyTotals().copiedBytes == before, "shifted buffer: " + what + " at offset " + std::to_string(shift) + " was copied by the CPU");
    }
}

#endif

}

int main() {
    try {
#ifdef _WIN32
        return VulkanTestSkipped;
#else
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        const auto context = device->graphicsContext();
        if (!GuestWriteWatch::GuestWriteWatchAvailable_nid_postfix() || context.hostImportAlignment == 0) {
            std::puts("skipped, no guest write watch or no host imports");
            return VulkanTestSkipped;
        }
        Check(*device, DescribedCode, 0u, "a described buffer");
        Check(*device, AddressedCode, Constant, "a described buffer of a program that loads through an address");
        std::puts("shifted buffer tests passed");
        return 0;
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
