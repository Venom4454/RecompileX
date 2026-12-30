#include "prx/libSceAgcDriver/Graphics/include/WorkingSetRoom.hpp"
#include <algorithm>
#include <cstdio>
#include <string>

namespace AgcDriver::Graphics {

namespace {

unsigned long long mebibytes(std::uint64_t bytes) {
    return static_cast<unsigned long long>(bytes >> 20u);
}

std::uint64_t deviceMissing(const GpuWorkingSet& set) noexcept {
    return set.deviceFree < WorkingSetRoom::DeviceReserve ? std::min(WorkingSetRoom::DeviceReserve - set.deviceFree, set.used) : 0u;
}

std::string deviceText(std::uint64_t free) {
    return free == std::numeric_limits<std::uint64_t>::max() ? "" : ", " + std::to_string(mebibytes(free)) + " MiB left for the whole device";
}

}

std::uint64_t WorkingSetRoom::Missing(const GpuWorkingSet& set) noexcept {
    const auto reserve = ReserveFor(set.limit);
    const auto allowed = set.limit - reserve;
    return std::max(set.used > allowed ? set.used - allowed : 0u, deviceMissing(set));
}

std::uint64_t WorkingSetRoom::Spare(const GpuWorkingSet& set) noexcept {
    if (Missing(set) != 0) return 0;
    const auto allowed = set.limit - ReserveFor(set.limit);
    return std::min(allowed - set.used, set.deviceFree - DeviceReserve);
}

bool WorkingSetRoom::EmergencyPollDue(Clock::time_point now) noexcept {
    if (Due(now) || now < nextEmergencyCheck) return false;
    nextEmergencyCheck = now + EmergencyCheckInterval;
    return true;
}

bool WorkingSetRoom::EmergencyReclaimDue(std::optional<std::uint64_t> available, Clock::time_point now) noexcept {
    if (!available) return false;
    if (*available > EmergencyRearmAvailable) {
        nextEmergencyReclaim = {};
        return false;
    }
    if (!EmergencyPressure(available) || now < nextEmergencyReclaim) return false;
    nextEmergencyReclaim = now + EmergencyReclaimInterval;
    return true;
}

void WorkingSetRoom::Keep(Clock::time_point now, const WorkingSetSteps& steps, bool emergency) {
    if (working || (!emergency && !Due(now))) return;
    working = true;
    const struct Done {
        bool& flag;
        ~Done() { flag = false; }
    } done{working};
    const auto before = steps.read();
    if (!before) {
        if (emergency) {
            ++totals.rounds;
            steps.releaseUnused(Extra);
        }
        next = Clock::time_point::max();
        return;
    }
    totals.most = std::max(totals.most, before->used);
    totals.leastFree = std::min(totals.leastFree, before->deviceFree);
    auto missing = Missing(*before);
    if (missing == 0 && !emergency) {
        const bool close = before->used + ReserveFor(before->limit) + Close > before->limit || before->deviceFree < DeviceReserve + Close;
        if (waitedRecently && close) {
            next = now + pause;
            pause = std::min<Clock::duration>(pause * 2, LongestPause);
        } else {
            next = now + (close ? CloseInterval : FarInterval);
            if (!close) {
                pause = ShortestPause;
                waitedRecently = false;
            }
        }
        return;
    }
    ++totals.rounds;
    if (deviceMissing(*before) != 0) ++totals.deviceShort;
    steps.releaseUnused(missing + Extra);
    auto after = steps.read().value_or(*before);
    if (missing = Missing(after); missing != 0) {
        ++totals.finished;
        steps.finishGpuWork();
        waitedRecently = true;
        steps.releaseUnused(missing + Extra);
        after = steps.read().value_or(after);
        missing = Missing(after);
    }
    totals.freed += before->used > after.used ? before->used - after.used : 0u;
    const auto ended = std::max(now, Clock::now());
    if (missing == 0) {
        const bool close = after.used + ReserveFor(after.limit) + Close > after.limit || after.deviceFree < DeviceReserve + Close;
        if (waitedRecently && close) {
            next = ended + pause;
            pause = std::min<Clock::duration>(pause * 2, LongestPause);
        } else {
            next = ended + (close ? CloseInterval : FarInterval);
            if (!close) {
                pause = ShortestPause;
                waitedRecently = false;
            }
        }
    } else {
        ++totals.without;
        next = ended + pause;
        pause = std::min<Clock::duration>(pause * 2, LongestPause);
    }
    report(ended, after);
}

void WorkingSetRoom::report(Clock::time_point now, const GpuWorkingSet& set) {
    if (reported && now - *reported < ReportInterval) return;
    reported = now;
    std::fprintf(stderr, "[working-set] made room %llu times, freed %llu MiB, %llu times after waiting for the GPU, %llu times without enough room; the GPU now holds %llu of %llu MiB, %llu MiB at most%s; %llu times because the whole device was short, least left %s\n", static_cast<unsigned long long>(totals.rounds - told.rounds),
        mebibytes(totals.freed - told.freed), static_cast<unsigned long long>(totals.finished - told.finished), static_cast<unsigned long long>(totals.without - told.without), mebibytes(set.used), mebibytes(set.limit), mebibytes(totals.most), deviceText(set.deviceFree).c_str(), static_cast<unsigned long long>(totals.deviceShort - told.deviceShort), totals.leastFree == std::numeric_limits<std::uint64_t>::max() ? "unknown" : (std::to_string(mebibytes(totals.leastFree)) + " MiB").c_str());
    told = totals;
}

void WorkingSetRoom::ReportLost(const std::optional<GpuWorkingSet>& set) const {
    if (!set) return;
    std::fprintf(stderr, "[working-set] at the GPU error the GPU holds %llu of %llu MiB, %llu MiB at most; made room %llu times, %llu times without enough room%s\n", mebibytes(set->used), mebibytes(set->limit), mebibytes(std::max(totals.most, set->used)), static_cast<unsigned long long>(totals.rounds), static_cast<unsigned long long>(totals.without), deviceText(set->deviceFree).c_str());
}

}
