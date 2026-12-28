#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BdaResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestBufferMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Recorder.hpp"
#include "prx/libSceAgcDriver/Graphics/include/UnusedMemory.hpp"
#include "prx/libc/include/GuardedWriteRing.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 64;
constexpr std::uint64_t Block = 65536;
constexpr std::uint64_t Cell = std::uint64_t{2} << 20u;
constexpr std::uint64_t HeapBytes = 16 * Cell;
constexpr std::uint64_t Bytes = Threads * sizeof(std::uint32_t);
constexpr std::uint32_t Marker = 0x5a000000u;

alignas(256) constexpr std::array<std::uint32_t, 6> StoreCode{0x34020082, 0x380402ff, Marker, 0xdc708000, 0x00000201, 0xbf810000};
alignas(256) constexpr std::array<std::uint32_t, 8> MixedCode{0x34020082, 0x380402ff, Marker, 0xdc708000, 0x00000201, 0xe0701000, 0x80010201, 0xbf810000};
alignas(256) constexpr std::array<std::uint32_t, 7> CopyCode{0x34060082, 0xe0301000, 0x80000403, 0xbf8c3f70, 0xe0701000, 0x80010403, 0xbf810000};
alignas(256) constexpr std::array<std::uint32_t, 7> LoadCode{0x34020082, 0xdc308000, 0x03000001, 0xbf8c3f70, 0xe0701000, 0x80010301, 0xbf810000};
alignas(256) constexpr std::array<std::uint32_t, 7> WideLoadCode{0x34020082, 0xdc388000, 0x03000001, 0xbf8c3f70, 0xe0701000, 0x80010601, 0xbf810000};
alignas(256) constexpr std::array<std::uint32_t, 11> StoreLoadCode{0x34020082, 0x380402ff, Marker, 0xdc708000, 0x00000201, 0xdc308000, 0x03000001, 0xbf8c3f70, 0xe0701000, 0x80010301, 0xbf810000};

#ifndef _WIN32

class GuestHeap {
public:
    explicit GuestHeap(std::uint64_t bytes = HeapBytes, std::uint64_t pieces = 1) : bytes(bytes) {
        raw = mmap(nullptr, bytes + Cell, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        Require(raw != MAP_FAILED, "unused memory: cannot map the guest heap");
        base = reinterpret_cast<std::uint8_t*>((reinterpret_cast<std::uintptr_t>(raw) + Cell - 1) / Cell * Cell);
        madvise(base, bytes, MADV_NOHUGEPAGE);
        GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(base, bytes);
        GuestAllocations::Mutation mutation;
        for (std::uint64_t piece = 0; piece < pieces; ++piece) mutation.Add(base + piece * (bytes / pieces), bytes / pieces, true, true, true);
        this->pieces = pieces;
    }

    ~GuestHeap() {
        {
            GuestAllocations::Mutation mutation;
            for (std::uint64_t piece = 0; piece < pieces; ++piece) mutation.Remove(base + piece * (bytes / pieces));
        }
        GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(base, bytes);
        munmap(raw, bytes + Cell);
    }

    GuestHeap(const GuestHeap&) = delete;
    GuestHeap& operator=(const GuestHeap&) = delete;

    void Replace(std::uint64_t offset, std::uint64_t length) const {
        GuestAllocations::Mutation mutation;
        mutation.Protect(base + offset, length, true, true, true, true, [&] {
            Require(mmap(base + offset, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED, "unused memory: cannot map a part again");
            madvise(base + offset, length, MADV_NOHUGEPAGE);
            GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(base + offset, length);
        });
    }

    std::uint64_t Address() const { return reinterpret_cast<std::uintptr_t>(base); }
    void Clear(std::uint64_t offset, std::uint64_t bytes) const { std::memset(base + offset, 0, static_cast<std::size_t>(bytes)); }

    void Store(std::uint64_t offset, std::uint32_t value) const { std::memcpy(base + offset, &value, sizeof(value)); }
    std::uint32_t Load(std::uint64_t offset) const {
        std::uint32_t value = 0;
        std::memcpy(&value, base + offset, sizeof(value));
        return value;
    }

private:
    std::uint64_t bytes;
    std::uint64_t pieces = 1;
    void* raw = nullptr;
    std::uint8_t* base = nullptr;
};

class Outputs {
public:
    explicit Outputs(std::size_t count) : count(count) {
        block = static_cast<std::uint32_t*>(std::aligned_alloc(Block, size()));
        Require(block != nullptr, "unused memory: cannot allocate the output block");
        std::memset(block, 0xdd, size());
        GuestAllocations::Mutation().Add(block, size(), true, true, true);
    }
    ~Outputs() {
        GuestAllocations::Mutation().Remove(block);
        std::free(block);
    }
    Outputs(const Outputs&) = delete;
    Outputs& operator=(const Outputs&) = delete;
    std::uint32_t* At(std::size_t index) const { return block + index * Threads; }

private:
    std::size_t size() const { return (count * Bytes + Block - 1) / Block * Block; }
    std::size_t count;
    std::uint32_t* block = nullptr;
};

std::string Hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::uint32_t Stored(std::uint32_t thread) { return Marker | (thread * 4u); }

void AppendBuffer(std::vector<std::uint32_t>& words, std::uint64_t address, std::uint32_t bytes) {
    words.insert(words.end(), {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu), bytes, 0x31016facu});
}

std::vector<std::uint32_t> AddressData(std::uint64_t address) { return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32u)}; }

