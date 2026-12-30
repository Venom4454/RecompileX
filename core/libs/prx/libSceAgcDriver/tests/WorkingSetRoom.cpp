#include "prx/libSceAgcDriver/Graphics/include/WorkingSetRoom.hpp"
#include <algorithm>
#include <cstdio>
#include <limits>
#include <string>

using namespace AgcDriver::Graphics;
using namespace std::chrono_literals;

namespace {

constexpr std::uint64_t MiB = std::uint64_t{1} << 20u;
int failures = 0;

void Expect(bool condition, const std::string& what) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
}

struct Gpu {
    std::uint64_t held = 0;
    std::uint64_t unused = 0;
    std::uint64_t pending = 0;
    std::uint64_t limit = 8192 * MiB;
    std::uint64_t deviceFree = std::numeric_limits<std::uint64_t>::max();
    bool known = true;
    int reads = 0;
    int releases = 0;
    int waits = 0;
    WorkingSetRoom room;
    WorkingSetRoom::Clock::time_point now = WorkingSetRoom::Clock::now();

    std::uint64_t Used() const { return held + unused + pending; }

    void Keep(bool emergency = false) {
        room.Keep(now, {
            [&]() -> std::optional<GpuWorkingSet> {
                ++reads;
                if (!known) return std::nullopt;
                return GpuWorkingSet{Used(), limit, deviceFree};
            },
            [&](std::uint64_t missing) {
                ++releases;
                const auto released = std::min(unused, missing);
                unused -= released;
                if (deviceFree != std::numeric_limits<std::uint64_t>::max()) deviceFree += released;
                Keep();
            },
            [&] {
                ++waits;
                unused += pending;
                pending = 0;
            },
        }, emergency);
    }

    void Later(std::chrono::milliseconds time) { now = std::max(now, WorkingSetRoom::Clock::now()) + time; }
};

void MissingTests() {
    Expect(WorkingSetRoom::ReserveFor(8192 * MiB) == 1536 * MiB && WorkingSetRoom::ReserveFor(4096 * MiB) == WorkingSetRoom::Reserve && WorkingSetRoom::ReserveFor(80 * MiB) == 20 * MiB && WorkingSetRoom::ReserveFor(0) == 0,
        "the submission headroom did not scale with the reported budget and stay bounded for small heaps");
    Expect(WorkingSetRoom::Missing({6656 * MiB, 8192 * MiB}) == 0, "room was missing at the scaled reserve boundary");
    Expect(WorkingSetRoom::Missing({8000 * MiB, 8192 * MiB}) == 1344 * MiB, "the missing bytes are wrong");
    Expect(WorkingSetRoom::Missing({9000 * MiB, 8192 * MiB}) == 2344 * MiB, "the missing bytes above the limit are wrong");
    Expect(WorkingSetRoom::Spare({6500 * MiB, 8192 * MiB}) == 156 * MiB && WorkingSetRoom::Spare({6500 * MiB, 8192 * MiB, 804 * MiB}) == 100 * MiB, "the spare memory is wrong");
    Expect(WorkingSetRoom::Spare({7500 * MiB, 8192 * MiB}) == 0 && WorkingSetRoom::Spare({100 * MiB, 8192 * MiB, 300 * MiB}) == 0, "a short device has spare memory");
    Expect(WorkingSetRoom::Missing({100 * MiB, 80 * MiB}) == 40 * MiB && WorkingSetRoom::Missing({0, 1}) == 0, "a small limit keeps too large a reserve");
    Expect(WorkingSetRoom::Missing({6400 * MiB, 8192 * MiB, 704 * MiB}) == 0 && WorkingSetRoom::Missing({6400 * MiB, 8192 * MiB, 200 * MiB}) == 504 * MiB, "the memory left for the whole device is ignored");
    Expect(WorkingSetRoom::Missing({8000 * MiB, 8192 * MiB, 500 * MiB}) == 1344 * MiB && WorkingSetRoom::Missing({100 * MiB, 8192 * MiB, 0}) == 100 * MiB, "the larger shortage does not count, or more than the GPU holds is missing");
}

