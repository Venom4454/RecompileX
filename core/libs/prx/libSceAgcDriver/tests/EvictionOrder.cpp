#include "prx/libSceAgcDriver/Graphics/include/EvictionOrder.hpp"
#include <cstdint>
#include <cstdio>
#include <functional>
#include <list>
#include <string>
#include <vector>

using namespace AgcDriver::Graphics;

namespace {

struct Entry {
    std::uint32_t key;
    ResourceUse use;
    std::uint64_t heldUntil;
};

struct Outcome {
    std::uint64_t made = 0;
    std::uint64_t used = 0;
};

class Cache {
public:
    Cache(std::size_t capacity, bool ranked) : capacity(capacity), ranked(ranked) {}

    void Use(std::uint32_t key, std::uint64_t submission, std::uint64_t present, Outcome& outcome) {
        ++outcome.used;
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            if (it->key != key) continue;
            it->use.Note(submission, present);
            it->heldUntil = submission + InFlight;
            entries.splice(entries.begin(), entries, it);
            return;
        }
        ++outcome.made;
        while (entries.size() >= capacity && evict(submission, present)) {}
        Entry entry{key, evicted.Take(key), submission + InFlight};
        entry.use.Note(submission, present);
        entries.push_front(entry);
    }

private:
    static constexpr std::uint64_t InFlight = 2;

    bool evict(std::uint64_t submission, std::uint64_t present) {
        auto victim = entries.end();
        EvictionRank best;
        std::uint64_t position = 0;
        for (auto it = entries.begin(); it != entries.end(); ++it, ++position) {
            if (it->heldUntil >= submission) continue;
            const auto rank = ranked ? RankForEviction(it->use, submission, present, position) : EvictionRank{0u, 0u, position};
            if (victim != entries.end() && rank <= best) continue;
            victim = it;
            best = rank;
        }
        if (victim == entries.end()) return false;
        evicted.Remember(victim->key, victim->use);
        entries.erase(victim);
        return true;
    }

    std::size_t capacity;
    bool ranked;
    std::list<Entry> entries;
    EvictedUses<std::uint32_t, std::hash<std::uint32_t>> evicted{4096};
};

using Frame = std::vector<std::vector<std::uint32_t>>;

std::vector<std::uint32_t> keys(std::uint32_t first, std::uint32_t count) {
    std::vector<std::uint32_t> list(count);
    for (std::uint32_t index = 0; index < count; ++index) list[index] = first + index;
    return list;
}

Outcome run(std::size_t capacity, bool ranked, const std::vector<Frame>& frames, std::size_t counted, bool presents) {
    Cache cache(capacity, ranked);
    Outcome outcome;
    std::uint64_t submission = 1;
    for (std::size_t frame = 0; frame < frames.size(); ++frame) {
        if (frame == counted) outcome = {};
        for (const auto& draw : frames[frame]) {
            for (const auto key : draw) cache.Use(key, submission, presents ? frame + 1u : 1u, outcome);
            ++submission;
        }
    }
    return outcome;
}

}