std::vector<std::uint32_t> AddressAndBuffer(std::uint64_t address, std::uint64_t buffer, std::uint32_t bytes = Bytes) {
    auto words = AddressData(address);
    words.resize(4, 0u);
    AppendBuffer(words, buffer, bytes);
    return words;
}

std::uint64_t AddressOf(const void* data) { return reinterpret_cast<std::uintptr_t>(data); }

class Runner {
public:
    explicit Runner(AgcDriver::VulkanDevice& device) : device(device) {}

    void Dispatch(std::span<const std::uint32_t> code, const std::vector<std::uint32_t>& userData) {
        const std::array<ShaderRecompiler::MemoryRegion, 1> regions{{{AddressOf(code.data()), std::as_bytes(code)}}};
        const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
        ShaderRecompiler::RecompileRequest request{{ShaderStage::Compute, AddressOf(code.data()), code, 0, {}}, {32, 0, userData, compute, std::nullopt, std::nullopt, regions}, device.Target(), {0, 0, 0, 128}};
        request.useCache = false;
        device.Dispatch(ShaderRecompiler::Recompile(request), 1, 1, 1, {}, AddressOf(code.data()));
    }

    void Store(std::uint64_t address) { Dispatch(StoreCode, AddressData(address)); }
    void Load(std::uint64_t address, const std::uint32_t* output) { Dispatch(LoadCode, AddressAndBuffer(address, AddressOf(output))); }
    void LoadInto(std::uint64_t address, std::uint64_t buffer, std::uint32_t bytes) { Dispatch(LoadCode, AddressAndBuffer(address, buffer, bytes)); }
    void WideLoad(std::uint64_t address, const std::uint32_t* output) { Dispatch(WideLoadCode, AddressAndBuffer(address, AddressOf(output))); }
    void StoreLoad(std::uint64_t address, const std::uint32_t* output) { Dispatch(StoreLoadCode, AddressAndBuffer(address, AddressOf(output))); }
    void Mixed(std::uint64_t address, std::uint64_t buffer, std::uint32_t bytes = Bytes) { Dispatch(MixedCode, AddressAndBuffer(address, buffer, bytes)); }
    void Copy(std::uint64_t from, std::uint64_t to) {
        std::vector<std::uint32_t> words;
        AppendBuffer(words, from, Bytes);
        AppendBuffer(words, to, Bytes);
        Dispatch(CopyCode, words);
    }
    void Wait() { device.WaitIdle(); }

private:
    AgcDriver::VulkanDevice& device;
};

struct Enabled {
    Enabled() { AgcDriver::Graphics::SetUnusedMemory(1); }
    ~Enabled() { AgcDriver::Graphics::SetUnusedMemory(0); }
    Enabled(const Enabled&) = delete;
    Enabled& operator=(const Enabled&) = delete;
};

std::uint64_t Unused() {
    AgcDriver::Graphics::SettleUnusedMemory();
    return AgcDriver::Graphics::UnusedMemoryTotals().unusedBytes;
}

void Expect(const std::uint32_t* output, const std::function<std::uint32_t(std::uint32_t)>& wanted, const std::string& what) {
    for (std::uint32_t thread = 0; thread < Threads; ++thread) {
        if (output[thread] != wanted(thread)) throw std::runtime_error("unused memory: " + what + ": thread " + std::to_string(thread) + " read " + Hex(output[thread]) + ", expected " + Hex(wanted(thread)));
    }
}

void ReadTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap;
    const Outputs outputs(8);
    Runner run(device);
    for (std::uint64_t at = 0; at < Cell; at += 4096) heap.Store(5 * Cell + at, 0x11110000u + static_cast<std::uint32_t>(at / 4096));
    heap.Store(5 * Cell - 4, 0);
    const Enabled enabled;
    run.Load(heap.Address() + 5 * Cell, outputs.At(0));
    const auto unused = AgcDriver::Graphics::UnusedMemoryTotals();
    Require(unused.unusedBytes == HeapBytes - 2 * Cell - 2 * Block, "unused memory: " + std::to_string(unused.unusedBytes) + " bytes were kept out of the imports of a heap with two used cells");
    run.Load(heap.Address() + 9 * Cell + 0x1000, outputs.At(1));
    run.WideLoad(heap.Address() + 6 * Cell - Bytes / 2, outputs.At(2));
    run.WideLoad(heap.Address() + 6 * Cell + Block - Bytes / 2, outputs.At(3));
    run.WideLoad(heap.Address() + 6 * Cell + Block / 2 - Bytes / 2, outputs.At(4));
    run.WideLoad(heap.Address() + 4 * Cell - Block / 2 - Bytes / 2, outputs.At(5));
    run.WideLoad(heap.Address() + 7 * Cell - Bytes / 2, outputs.At(6));
    run.Wait();
    Expect(outputs.At(0), [](std::uint32_t thread) { return thread == 0 ? 0x11110000u : 0u; }, "a load from a used cell");
    for (std::size_t index = 1; index < 7; ++index) Expect(outputs.At(index), [](std::uint32_t) { return 0u; }, "load " + std::to_string(index) + " from an unused cell or across its edges");
    heap.Store(9 * Cell + 0x1000 + 12, 0x22222222u);
    heap.Store(6 * Cell + Block / 2 + 64, 0x33333333u);
    run.Load(heap.Address() + 9 * Cell + 0x1000, outputs.At(1));
    run.Load(heap.Address() + 6 * Cell + Block / 2, outputs.At(2));
    run.Wait();
    Expect(outputs.At(1), [](std::uint32_t thread) { return thread == 3 ? 0x22222222u : 0u; }, "a load after the CPU wrote into an unused cell");
    Expect(outputs.At(2), [](std::uint32_t thread) { return thread == 16 ? 0x33333333u : 0u; }, "a load after the CPU wrote beside a used cell");
    Require(Unused() < unused.unusedBytes - 2 * Cell + Block && Unused() >= HeapBytes - 6 * Cell, "unused memory: two written cells left " + std::to_string(Unused()) + " bytes unused");
}

void StoreTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap;
    const Outputs outputs(8);
    Runner run(device);
    heap.Store(0, 0x44444444u);
    const Enabled enabled;
    const auto stores = [&](std::uint64_t offset, const std::string& what) {
        for (std::uint32_t thread = 0; thread < Threads; ++thread) {
            const auto value = heap.Load(offset + thread * 4u);
            Require(value == Stored(thread), "unused memory: " + what + ": the store of thread " + std::to_string(thread) + " reached guest memory as " + Hex(value));
        }
        Require(heap.Load(offset - 4) == 0 && heap.Load(offset + Bytes) == 0, "unused memory: " + what + " changed a dword beside its stores");
    };
    run.Store(heap.Address() + 3 * Cell + 0x200);
    run.Wait();
    stores(3 * Cell + 0x200, "a store through an address into an unused cell");
    run.Store(heap.Address() + 5 * Cell + 0x200);
    run.Load(heap.Address() + 5 * Cell + 0x200, outputs.At(0));
    run.Wait();
    stores(5 * Cell + 0x200, "a store through an address read by the next dispatch");
    Expect(outputs.At(0), Stored, "a dispatch reading what the one before stored into an unused cell");
    run.Store(heap.Address() + 7 * Cell + 0x200);
    run.Copy(heap.Address() + 7 * Cell + 0x200, AddressOf(outputs.At(1)));
    run.Wait();
    Expect(outputs.At(1), Stored, "a buffer read of what the dispatch before stored through an address into an unused cell");
    run.StoreLoad(heap.Address() + 9 * Cell + 0x200, outputs.At(2));
    run.Wait();
    stores(9 * Cell + 0x200, "a store read again by the same dispatch");
    Expect(outputs.At(2), Stored, "a dispatch reading its own stores into an unused cell");
    run.Mixed(heap.Address() + 11 * Cell + 0x200, heap.Address() + 13 * Cell + 0x200);
    run.Load(heap.Address() + 13 * Cell + 0x200, outputs.At(3));
    run.Wait();
    stores(11 * Cell + 0x200, "a store through an address beside one through a buffer");
    stores(13 * Cell + 0x200, "a store through a buffer into an unused cell");
    Expect(outputs.At(3), Stored, "a load through an address of what a buffer store left in an unused cell");
    run.Store(heap.Address() + 4 * Cell - Bytes / 2);
    run.Wait();
    stores(4 * Cell - Bytes / 2, "a store across the edge of a used cell");
    run.Store(heap.Address() + 15 * Cell - Bytes / 2);
    run.Wait();
    stores(15 * Cell - Bytes / 2, "a store across the edge of two unused cells");
    Require(Unused() != 0, "unused memory: nothing stayed unused after the stores");
}

void DescriptorTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap(HeapBytes, 8);
    const Outputs outputs(4);
    Runner run(device);
    const Enabled enabled;
    run.Load(heap.Address(), outputs.At(0));
    const auto before = Unused();
    Require(before == HeapBytes, "unused memory: a heap of eight mappings nobody touched kept " + std::to_string(before) + " bytes out of the imports");
    run.Copy(heap.Address() + 2 * Cell, heap.Address() + 6 * Cell);
    run.Wait();
    Require(Unused() <= before - 2 * Cell && Unused() >= before - 3 * Cell, "unused memory: a copy between two unused cells left " + std::to_string(Unused()) + " bytes unused");
    run.Store(heap.Address() + 2 * Cell);
    run.Copy(heap.Address() + 2 * Cell, heap.Address() + 10 * Cell + Block);
    run.Load(heap.Address() + 10 * Cell + Block, outputs.At(1));
    run.Wait();
    Expect(outputs.At(1), Stored, "a store, a copy into an unused cell and a load of the copy");
    run.Mixed(heap.Address() + 14 * Cell, heap.Address() + 11 * Cell, static_cast<std::uint32_t>(2 * Cell));
    run.Load(heap.Address() + 11 * Cell, outputs.At(2));
    run.Load(heap.Address() + 14 * Cell, outputs.At(3));
    run.Wait();
    Expect(outputs.At(2), Stored, "a load of a store through a buffer that spans unused cells");
    Expect(outputs.At(3), Stored, "a load of a store through an address beside a buffer that spans unused cells");
}

void RemapTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap;
    const Outputs outputs(4);
    Runner run(device);
    const Enabled enabled;
    heap.Store(8 * Cell, 0x66666666u);
    run.Load(heap.Address() + 8 * Cell, outputs.At(0));
    run.Wait();
    const auto before = Unused();
    heap.Replace(6 * Cell, 4 * Cell);
    run.Load(heap.Address() + 8 * Cell, outputs.At(1));
    run.Wait();
    Expect(outputs.At(0), [](std::uint32_t thread) { return thread == 0 ? 0x66666666u : 0u; }, "a load before a part was mapped again");
    Expect(outputs.At(1), [](std::uint32_t) { return 0u; }, "a load after a part was mapped again");
    Require(Unused() >= before + Cell, "unused memory: a used cell mapped again stayed used (" + std::to_string(Unused()) + " of " + std::to_string(before) + " bytes unused)");
    heap.Store(8 * Cell + 4, 0x77777777u);
    run.Load(heap.Address() + 8 * Cell, outputs.At(2));
    run.Wait();
    Expect(outputs.At(2), [](std::uint32_t thread) { return thread == 1 ? 0x77777777u : 0u; }, "a load after a write into a part mapped again");
}

void ZeroTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap;
    const Outputs outputs(4);
    Runner run(device);
    const Enabled enabled;
    run.Load(heap.Address() + 3 * Cell, outputs.At(0));
    run.Wait();
    const auto before = Unused();
    heap.Clear(2 * Cell, 10 * Cell);
    run.Load(heap.Address() + 5 * Cell + 64, outputs.At(1));
    run.Wait();
    Expect(outputs.At(1), [](std::uint32_t) { return 0u; }, "a load after the CPU wrote zeros");
    Require(Unused() == before, "unused memory: zeros the CPU wrote took " + std::to_string(before - Unused()) + " bytes into use");
    heap.Store(5 * Cell + 64, 0x55555555u);
    run.Load(heap.Address() + 5 * Cell + 64, outputs.At(2));
    run.Wait();
    Expect(outputs.At(2), [](std::uint32_t thread) { return thread == 0 ? 0x55555555u : 0u; }, "a load after a write over zeros");
    Require(Unused() < before && Unused() >= before - 2 * Cell, "unused memory: a write over zeros left " + std::to_string(Unused()) + " of " + std::to_string(before) + " bytes unused");
}

std::uint64_t Return(AgcDriver::VulkanDevice& device) {
    return AgcDriver::Graphics::ReturnEmptyMemory([&] { device.WaitIdle(); }, 1);
}

void ReturnTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap;
    const Outputs outputs(8);
    Runner run(device);
    for (std::uint64_t cell = 0; cell < 16; ++cell) heap.Store(cell * Cell + 4096, 0x66660000u + static_cast<std::uint32_t>(cell));
    const Enabled enabled;
    run.Load(heap.Address() + 3 * Cell, outputs.At(0));
    run.Wait();
    Require(Unused() == 0, "unused memory: a heap with a value in every cell has " + std::to_string(Unused()) + " unused bytes");
    Require(Return(device) == 0, "unused memory: used memory was returned");
    heap.Clear(4 * Cell, 9 * Cell);
    heap.Store(9 * Cell + 64, 0x77777777u);
    const auto returned = Return(device);
    Require(returned == 8 * Cell - 4 * Block, "unused memory: " + std::to_string(returned) + " bytes were returned of eight cells of zeros");
    Require(Unused() == returned, "unused memory: " + std::to_string(Unused()) + " bytes are unused after " + std::to_string(returned) + " were returned");
    run.WideLoad(heap.Address() + 9 * Cell - 4, outputs.At(1));
    run.WideLoad(heap.Address() + 4 * Cell + Block - Bytes / 2, outputs.At(2));
    run.Load(heap.Address() + 9 * Cell + 64, outputs.At(3));
    run.Load(heap.Address() + 3 * Cell + 4096, outputs.At(4));
    run.Wait();
    Expect(outputs.At(1), [](std::uint32_t thread) { return thread == 14 ? 0x77777777u : 0u; }, "a load across the end of returned memory");
    Expect(outputs.At(2), [](std::uint32_t) { return 0u; }, "a load across the start of returned memory");
    Expect(outputs.At(3), [](std::uint32_t thread) { return thread == 0 ? 0x77777777u : 0u; }, "a load beside returned memory");
    Expect(outputs.At(4), [](std::uint32_t thread) { return thread == 0 ? 0x66660003u : 0u; }, "a load before returned memory");
    for (std::uint32_t round = 1; round < 5; ++round) {
        run.Store(heap.Address() + 6 * Cell + 256);
        run.Store(heap.Address() + 7 * Cell + 256);
        run.Load(heap.Address() + 6 * Cell + 256, outputs.At(5));
        run.Wait();
        Expect(outputs.At(5), Stored, "a load after a store into returned memory");
        heap.Clear(6 * Cell, 2 * Cell);
        const auto again = Return(device);
        Require((again != 0) == (round < 3), "unused memory: round " + std::to_string(round) + " returned " + std::to_string(again) + " bytes");
        run.Load(heap.Address() + 6 * Cell + 256, outputs.At(6));
        run.Wait();
        Expect(outputs.At(6), [](std::uint32_t) { return 0u; }, "a load after memory was returned again");
    }
}