void KeepTests() {
    Gpu far;
    far.held = 4000 * MiB;
    far.Keep();
    Expect(far.reads == 1 && far.releases == 0 && far.waits == 0, "a small working set released something");
    Expect(!far.room.Due(far.now + 19ms) && far.room.Due(far.now + 20ms), "a small working set is checked too often or too rarely");
    far.Keep();
    Expect(far.reads == 1, "the working set was read before it was due");

    Gpu close;
    close.held = 6500 * MiB;
    close.Keep();
    Expect(close.releases == 0 && close.room.Due(close.now + 1ms) && !close.room.Due(close.now + 999us), "a working set close to the limit is not checked every millisecond");

    Gpu unused;
    unused.held = 6100 * MiB;
    unused.unused = 1000 * MiB;
    unused.Keep();
    Expect(unused.releases == 1 && unused.waits == 0 && unused.Used() == 6656 * MiB - WorkingSetRoom::Extra, "unused memory was not released once and with some extra");
    Expect(unused.room.Totals().rounds == 1 && unused.room.Totals().without == 0 && unused.room.Totals().most == 7100 * MiB, "the counts of a round are wrong");

    Gpu device;
    device.held = 5000 * MiB;
    device.unused = 580 * MiB;
    device.deviceFree = 1400 * MiB;
    device.Keep();
    Expect(device.releases == 0 && device.room.Due(device.now + 1ms), "a device that is nearly short is not checked every millisecond");
    device.deviceFree = 250 * MiB;
    device.Later(1ms);
    device.Keep();
    Expect(device.releases == 1 && device.waits == 0 && device.deviceFree == 250 * MiB + 454 * MiB + WorkingSetRoom::Extra && device.room.Totals().deviceShort == 1, "a short device did not get unused memory back");

    Gpu pending;
    pending.held = 6100 * MiB;
    pending.pending = 1100 * MiB;
    pending.Keep();
    Expect(pending.releases == 2 && pending.waits == 1 && pending.Used() == 6656 * MiB - WorkingSetRoom::Extra, "memory of finished GPU work was not released");
    const auto afterWait = WorkingSetRoom::Clock::now();
    Expect(!pending.room.Due(afterWait + 99ms) && pending.room.Due(afterWait + 110ms), "a successful GPU wait did not apply a cooldown");
    pending.Later(110ms);
    pending.Keep();
    const auto afterCooldownCheck = pending.now;
    Expect(pending.waits == 1 && !pending.room.Due(afterCooldownCheck + 199ms) && pending.room.Due(afterCooldownCheck + 210ms), "a near-limit working set did not back off its next forced drain");
    pending.held = 5000 * MiB;
    pending.Later(210ms);
    pending.Keep();
    Expect(!pending.room.Due(pending.now + 19ms) && pending.room.Due(pending.now + 21ms), "a recovered working set did not return to its normal polling interval");

    Gpu critical;
    critical.held = 7100 * MiB;
    critical.pending = 1100 * MiB;
    critical.Keep();
    const auto emergencyPoll = critical.now + 10ms;
    Expect(critical.room.EmergencyPollDue(emergencyPoll), "the cooldown did not schedule an emergency memory check");
    Expect(!critical.room.EmergencyPollDue(emergencyPoll + 49ms) && critical.room.EmergencyPollDue(emergencyPoll + 50ms), "emergency memory checks were not throttled to 50 ms");
    Expect(WorkingSetRoom::EmergencyPressure(WorkingSetRoom::EmergencyAvailable) && !WorkingSetRoom::EmergencyPressure(WorkingSetRoom::EmergencyAvailable + 1u) && !WorkingSetRoom::EmergencyPressure(std::nullopt), "critical or unavailable process memory was classified incorrectly");
    critical.held = 8150 * MiB;
    critical.pending = 100 * MiB;
    critical.now = emergencyPoll + 50ms;
    const auto waitsBeforeEmergency = critical.waits;
    critical.Keep(true);
    Expect(critical.waits == waitsBeforeEmergency + 1, "critical memory did not bypass the adaptive cooldown");

    WorkingSetRoom emergencyGate;
    const auto pressureStart = critical.now;
    Expect(emergencyGate.EmergencyReclaimDue(WorkingSetRoom::EmergencyAvailable, pressureStart), "first emergency pressure episode did not release");
    Expect(!emergencyGate.EmergencyReclaimDue(WorkingSetRoom::EmergencyAvailable, pressureStart + 999ms) &&
        emergencyGate.EmergencyReclaimDue(WorkingSetRoom::EmergencyAvailable, pressureStart + 1s), "emergency reclamation was not bounded to one pass per second");
    Expect(!emergencyGate.EmergencyReclaimDue(WorkingSetRoom::EmergencyAvailable + 1u, pressureStart + 2s), "memory above the critical threshold triggered emergency reclamation");
    Expect(!emergencyGate.EmergencyReclaimDue(WorkingSetRoom::EmergencyRearmAvailable, pressureStart + 2s), "memory in the recovered range triggered an emergency pass");
    Expect(emergencyGate.EmergencyReclaimDue(WorkingSetRoom::EmergencyAvailable, pressureStart + 2s), "recovered memory did not rearm a new pressure episode");
    Expect(!emergencyGate.EmergencyReclaimDue(std::nullopt, pressureStart + 3s), "unknown process memory triggered emergency reclamation");

    Gpu criticalRelief;
    criticalRelief.held = 4000 * MiB;
    criticalRelief.unused = 128 * MiB;
    criticalRelief.now = emergencyPoll + 50ms;
    criticalRelief.room.Keep(criticalRelief.now, {
        [&]() -> std::optional<GpuWorkingSet> {
            ++criticalRelief.reads;
            return GpuWorkingSet{criticalRelief.Used(), criticalRelief.limit, criticalRelief.deviceFree};
        },
        [&](std::uint64_t missing) {
            ++criticalRelief.releases;
            const auto released = std::min(criticalRelief.unused, missing);
            criticalRelief.unused -= released;
        },
        [&] { ++criticalRelief.waits; },
    }, true);
    Expect(criticalRelief.releases == 1 && criticalRelief.waits == 0 && criticalRelief.unused < 128 * MiB,
        "critical process memory did not release idle resources when the GPU budget was otherwise comfortable");

    Gpu criticalUnknown;
    criticalUnknown.known = false;
    criticalUnknown.now = emergencyPoll + 50ms;
    criticalUnknown.Keep(true);
    Expect(criticalUnknown.releases == 1 && criticalUnknown.waits == 0,
        "critical process memory did not request idle cleanup when GPU telemetry was unavailable");

    Gpu full;
    full.held = 8150 * MiB;
    auto gap = 0ms;
    for (int round = 0; round < 8; ++round) {
        const auto waits = full.waits;
        full.Keep();
        Expect(full.waits == waits + 1, "a full working set did not wait once");
        const auto from = full.now;
        gap = 0ms;
        while (!full.room.Due(from + gap)) gap += 1ms;
        full.Later(gap);
    }
    Expect(full.room.Totals().without == 8 && gap >= WorkingSetRoom::LongestPause - 10ms && gap <= WorkingSetRoom::LongestPause + 200ms, "a full working set is retried too often: " + std::to_string(gap.count()) + " ms");
    full.held = 5000 * MiB;
    auto recoveryGap = 0ms;
    while (!full.room.Due(full.now + recoveryGap)) recoveryGap += 1ms;
    full.Later(recoveryGap);
    full.Keep();
    Expect(!full.room.Due(full.now + 19ms) && full.room.Due(full.now + 21ms), "a recovered working set did not return to normal polling");
    full.held = 8150 * MiB;
    full.Later(21ms);
    full.Keep();
    Expect(!full.room.Due(full.now + 99ms) && full.room.Due(full.now + 101ms), "the cooldown did not restart after pressure returned");

    Gpu unknown;
    unknown.known = false;
    unknown.Keep();
    unknown.Later(std::chrono::hours(10));
    unknown.Keep();
    Expect(unknown.reads == 1 && unknown.releases == 0, "a device without a limit was read again");
}

}

int main() {
    MissingTests();
    KeepTests();
    if (failures == 0) std::puts("working set room tests passed");
    return failures == 0 ? 0 : 1;
}
