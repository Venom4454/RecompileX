#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_SHAREDBUILD_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_SHAREDBUILD_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace AgcDriver::Graphics {

class SharedBuild {
public:
    static constexpr std::chrono::milliseconds LongestWait{50};

    class Scope {
    public:
        explicit Scope(SharedBuild& shared) : shared(&shared) {
            std::lock_guard lock(shared.mutex);
            shared.builders.push_back(std::this_thread::get_id());
        }
        ~Scope() {
            {
                std::lock_guard lock(shared->mutex);
                const auto own = std::find(shared->builders.begin(), shared->builders.end(), std::this_thread::get_id());
                if (own != shared->builders.end()) shared->builders.erase(own);
                ++shared->finished;
            }
            shared->ended.notify_all();
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        SharedBuild* shared;
    };

    bool WaitForOther(bool mayWait, std::chrono::milliseconds longest = LongestWait) {
        std::unique_lock lock(mutex);
        const auto self = std::this_thread::get_id();
        if (!mayWait || builders.empty() || std::find(builders.begin(), builders.end(), self) != builders.end()) return false;
        const auto seen = finished;
        const bool ready = ended.wait_for(lock, longest, [&] { return finished != seen; });
        (ready ? shared : abandoned).fetch_add(1, std::memory_order_relaxed);
        return ready;
    }

    std::uint64_t TakeShared() { return shared.exchange(0, std::memory_order_relaxed); }
    std::uint64_t TakeAbandoned() { return abandoned.exchange(0, std::memory_order_relaxed); }

private:
    std::mutex mutex;
    std::condition_variable ended;
    std::vector<std::thread::id> builders;
    std::uint64_t finished = 0;
    std::atomic<std::uint64_t> shared{0};
    std::atomic<std::uint64_t> abandoned{0};
};

}

#endif