std::uint64_t SetAside(AgcDriver::VulkanDevice& device, const GuestHeap& heap, std::uint64_t from, std::uint64_t to) {
    return AgcDriver::Graphics::SetMemoryAside({{heap.Address() + from, heap.Address() + to}}, [&] { device.WaitIdle(); }, 1);
}

std::uint64_t Aside() {
    AgcDriver::Graphics::SettleUnusedMemory();
    return AgcDriver::Graphics::UnusedMemoryTotals().asideBytes;
}

void AsideTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap(HeapBytes, 512);
    const Outputs outputs(12);
    Runner run(device);
    const auto value = [](std::uint64_t at) { return 0x99000000u + static_cast<std::uint32_t>(at / Block); };
    for (std::uint64_t at = 0; at < HeapBytes; at += Block) heap.Store(at + 4096, value(at));
    const Enabled enabled;
    run.Load(heap.Address() + 3 * Cell, outputs.At(0));
    run.Wait();
    const auto first = [&](std::uint64_t at) { return [wanted = value(at)](std::uint32_t thread) { return thread == 0 ? wanted : 0u; }; };
    const auto untouched = [](std::uint32_t) { return 0xddddddddu; };
    Require(Unused() == 0 && Aside() == 0, "aside memory: a full heap is not in use");
    Require(SetAside(device, heap, 4 * Cell, 4 * Cell + Cell / 2) == 0, "aside memory: less than a cell was set aside");
    const auto kept = SetAside(device, heap, 4 * Cell + 100, 12 * Cell + 100);
    Require(kept == 8 * Cell - 3 * Block && Aside() == kept && Unused() == 0, "aside memory: " + std::to_string(kept) + " bytes were set aside of eight cells, and " + std::to_string(Aside()) + " are");
    run.Load(heap.Address() + 4 * Cell + 4096, outputs.At(0));
    run.Load(heap.Address() + 4 * Cell + Block + 4096, outputs.At(1));
    run.Copy(heap.Address() + 6 * Cell + 4096, AddressOf(outputs.At(2)));
    run.Store(heap.Address() + 7 * Cell + 256);
    run.Wait();
    Expect(outputs.At(0), first(4 * Cell), "a load beside memory set aside");
    Expect(outputs.At(1), first(4 * Cell + Block), "a load from the edge of memory set aside");
    Expect(outputs.At(2), first(6 * Cell), "a buffer read of memory set aside");
    for (std::uint32_t thread = 0; thread < Threads; ++thread) Require(heap.Load(7 * Cell + 256 + thread * 4u) == Stored(thread), "aside memory: a store through an address was lost");
    Require(heap.Load(7 * Cell + 4096) == value(7 * Cell), "aside memory: a store through an address changed other values");
    Require(Aside() <= kept - 2 * Cell && Aside() >= kept - 3 * Cell, "aside memory: a buffer read and a store left " + std::to_string(Aside()) + " of " + std::to_string(kept) + " bytes aside");
    run.Load(heap.Address() + 7 * Cell + 256, outputs.At(3));
    heap.Store(8 * Cell + 4100, 0x12345678u);
    run.Load(heap.Address() + 8 * Cell + 4096, outputs.At(4));
    run.Wait();
    Expect(outputs.At(3), Stored, "a load after a store into memory set aside");
    Expect(outputs.At(4), [&](std::uint32_t thread) { return thread == 0 ? value(8 * Cell) : thread == 1 ? 0x12345678u : 0u; }, "a load after the CPU wrote into memory set aside");
    const auto reads = AgcDriver::Graphics::UnusedMemoryTotals().asideReads;
    run.Load(heap.Address() + 10 * Cell + 4096, outputs.At(5));
    run.Load(heap.Address() + 10 * Cell + 4096, outputs.At(6));
    run.Wait();
    Expect(outputs.At(5), untouched, "a load through an address from memory set aside");
    Require(AgcDriver::Graphics::UnusedMemoryTotals().asideReads > reads, "aside memory: a load through an address was not noticed");
    run.Load(heap.Address() + 10 * Cell + 4096, outputs.At(7));
    run.WideLoad(heap.Address() + 9 * Cell - Bytes / 2, outputs.At(8));
    run.Wait();
    Expect(outputs.At(7), first(10 * Cell), "a load after the memory was taken into use again");
    static_cast<void>(SetAside(device, heap, 10 * Cell, 11 * Cell));
    run.Load(heap.Address() + 10 * Cell + 4096, outputs.At(9));
    run.Wait();
    Expect(outputs.At(9), first(10 * Cell), "a load from memory that was read through an address before");
    for (std::uint32_t round = 0; round < 8; ++round) {
        static_cast<void>(SetAside(device, heap, 13 * Cell, 14 * Cell));
        run.Copy(heap.Address() + 13 * Cell + 4096, AddressOf(outputs.At(10)));
        run.Wait();
        Expect(outputs.At(10), first(13 * Cell), "a buffer read in round " + std::to_string(round));
    }
    Require(SetAside(device, heap, 13 * Cell, 14 * Cell) == 0, "aside memory: memory that always comes back is set aside again");
    for (std::uint64_t at = 0; at < HeapBytes; at += Block) Require(heap.Load(at + 4096) == value(at), "aside memory: guest memory changed at " + Hex(at));
}

