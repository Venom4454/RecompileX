#include "prx/libkernel/Pthread/include/YieldBackoff.hpp"

#include <cstdio>
#include <cstdlib>

static void Require(bool value, const char* what) {
    if (value) return;
    std::fprintf(stderr, "yield backoff check failed: %s\n", what);
    std::exit(1);
}

int main() {
    YieldBackoff backoff;
    std::uint64_t now = 1000000;
    for (std::uint32_t index = 0; index <= YieldBackoff::Patience; ++index) {
        Require(backoff.Rests(now) == (index == YieldBackoff::Patience), "a run of yields rests once its patience is used up");
        backoff.Ended(now + 500);
        now += 1000;
    }
    for (int index = 0; index < 4; ++index) {
        Require(backoff.Rests(now), "the run goes on resting");
        backoff.Ended(now + 60000);
        now += 61000;
    }
    now += YieldBackoff::ApartNanos;
    Require(!backoff.Rests(now), "work between two yields ends the run");
    backoff.Ended(now);
    Require(!backoff.Rests(now + 100), "a new run starts with all its patience");
    std::puts("yield backoff tests passed");
    return 0;
}
