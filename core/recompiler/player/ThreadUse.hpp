#ifndef RECOMPILEX_THREAD_USE_HPP
#define RECOMPILEX_THREAD_USE_HPP

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace rx::player {

struct ThreadTimes {
    std::uint64_t id = 0;
    std::string name;
    std::uint64_t user = 0;
    std::uint64_t system = 0;
};

class ThreadUse {
public:
    std::string Report(const std::vector<ThreadTimes>& threads, std::uint64_t elapsed, std::size_t shown) {
        struct Total {
            std::string name;
            unsigned threads = 0;
            std::uint64_t user = 0;
            std::uint64_t system = 0;
        };
        std::unordered_map<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>> current;
        std::map<std::string, Total> byName;
        Total all;
        for (const auto& thread : threads) {
            const auto found = _previous.find(thread.id);
            const auto before = found != _previous.end() ? found->second : std::pair<std::uint64_t, std::uint64_t>{0, 0};
            const auto user = thread.user - std::min(thread.user, before.first);
            const auto system = thread.system - std::min(thread.system, before.second);
            current[thread.id] = {thread.user, thread.system};
            auto& total = byName[thread.name.empty() ? "unnamed" : thread.name];
            for (auto* sum : {&total, &all}) {
                ++sum->threads;
                sum->user += user;
                sum->system += system;
            }
        }
        const bool first = _previous.empty();
        _previous = std::move(current);
        if (first || elapsed == 0) return {};
        std::vector<Total> totals;
        for (auto& [name, total] : byName) {
            total.name = name;
            if (total.user + total.system != 0) totals.push_back(total);
        }
        std::sort(totals.begin(), totals.end(), [](const Total& left, const Total& right) { return left.user + left.system > right.user + right.system; });
        constexpr std::uint64_t Millisecond = 1000000;
        const auto entry = [](const Total& total) {
            char text[160];
            std::snprintf(text, sizeof(text), "%s%s%.0u %llu+%llu", total.name.c_str(), total.threads > 1 ? " x" : "", total.threads > 1 ? total.threads : 0, static_cast<unsigned long long>(total.user / Millisecond), static_cast<unsigned long long>(total.system / Millisecond));
            return std::string(text);
        };
        all.name = "all";
        std::string report = "processor ms, own+system, over " + std::to_string(elapsed / Millisecond) + " ms: " + entry(all);
        for (std::size_t index = 0; index < totals.size() && index < shown; ++index) report += (index == 0 ? "; " : ", ") + entry(totals[index]);
        return report;
    }

private:
    std::unordered_map<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>> _previous;
};

}

#endif