void AsideNeighborTests(AgcDriver::VulkanDevice& device) {
    const GuestHeap heap(HeapBytes, 512);
    const Outputs outputs(4);
    Runner run(device);
    const auto value = [](std::uint64_t at) { return 0xaa000000u + static_cast<std::uint32_t>(at / Block); };
    for (std::uint64_t at = 0; at < HeapBytes; at += Block) heap.Store(at + 4096, value(at));
    const Enabled enabled;
    run.Load(heap.Address() + 3 * Cell, outputs.At(0));
    run.Wait();
    const auto kept = SetAside(device, heap, 4 * Cell, 12 * Cell);
    Require(kept == 8 * Cell - 2 * Block, "aside memory: " + std::to_string(kept) + " bytes were set aside of eight cells between memory in use");
    for (std::uint32_t round = 0; round < 6; ++round) {
        run.Load(heap.Address() + 3 * Cell + 4096, outputs.At(0));
        run.Load(heap.Address() + 12 * Cell + 4096, outputs.At(1));
        run.Store(heap.Address() + (round % 2 == 0 ? 3 : 12) * Cell + 256);
        run.Wait();
        Expect(outputs.At(0), [wanted = value(3 * Cell)](std::uint32_t thread) { return thread == 0 ? wanted : 0u; }, "a load before memory set aside");
        Expect(outputs.At(1), [wanted = value(12 * Cell)](std::uint32_t thread) { return thread == 0 ? wanted : 0u; }, "a load behind memory set aside");
        for (const auto at : {4 * Cell, 12 * Cell - Block}) {
            const auto rewritten = AgcDriver::GuestMemory::ImportWatched(heap.Address() + at, Block, [&] {
                heap.Store(at + 4096, value(at));
                return true;
            }, true);
            Require(rewritten, "aside memory: an import window over its edge was refused");
        }
        const auto aside = Aside();
        Require(aside == kept, "aside memory: imports beside it left " + std::to_string(aside) + " of " + std::to_string(kept) + " bytes aside in round " + std::to_string(round));
    }
    const auto lost = [&](std::uint64_t at, std::uint64_t before) {
        heap.Store(at, 0x13572468u);
        const auto aside = Aside();
        Require(aside < before && aside + 2 * Cell + 2 * Block >= before, "aside memory: a CPU store at " + Hex(at) + " left " + std::to_string(aside) + " of " + std::to_string(before) + " bytes aside");
        return aside;
    };
    lost(8 * Cell + 100, lost(4 * Cell + 100, kept));
}

void ConcurrentTests(AgcDriver::VulkanDevice& device, std::uint32_t rounds) {
    constexpr std::uint64_t Stride = 40960;
    for (std::uint32_t round = 0; round < rounds; ++round) {
        const GuestHeap heap(HeapBytes, round % 2 == 0 ? 1 : 32);
        const Outputs outputs(2);
        Runner run(device);
        const Enabled enabled;
        run.Load(heap.Address() + Cell, outputs.At(0));
        std::atomic<bool> written{false};
        std::thread writer([&] {
            for (std::uint32_t pass = 0; pass < 3; ++pass) {
                for (std::uint64_t at = 0; at < HeapBytes; at += Block) heap.Clear(at, Block);
                for (std::uint64_t at = pass * 4096u; at < HeapBytes; at += (pass + 1) * Stride * (round % 5 + 1)) heap.Store(at, static_cast<std::uint32_t>(at) + pass + 1u);
            }
            written.store(true);
        });
        while (!written.load()) {
            run.Load(heap.Address() + 3 * Cell, outputs.At(0));
            if (round % 3 != 0) Return(device);
            run.Wait();
        }
        writer.join();
        const auto wanted = [&](std::uint64_t at) { return at % 4 == 0 && at >= 8192 && (at - 8192) % (3 * Stride * (round % 5 + 1)) == 0 ? static_cast<std::uint32_t>(at) + 3u : 0u; };
        for (std::uint64_t at = 8192; at + Bytes < HeapBytes; at += 21 * Stride * (round % 5 + 1)) {
            run.Load(heap.Address() + at, outputs.At(1));
            run.Wait();
            Expect(outputs.At(1), [&](std::uint32_t thread) { return wanted(at + thread * 4u); }, "a load at " + Hex(at) + " after a thread wrote beside the dispatches in round " + std::to_string(round));
        }
        for (std::uint64_t at = 0; at < HeapBytes; at += 4) Require(heap.Load(at) == wanted(at), "unused memory: round " + std::to_string(round) + ": guest memory holds " + Hex(heap.Load(at)) + " at " + Hex(at) + ", expected " + Hex(wanted(at)));
    }
}