int main() {
    bool ok = true;
    const auto expect = [&](bool value, const std::string& text) {
        if (value) return;
        std::fprintf(stderr, "FAIL: %s\n", text.c_str());
        ok = false;
    };
    const auto describe = [](const char* name, const Outcome& recency, const Outcome& ranked) {
        std::printf("%s: %llu of %llu uses made a resource again, %llu by recency alone\n", name, static_cast<unsigned long long>(ranked.made), static_cast<unsigned long long>(ranked.used), static_cast<unsigned long long>(recency.made));
    };

    ResourceUse use;
    expect(!use.Seen() && use.Reach() == 0, "an unused resource has a reach");
    use.Note(10, 1);
    use.Note(14, 1);
    expect(use.Seen() && use.Last() == 14 && use.Reach() == 4, "the reach is not the longest gap between two uses");
    use.Note(15, 2);
    expect(use.Reach() == 4, "the reach of the previous present was dropped");
    use.Note(16, 3);
    expect(use.Reach() == 1, "a reach outlived the present after its own");
    use.Note(20, 9);
    expect(use.Reach() == 4, "a resource used again after idle presents kept an older reach");

    ResourceUse periodic;
    periodic.Note(0, 1);
    periodic.Note(100, 1);
    ResourceUse later = periodic;
    later.Note(150, 1);
    ResourceUse once;
    once.Note(140, 1);
    expect(RankForEviction(later, 160, 1, 0) > RankForEviction(periodic, 160, 1, 1), "the resource whose next use is nearer is evicted first");
    expect(RankForEviction(once, 160, 1, 0) > RankForEviction(later, 160, 1, 1), "a resource used once is kept over one with a known period");
    expect(RankForEviction(periodic, 500, 1, 1) > RankForEviction(once, 500, 1, 0), "the longer idle of two overdue resources is kept");
    expect(RankForEviction(periodic, 160, 3, 1) > RankForEviction(once, 160, 1, 0), "a resource no recent present used is kept over a recent one");

    for (const bool presents : {true, false}) {
        const std::string suffix = presents ? "" : " without a present";
        Frame table;
        table.push_back(keys(0, 1600));
        for (std::uint32_t draw = 0; draw < 24; ++draw) table.push_back(keys(2000 + draw * 10, 10));
        const std::vector<Frame> tables(12, table);
        const auto tableRecency = run(1700, false, tables, 4, presents);
        const auto tableRanked = run(1700, true, tables, 4, presents);
        describe("one table of 1600 with 240 others in room for 1700", tableRecency, tableRanked);
        expect(tableRecency.made == tableRecency.used, "recency alone kept a table between frames" + suffix);
        expect(tableRanked.made * 8u <= tableRecency.made, "a table that fits is made again whole for the resources beside it" + suffix);

        Frame cycle;
        for (std::uint32_t draw = 0; draw < 100; ++draw) cycle.push_back(keys(draw * 10, 10));
        const std::vector<Frame> cycles(12, cycle);
        const auto cycleRecency = run(900, false, cycles, 4, presents);
        const auto cycleRanked = run(900, true, cycles, 4, presents);
        describe("a cycle of 1000 in room for 900", cycleRecency, cycleRanked);
        expect(cycleRecency.made == cycleRecency.used, "recency alone kept part of a cycle past its room" + suffix);
        expect(cycleRanked.made * 4u <= cycleRanked.used, "a cycle just past its room is made again whole" + suffix);

        std::vector<Frame> moving;
        for (std::uint32_t frame = 0; frame < 30; ++frame) {
            Frame draws;
            for (std::uint32_t draw = 0; draw < 50; ++draw) draws.push_back(keys(frame * 100 + draw * 10, 10));
            moving.push_back(draws);
        }
        const auto movingRecency = run(700, false, moving, 4, presents);
        const auto movingRanked = run(700, true, moving, 4, presents);
        describe("a window of 500 that moves by 100 in room for 700", movingRecency, movingRanked);
        expect(movingRanked.made <= movingRecency.made + movingRecency.made / 4u, "resources that fell out of use crowd out the ones in use" + suffix);
    }

    EvictedUses<std::uint32_t, std::hash<std::uint32_t>> evicted(4);
    for (std::uint32_t key = 0; key < 4; ++key) {
        ResourceUse noted;
        noted.Note(key, key < 2 ? 1 : 5);
        evicted.Remember(key, noted);
    }
    ResourceUse newest;
    newest.Note(9, 5);
    evicted.Remember(7, newest);
    expect(evicted.Size() == 3 && !evicted.Take(0).Seen() && evicted.Take(2).Seen() && !evicted.Take(2).Seen(), "remembered evictions are not limited to recent presents");
    if (ok) std::puts("Eviction order tests passed");
    return ok ? 0 : 1;
}
