#include "prx/libSceAgcDriver/Graphics/include/GpuTimestampRetry.hpp"
#include "prx/libSceAgcDriver/Graphics/include/TimestampSlots.hpp"
#include <cstdio>
#include <set>
#include <utility>
#include <vector>

using namespace AgcDriver::Graphics;
using namespace std::chrono_literals;

int main() {
    GpuTimestampRetry retry;
    const auto start = GpuTimestampRetry::Clock::time_point{} + 1s;
    bool ok = true;
    const auto expect = [&](bool value, const char* text) {
        if (value) return;
        std::fprintf(stderr, "FAIL: %s\n", text);
        ok = false;
    };
    expect(retry.Ready(start), "initial timestamp pool allocation is not eligible");
    const auto first = retry.Failed(start);
    expect(first.count == 1 && first.delay == 100ms && first.report, "first failure did not start the reported retry backoff");
    expect(!retry.Ready(start + 99ms) && retry.Ready(start + 100ms), "first retry deadline is incorrect");
    const auto second = retry.Failed(start + 100ms);
    expect(second.count == 2 && second.delay == 200ms && second.report, "second failure did not double the retry delay");
    const auto third = retry.Failed(start + 300ms);
    expect(third.count == 3 && third.delay == 400ms && !third.report, "third failure reporting was not rate limited");
    auto at = start + 700ms;
    GpuTimestampRetry::Failure last{};
    for (std::uint32_t i = 0; i < 10; ++i) last = retry.Failed(at += last.delay);
    expect(last.delay == 3200ms && retry.Failures() == 13, "retry delay did not stay bounded");
    retry.Succeeded();
    expect(retry.Ready(at) && retry.Failures() == 0, "success did not clear the retry state");
    TimestampSlots slots(128u, 4u, 2u);
    TimestampSlot slot;
    expect(slots.QueriesPerPool() == 1024u && !slots.Take(slot) && slots.CanGrow(), "an empty slot table handed out a slot");
    slots.AddPool();
    slots.AddPool();
    expect(!slots.CanGrow() && slots.Pools() == 2u && slots.Available() == 8u, "the slot table grew past its pool limit");
    std::set<std::pair<std::uint32_t, std::uint32_t>> seen;
    std::vector<TimestampSlot> taken;
    while (slots.Take(slot)) {
        taken.push_back(slot);
        expect(slot.pool < 2u && slot.firstQuery % slots.QueriesPerSlot() == 0u && slot.firstQuery + slots.QueriesPerSlot() <= slots.QueriesPerPool(), "a slot lies outside its pool");
        expect(seen.emplace(slot.pool, slot.firstQuery).second, "two slots share queries");
    }
    expect(taken.size() == 8u, "a slot was lost");
    for (const auto& returned : taken) slots.Give(returned);
    expect(slots.Available() == 8u, "returned slots are not available again");
    if (ok) std::puts("GPU timestamp retry tests passed");
    return ok ? 0 : 1;
}
