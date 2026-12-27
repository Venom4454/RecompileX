#pragma once

#include "prx/libSceAgcDriver/Execution/include/Mutex.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace AgcDriver::Graphics {

class ShaderResources;

class CopiedWriters {
public:
    using Writer = std::shared_ptr<ShaderResources>;
    using List = std::vector<Writer>;

    void Add(Writer writer);
    void Remove(const Writer& writer);
    void Clear();
    bool Empty() const { return listed.load(std::memory_order_acquire) == 0; }
    bool Overlap(std::uint64_t address, std::size_t bytes) const;
    std::size_t Size() const { return writers.size(); }
    List::const_iterator begin() const { return writers.begin(); }
    List::const_iterator end() const { return writers.end(); }

private:
    struct Ranges {
        const ShaderResources* writer = nullptr;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> spans;
    };

    List writers;
    mutable Mutex mutex;
    std::vector<Ranges> ranges;
    std::atomic<std::size_t> listed{0};
};

}
