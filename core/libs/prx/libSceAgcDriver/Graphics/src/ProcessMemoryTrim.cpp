#include "prx/libSceAgcDriver/Graphics/include/ProcessMemoryTrim.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BdaResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BufferPool.hpp"
#include "prx/libSceAgcDriver/Graphics/include/DepthSurface.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestBufferMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/MemoryBudget.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Recorder.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ShaderResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Texture.hpp"
#include "prx/libSceAgcDriver/Graphics/include/UnusedMemory.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

#ifdef __APPLE__
#include <malloc/malloc.h>
#endif

namespace AgcDriver::Graphics {

namespace {

constexpr std::uint64_t LowProcessMemory = 2560ull << 20u;
constexpr std::uint64_t ShortProcessMemory = 1536ull << 20u;
constexpr std::uint64_t CriticalProcessMemory = 768ull << 20u;
constexpr std::uint64_t PlanRestoreMemory = 1024ull << 20u;
constexpr std::uint64_t ShortIdlePresents = 30;
constexpr std::uint64_t CriticalIdlePresents = 8;
constexpr std::uint64_t CopyIdleRounds = 4;
constexpr std::uint64_t IdleImageBatches = 128;
constexpr auto IdleInterval = std::chrono::seconds(1);
constexpr auto BufferIdle = std::chrono::seconds(2);
constexpr auto HeapInterval = std::chrono::seconds(10);
constexpr auto ReportInterval = std::chrono::seconds(10);
constexpr auto EmptyInterval = std::chrono::seconds(10);
constexpr auto LongestEmptyInterval = std::chrono::seconds(160);
constexpr auto CriticalInterval = std::chrono::seconds(2);
constexpr std::uint64_t WorthReturning = 64ull << 20u;

bool memoryLow() {
    const auto left = ProcessMemoryLeft();
    return left && *left < LowProcessMemory;
}

bool memoryCritical() {
    const auto left = ProcessMemoryLeft();
    return left && *left < CriticalProcessMemory;
}

std::uint64_t idlePresents(std::uint64_t left) {
    if (left < CriticalProcessMemory) return CriticalIdlePresents;
    return left < ShortProcessMemory ? ShortIdlePresents : StorageTexture::CapIdlePresents;
}

}

std::uint64_t ProcessMemoryTrim::ReleaseIdle(const Context& context, std::chrono::steady_clock::time_point now) {
    if (now - idleReleased < IdleInterval) return 0;
    const auto measured = ProcessMemoryLeft();
    if (context.bufferPool != nullptr) context.bufferPool->LimitRetained(measured && *measured < CriticalProcessMemory);
    if (measured && (*measured < CriticalProcessMemory || *measured >= PlanRestoreMemory)) ShaderRecompiler::LimitResourcePlans(*measured < CriticalProcessMemory);
    if (!measured || *measured >= LowProcessMemory) return 0;
    idleReleased = now;
    ReportDepthSurfaceMemory();
    const auto left = *measured;
    const auto presents = idlePresents(left);
    static const bool byPresentsOnly = std::getenv("APS5_IDLE_IMAGES_BY_PRESENTS") != nullptr;
    const auto batches = left < ShortProcessMemory && !byPresentsOnly ? IdleImageBatches : 0u;
    const auto images = ReleaseIdleStorageImages(presents, batches) + ReleaseIdleDepthPlaneCopies(presents, batches) + ReleaseIdleSampledTextures(presents);
    std::uint64_t buffers = ReleaseIdleUploadCopies(CopyIdleRounds) + BdaResources::ReleaseIdleFaultSlots(context.device);
    if (context.bufferPool != nullptr) buffers += left < CriticalProcessMemory ? context.bufferPool->ReleaseRetained(WorthReturning) : context.bufferPool->ReleaseIdle(BufferIdle, now);
    returnEmpty(now);
    setTexturesAside(now);
    imageBytes += images;
    bufferBytes += buffers;
    if (imageBytes + bufferBytes != 0 && now - reported >= ReportInterval) {
        reported = now;
        std::fprintf(stderr, "[memory-trim] released %llu MiB of images unused for %llu presents and %llu MiB of unused buffers\n", static_cast<unsigned long long>(imageBytes >> 20u), static_cast<unsigned long long>(presents), static_cast<unsigned long long>(bufferBytes >> 20u));
        imageBytes = 0;
        bufferBytes = 0;
    }
    return images + buffers;
}

std::uint64_t ProcessMemoryTrim::returnEmpty(std::chrono::steady_clock::time_point now) {
    static const bool disabled = std::getenv("APS5_NO_EMPTY_MEMORY_RETURN") != nullptr;
    if (disabled || now < emptyNext) return 0;
    const auto returned = ReturnEmptyMemory([] {
        if (auto* recorder = Recorder::Active(); recorder != nullptr) recorder->Sync();
    });
    emptyInterval = returned >= WorthReturning || emptyInterval == std::chrono::steady_clock::duration{} ? EmptyInterval : std::min<std::chrono::steady_clock::duration>(emptyInterval * 2, LongestEmptyInterval);
    emptyNext = std::chrono::steady_clock::now() + (returned >= WorthReturning && memoryCritical() ? CriticalInterval : emptyInterval);
    return returned;
}

std::uint64_t ProcessMemoryTrim::setTexturesAside(std::chrono::steady_clock::time_point now) {
    static const bool disabled = std::getenv("APS5_NO_TEXTURE_MEMORY_ASIDE") != nullptr;
    if (disabled || now < asideNext || !UnusedMemoryActive()) return 0;
    const auto kept = SetMemoryAside(SampledSurfaceSpans(), [] {
        if (auto* recorder = Recorder::Active(); recorder != nullptr) recorder->Sync();
    });
    asideInterval = kept != 0 || asideInterval == std::chrono::steady_clock::duration{} ? EmptyInterval : std::min<std::chrono::steady_clock::duration>(asideInterval * 2, LongestEmptyInterval);
    asideNext = std::chrono::steady_clock::now() + (kept >= WorthReturning && memoryCritical() ? CriticalInterval : asideInterval);
    return kept;
}

std::uint64_t ProcessMemoryTrim::ReleaseHeap(std::chrono::steady_clock::time_point now) {
    if (now - heapReleased < HeapInterval || !memoryLow()) return 0;
    heapReleased = now;
    std::uint64_t released = 0;
#ifdef __APPLE__
    const auto started = std::chrono::steady_clock::now();
    released = malloc_zone_pressure_relief(nullptr, 0);
    if (released >= std::uint64_t{1} << 20u) std::fprintf(stderr, "[memory-trim] the heap gave back %llu MiB in %.0f ms\n", static_cast<unsigned long long>(released >> 20u), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
#endif
    return released;
}

}
