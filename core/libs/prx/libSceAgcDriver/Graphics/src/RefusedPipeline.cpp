#include "prx/libSceAgcDriver/Graphics/include/RefusedPipeline.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/HostStall.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BufferPool.hpp"
#include "prx/libSceAgcDriver/Graphics/include/DeferredDestruction.hpp"
#include "prx/libSceAgcDriver/Graphics/include/MemoryBudget.hpp"
#include "prx/libSceAgcDriver/Graphics/include/PipelineJournal.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ShaderResources.hpp"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace AgcDriver::Graphics {

namespace {

constexpr std::size_t LargePipelineWords = 65536;
constexpr std::uint64_t CompilerRoom = 1536ull << 20u;
constexpr std::uint64_t CompilerRelease = 4096ull << 20u;
constexpr std::uint64_t CompilerLeastRoom = 512ull << 20u;
constexpr std::int64_t OldTextureReleaseNanoseconds = 1000000000;
std::atomic<VkResult (*)(VkResult)> createResultForTest{nullptr};

struct RunningBuilds {
    std::mutex mutex;
    std::multiset<std::chrono::steady_clock::time_point> starts;
};

RunningBuilds& runningBuilds() {
    static auto* const builds = new RunningBuilds();
    return *builds;
}

}

VkResult PipelineCreateResult(VkResult created) {
    const auto result = createResultForTest.load(std::memory_order_acquire);
    return result != nullptr ? result(created) : created;
}

void SetPipelineCreateResultForTest(VkResult (*result)(VkResult)) {
    createResultForTest.store(result, std::memory_order_release);
}

unsigned RefusedPipelineRetries() {
    return static_cast<unsigned>(PipelineSwitch("APS5_REFUSED_PIPELINE_RETRIES", ProcessMemoryLimited() ? 2u : 0u));
}

std::chrono::milliseconds RefusedPipelinePause() {
    return std::chrono::milliseconds(PipelineSwitch("APS5_REFUSED_PIPELINE_PAUSE_MS", 12000u));
}

std::uint64_t MakeRoomForShaderCompiler(const Context& context) {
    std::uint64_t released = ReleaseTextureCaches(CompilerRelease);
    if (context.bufferPool != nullptr) released += context.bufferPool->ReleaseRetained();
    if (GuestMemory::GpuMutex().HeldByThisThread()) DestroyDeferredAtIdle(context, std::chrono::steady_clock::time_point::max());
    return released;
}

static void makeRoomBeforeBuild(const Context& context, std::uint64_t left) {
    static const bool whole = std::getenv("APS5_RELEASE_ALL_BEFORE_PIPELINES") != nullptr;
    if (whole || left < CompilerLeastRoom) {
        MakeRoomForShaderCompiler(context);
        return;
    }
    static std::atomic<std::int64_t> next{0};
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    auto due = next.load(std::memory_order_relaxed);
    if (now < due || !next.compare_exchange_strong(due, now + OldTextureReleaseNanoseconds, std::memory_order_relaxed)) return;
    ReleaseOldTextures(CompilerRoom - left);
}

void PauseBeforePipelineRetry(const std::function<bool()>& stop) {
    const auto end = std::chrono::steady_clock::now() + RefusedPipelinePause();
    for (auto now = std::chrono::steady_clock::now(); now < end && !(stop && stop()); now = std::chrono::steady_clock::now()) {
        std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(end - now, std::chrono::milliseconds(100)));
    }
}

RefusedPipelineBuild::RefusedPipelineBuild(const Context& context, std::size_t words, bool retry) : context(context), retries(retry ? RefusedPipelineRetries() : 0u), awaited(retry) {
    if (awaited) {
        auto& builds = runningBuilds();
        std::lock_guard lock(builds.mutex);
        started = builds.starts.insert(std::chrono::steady_clock::now());
    }
    if (retries == 0 || words < LargePipelineWords) return;
    if (const auto left = ProcessMemoryLeft(); left && *left < CompilerRoom) makeRoomBeforeBuild(context, *left);
}

RefusedPipelineBuild::~RefusedPipelineBuild() {
    if (!awaited) return;
    auto& builds = runningBuilds();
    std::lock_guard lock(builds.mutex);
    builds.starts.erase(started);
}

std::chrono::seconds RefusedPipelineBuild::LongestRunning() {
    auto& builds = runningBuilds();
    std::lock_guard lock(builds.mutex);
    if (builds.starts.empty()) return std::chrono::seconds(0);
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - *builds.starts.begin());
}

void RefusedPipelineBuild::Refused(const char* error, const std::function<void()>& remember) {
    if (retries == 0) throw;
    if (attempts == 0 && remember) {
        remember();
        FlushPipelineJournal();
    }
    if (attempts == retries) {
        const bool remembered = remember && PipelineJournalEnabled();
        std::fprintf(stderr, "[pipeline] giving up on a pipeline after %u tries: %s%s\n", attempts + 1u, error, remembered ? "; it is remembered and built before the title starts next time" : "");
        std::fflush(stderr);
        throw;
    }
    ++attempts;
    const HostStall::Scope stall;
    const auto released = MakeRoomForShaderCompiler(context);
    std::fprintf(stderr, "[pipeline] %s; released %llu MiB, trying again in %lld ms (retry %u of %u)\n", error, static_cast<unsigned long long>(released >> 20u), static_cast<long long>(RefusedPipelinePause().count()), attempts, retries);
    std::fflush(stderr);
    PauseBeforePipelineRetry();
}

}