void RandomTests(AgcDriver::VulkanDevice& device, std::uint32_t seed, std::uint32_t steps) {
    const GuestHeap heap(HeapBytes, (seed % 3 == 0) ? 1 : (seed % 3 == 1) ? 32 : 128);
    const Outputs outputs(steps);
    Runner run(device);
    const Enabled enabled;
    std::mt19937 random(seed);
    std::vector<std::uint32_t> model(HeapBytes / 4, 0u);
    struct Check {
        std::size_t output;
        std::vector<std::uint32_t> wanted;
        std::string what;
    };
    std::vector<Check> checks;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> busy;
    std::string history;
    const auto offset = [&] {
        const auto cell = random() % 16;
        const std::array<std::uint64_t, 6> places{0, Block / 2, Block, Cell - Block, Cell - Block / 2, Cell / 2};
        const auto place = cell * Cell + places[random() % places.size()] + (random() % 3) * 128u;
        return std::clamp<std::uint64_t>(place - (random() % 2) * 128u, 0, HeapBytes - 1024) & ~std::uint64_t{3};
    };
    const auto taken = [&](std::uint64_t at, std::uint64_t bytes) { return std::any_of(busy.begin(), busy.end(), [&](const auto& range) { return range.first < at + bytes && at < range.second; }); };
    const auto settle = [&] {
        run.Wait();
        busy.clear();
        for (const auto& check : checks) {
            for (std::uint32_t thread = 0; thread < Threads; ++thread) {
                if (outputs.At(check.output)[thread] != check.wanted[thread]) throw std::runtime_error("unused memory: seed " + std::to_string(seed) + ", " + check.what + ": thread " + std::to_string(thread) + " read " + Hex(outputs.At(check.output)[thread]) + ", expected " + Hex(check.wanted[thread]) + "; steps:" + history);
            }
        }
        checks.clear();
    };
    const auto storeModel = [&](std::uint64_t at) { for (std::uint32_t thread = 0; thread < Threads; ++thread) model[at / 4 + thread] = Stored(thread); };
    const auto expect = [&](std::size_t output, std::uint64_t at, const std::string& what, std::uint32_t ahead = 0) {
        std::vector<std::uint32_t> wanted(Threads);
        for (std::uint32_t thread = 0; thread < Threads; ++thread) wanted[thread] = model[at / 4 + thread + ahead];
        checks.push_back({output, std::move(wanted), what + " at " + Hex(at) + " in step " + std::to_string(output)});
        busy.emplace_back(at, at + Bytes + 16);
    };
    for (std::uint32_t step = 0; step < steps; ++step) {
        const auto at = offset();
        const auto other = offset();
        const auto kind = random() % 15;
        if ((kind >= 2 && kind <= 4) || kind == 11 || kind == 8) AgcDriver::Graphics::TakeMemoryIntoUse(heap.Address() + at, Bytes + 16, "a test");
        history += " " + std::to_string(kind) + ":" + Hex(at) + "/" + Hex(other);
        if (kind <= 1) {
            if (taken(at, 4)) settle();
            const auto value = static_cast<std::uint32_t>(random() | 1u);
            heap.Store(at, value);
            model[at / 4] = value;
        } else if (kind == 2 || kind == 3) {
            run.Load(heap.Address() + at, outputs.At(step));
            expect(step, at, "a load");
        } else if (kind == 4) {
            run.WideLoad(heap.Address() + at, outputs.At(step));
            expect(step, at, "a wide load", 3);
        } else if (kind == 5) {
            run.Store(heap.Address() + at);
            storeModel(at);
            busy.emplace_back(at, at + Bytes);
        } else if (kind == 6) {
            if (at < other + Bytes && other < at + Bytes) continue;
            run.Copy(heap.Address() + at, heap.Address() + other);
            std::copy_n(model.begin() + static_cast<std::ptrdiff_t>(at / 4), Threads, model.begin() + static_cast<std::ptrdiff_t>(other / 4));
            busy.emplace_back(at, at + Bytes);
            busy.emplace_back(other, other + Bytes);
        } else if (kind == 7) {
            if (at < other + Bytes && other < at + Bytes) continue;
            run.Mixed(heap.Address() + at, heap.Address() + other);
            storeModel(at);
            storeModel(other);
            busy.emplace_back(at, at + Bytes);
            busy.emplace_back(other, other + Bytes);
        } else if (kind == 9) {
            const auto first = at / (Cell / 2) * (Cell / 2);
            const auto length = std::min<std::uint64_t>((1 + random() % 6) * (Cell / 2), HeapBytes - first);
            if (taken(first, length)) settle();
            heap.Replace(first, length);
            std::fill_n(model.begin() + static_cast<std::ptrdiff_t>(first / 4), length / 4, 0u);
        } else if (kind == 12) {
            const auto first = at / Block * Block;
            const auto length = std::min<std::uint64_t>((1 + random() % 96) * Block, HeapBytes - first);
            if (taken(first, length)) settle();
            heap.Clear(first, length);
            std::fill_n(model.begin() + static_cast<std::ptrdiff_t>(first / 4), length / 4, 0u);
        } else if (kind == 13) {
            Return(device);
        } else if (kind == 14) {
            static_cast<void>(SetAside(device, heap, std::min(at, other), std::max(at, other)));
        } else if (kind == 10) {
            const auto view = static_cast<std::uint32_t>(std::min<std::uint64_t>(HeapBytes - other, Cell + Cell / 2));
            if (at < other + view && other < at + Bytes) continue;
            run.Mixed(heap.Address() + at, heap.Address() + other, view);
            storeModel(at);
            storeModel(other);
            busy.emplace_back(at, at + Bytes);
            busy.emplace_back(other, other + view);
        } else if (kind == 11) {
            const auto last = HeapBytes - Bytes - (random() % 2) * Cell;
            if (at + Bytes > last) continue;
            run.LoadInto(heap.Address() + at, heap.Address() + last, static_cast<std::uint32_t>(HeapBytes - last + Block));
            std::copy_n(model.begin() + static_cast<std::ptrdiff_t>(at / 4), Threads, model.begin() + static_cast<std::ptrdiff_t>(last / 4));
            busy.emplace_back(at, at + Bytes);
            busy.emplace_back(last, HeapBytes);
        } else {
            run.StoreLoad(heap.Address() + at, outputs.At(step));
            storeModel(at);
            expect(step, at, "a load of the same dispatch's stores");
        }
        if (random() % 5 == 0) settle();
    }
    settle();
    for (std::uint64_t at = 0; at < HeapBytes; at += 4) {
        if (heap.Load(at) != model[at / 4]) throw std::runtime_error("unused memory: seed " + std::to_string(seed) + ": guest memory holds " + Hex(heap.Load(at)) + " at " + Hex(at) + ", expected " + Hex(model[at / 4]) + "; steps:" + history);
    }
}

