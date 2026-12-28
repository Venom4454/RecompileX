#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_EVICTIONORDER_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_EVICTIONORDER_HPP

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace AgcDriver::Graphics {

class ResourceUse {
public:
    void Note(std::uint64_t submission, std::uint64_t present) noexcept {
        if (!seen) {
            seen = true;
        } else {
            if (present != this->present) {
                before = present == this->present + 1u ? longest : 0;
                longest = 0;
            }
            longest = std::max(longest, submission - std::min(submission, last));
        }
        last = submission;
        this->present = present;
    }

    bool Seen() const noexcept { return seen; }
    std::uint64_t Last() const noexcept { return last; }
    std::uint64_t Present() const noexcept { return present; }
    std::uint64_t Reach() const noexcept { return std::max(longest, before); }

private:
    std::uint64_t last = 0;
    std::uint64_t present = 0;
    std::uint64_t longest = 0;
    std::uint64_t before = 0;
    bool seen = false;
};

struct EvictionRank {
    std::uint32_t kind = 0;
    std::uint64_t distance = 0;
    std::uint64_t order = 0;
    auto operator<=>(const EvictionRank&) const = default;
};

inline EvictionRank RankForEviction(const ResourceUse& use, std::uint64_t submission, std::uint64_t present, std::uint64_t position) noexcept {
    const auto idle = submission - std::min(submission, use.Last());
    if (use.Present() + 1u < present) return {2u, present - use.Present(), position};
    if (idle > 2u * use.Reach()) return {1u, idle, position};
    return {0u, use.Last() + use.Reach(), ~position};
}

template<typename Key, typename Hash>
class EvictedUses {
public:
    explicit EvictedUses(std::size_t most) : limit(most) {}

    void Remember(const Key& key, const ResourceUse& use) {
        if (uses.size() >= limit) std::erase_if(uses, [&](const auto& entry) { return entry.second.Present() + 1u < use.Present(); });
        if (uses.size() >= limit) uses.clear();
        uses.insert_or_assign(key, use);
    }

    ResourceUse Take(const Key& key) {
        const auto found = uses.find(key);
        if (found == uses.end()) return {};
        const auto use = found->second;
        uses.erase(found);
        return use;
    }

    std::size_t Size() const noexcept { return uses.size(); }

private:
    std::size_t limit;
    std::unordered_map<Key, ResourceUse, Hash> uses;
};

}

#endif
