#ifndef TOOLS_IOS_CONVERT_COMPILATIONPOLICY_HPP
#define TOOLS_IOS_CONVERT_COMPILATIONPOLICY_HPP

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace RxConvert {

inline constexpr std::size_t LargeUnitSingleWorkerBytes = 48u * 1024u * 1024u;
inline constexpr std::uint64_t MemoryHeadroomPerCompilerWorkerBytes = 1024ull * 1024ull * 1024ull;
inline constexpr std::uint64_t LargeSourceBytes = 1024ull * 1024ull * 1024ull;
inline constexpr std::uint64_t LargeSourceFreeStorageReserveBytes = 1024ull * 1024ull * 1024ull;

constexpr unsigned CompilerWorkerLimit(unsigned requested, std::uint64_t largestSourceBytes,
                                       std::optional<std::uint64_t> availableMemoryBytes = std::nullopt) {
    const unsigned upperBound = requested == 0 ? 1 : requested;
    if (largestSourceBytes >= LargeUnitSingleWorkerBytes || !availableMemoryBytes) return largestSourceBytes >= LargeUnitSingleWorkerBytes ? 1 : upperBound;
    const auto memoryWorkers = *availableMemoryBytes / MemoryHeadroomPerCompilerWorkerBytes;
    if (memoryWorkers == 0) return 1;
    return memoryWorkers >= upperBound ? upperBound : static_cast<unsigned>(memoryWorkers);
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
};

class CompileActivityTracker {
public:
    explicit CompileActivityTracker(std::size_t total, std::size_t initiallyCompleted = 0)
        : activeJobs_(total), completed_(initiallyCompleted), total_(total) {}

    bool Start(std::size_t index) {
        std::lock_guard lock(mutex_);
        if (index >= total_ || activeJobs_[index] != 0) return false;
        activeJobs_[index] = 1;
        ++active_;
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
        CompileActivitySnapshot snapshot{active_, completed_, total_, {}};
        snapshot.activeIndices.reserve(active_);
        for (std::size_t index = 0; index < activeJobs_.size(); ++index)
            if (activeJobs_[index] != 0) snapshot.activeIndices.push_back(index);
        return snapshot;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::uint8_t> activeJobs_;
    std::size_t active_ = 0;
    std::size_t completed_ = 0;
    std::size_t total_ = 0;
};

}

#endif
