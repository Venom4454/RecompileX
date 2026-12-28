#include "prx/libSceAgcDriver/Execution/include/Driver/Shaders/PicturePace.hpp"
#include <cstdint>
#include <cstdio>

using AgcDriver::DriverDetail::PicturePace;

namespace {

bool Expect(const char* what, bool actual, bool expected) {
    if (actual == expected) return true;
    std::fprintf(stderr, "%s: %s\n", what, actual ? "late" : "in time");
    return false;
}

bool Run(PicturePace& pace, PicturePace::Clock::time_point& now, std::uint64_t& presents, std::uint64_t perSecond, int seconds) {
    bool late = false;
    for (int second = 0; second < seconds; ++second) {
        for (int step = 0; step < 4; ++step) {
            now += std::chrono::milliseconds(250);
            presents += perSecond / 4u;
            late = pace.Late(presents, now);
        }
    }
    return late;
}

}

int main() {
    PicturePace pace;
    PicturePace::Clock::time_point now{};
    std::uint64_t presents = 100;
    bool passed = Expect("before the first window", pace.Late(presents, now), false);
    passed = Expect("sixty pictures a second", Run(pace, now, presents, 60, 3), false) && passed;
    passed = Expect("twelve pictures a second", Run(pace, now, presents, 12, 3), true) && passed;
    passed = Expect("the same moment again", pace.Late(presents, now), true) && passed;
    passed = Expect("no pictures at all", Run(pace, now, presents, 0, 2), false) && passed;
    passed = Expect("twelve again", Run(pace, now, presents, 12, 2), true) && passed;
    presents = 0;
    passed = Expect("a new title keeps the answer until it is measured", pace.Late(presents, now), true) && passed;
    passed = Expect("sixty after it", Run(pace, now, presents, 60, 2), false) && passed;
    if (passed) std::puts("picture pace tests passed");
    return passed ? 0 : 1;
}
