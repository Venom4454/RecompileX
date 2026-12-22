#ifndef TOOLS_IOS_CONVERT_COMPILATIONPOLICY_HPP
#define TOOLS_IOS_CONVERT_COMPILATIONPOLICY_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace RxConvert {

inline constexpr std::uint64_t MiB = 1ull << 20;
inline constexpr std::uint64_t GiB = 1ull << 30;
inline constexpr std::uint64_t LargeSourceBytes = GiB;
inline constexpr std::uint64_t LargeSourceFreeStorageReserveBytes = GiB;

struct CompilerLoad {
    std::uint64_t bytes = 0;
    std::uint64_t instructions = 0;
    std::uint64_t labels = 0;
    std::uint64_t largestFunction = 0;
    bool assembly = false;

    constexpr bool Compact() const {
        return bytes >= 8 * MiB || largestFunction >= 8 * MiB || instructions >= 65536 || labels >= 16384;
    }

    constexpr bool Exclusive() const {
        return assembly || Compact() || bytes >= 8 * MiB || largestFunction >= 2 * MiB ||
               instructions >= 49152 || labels >= 8192;
    }
};

constexpr unsigned CompilerWorkerLimit(unsigned requested, bool exclusive, bool warmed,
                                       std::optional<std::uint64_t> availableMemoryBytes) {
    const unsigned upperBound = std::clamp(requested, 1u, 3u);
    if (exclusive || !warmed || !availableMemoryBytes || *availableMemoryBytes < 5 * GiB) return 1;
    return std::min(upperBound, *availableMemoryBytes >= 7 * GiB ? 3u : 2u);
}

constexpr bool CompilerStorageReady(std::uint64_t available, std::uint64_t pendingBytes) {
    return available >= GiB && pendingBytes <= (available - GiB) / 2;
}

constexpr bool LargeCompilationHasStorageHeadroom(std::uint64_t generatedSourceBytes, bool storageKnown,
                                                   std::uint64_t availableBytes) {
    return generatedSourceBytes < LargeSourceBytes || !storageKnown || availableBytes >= LargeSourceFreeStorageReserveBytes;
}

struct CompileActivitySnapshot {
    std::size_t active = 0;
    std::size_t completed = 0;
    std::size_t total = 0;
    std::vector<std::size_t> activeIndices;
    std::vector<std::string> phases;
};

class CompileActivityTracker {
public:
    explicit CompileActivityTracker(std::size_t total, std::size_t initiallyCompleted = 0)
        : activeJobs_(total), phases_(total), completed_(initiallyCompleted), total_(total) {}

    bool Start(std::size_t index) {
        std::lock_guard lock(mutex_);
        if (index >= total_ || activeJobs_[index] != 0) return false;
        activeJobs_[index] = 1;
        phases_[index] = "driver";
        ++active_;
        return true;
    }

    bool Phase(std::size_t index, const std::string& phase) {
        std::lock_guard lock(mutex_);
        if (index >= total_ || !activeJobs_[index]) return false;
        phases_[index] = phase;
        return true;
    }

    bool Finish(std::size_t index) {
        std::lock_guard lock(mutex_);
        if (index >= total_ || activeJobs_[index] == 0) return false;
        activeJobs_[index] = 0;
        --active_;
        ++completed_;
        return true;
    }

    CompileActivitySnapshot Snapshot() const {
        std::lock_guard lock(mutex_);
        CompileActivitySnapshot snapshot{active_, completed_, total_, {}, {}};
        snapshot.activeIndices.reserve(active_);
        for (std::size_t index = 0; index < activeJobs_.size(); ++index)
            if (activeJobs_[index] != 0) {
                snapshot.activeIndices.push_back(index);
                snapshot.phases.push_back(phases_[index]);
            }
        return snapshot;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::uint8_t> activeJobs_;
    std::vector<std::string> phases_;
    std::size_t active_ = 0;
    std::size_t completed_ = 0;
    std::size_t total_ = 0;
};

}

#endif