#endif

void RingTests() {
    GuestWriteWatch::GuardedWriteRing ring;
    std::array<std::uintptr_t, GuestWriteWatch::GuardedWriteRing::Slots> blocks{};
    std::uint64_t seen = 0;
    std::size_t count = 0;
    Require(ring.Take(seen, blocks.data(), blocks.size(), count) && count == 0, "guarded writes: an empty ring reported writes");
    ring.Note(3 * Block + 4096);
    ring.Note(3 * Block + 8192);
    ring.Note(4 * Block);
    Require(ring.Count() == 2 && ring.Take(seen, blocks.data(), blocks.size(), count) && count == 2 && blocks[0] == 3 * Block && blocks[1] == 4 * Block, "guarded writes: two blocks were not reported once each");
    ring.Note(4 * Block + 4096);
    Require(ring.Take(seen, blocks.data(), blocks.size(), count) && count == 1 && blocks[0] == 4 * Block, "guarded writes: a block written again after it was taken was lost");
    for (std::uintptr_t block = 0; block < GuestWriteWatch::GuardedWriteRing::Slots + 1; ++block) ring.Note(block * Block);
    Require(!ring.Take(seen, blocks.data(), blocks.size(), count) && count == 0, "guarded writes: an overflow was reported as complete");
    Require(ring.Take(seen, blocks.data(), blocks.size(), count) && count == 0, "guarded writes: writes were reported twice");
}

}

int main(int argc, char** argv) {
    try {
        RingTests();
#ifdef _WIN32
        static_cast<void>(argc);
        static_cast<void>(argv);
        std::puts("skipped, untouched memory is told apart on systems with mincore");
        return VulkanTestSkipped;
#else
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        const auto context = device->graphicsContext();
        if (!GuestWriteWatch::GuestWriteWatchAvailable_nid_postfix() || context.hostImportAlignment == 0) {
            std::puts("skipped, no guest write watch or no host imports");
            return VulkanTestSkipped;
        }
        AgcDriver::Graphics::SetImportWatch(context, AgcDriver::Graphics::ImportWatch::Watch);
        if (argc > 2) {
            const auto first = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
            const auto last = static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10));
            for (auto seed = first; seed < last; ++seed) RandomTests(*device, seed, argc > 3 ? static_cast<std::uint32_t>(std::strtoul(argv[3], nullptr, 10)) : 40);
            std::puts("unused memory random tests passed");
            return 0;
        }
        ReadTests(*device);
        StoreTests(*device);
        DescriptorTests(*device);
        RemapTests(*device);
        ZeroTests(*device);
        ReturnTests(*device);
        AsideTests(*device);
        AsideNeighborTests(*device);
        ConcurrentTests(*device, argc > 1 ? static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)) : 6);
        for (std::uint32_t seed = 0; seed < 6; ++seed) RandomTests(*device, seed, 40);
        std::puts("unused memory tests passed");
        return 0;
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
