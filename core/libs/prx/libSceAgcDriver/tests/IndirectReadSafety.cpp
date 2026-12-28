#include "prx/libSceAgcDriver/Graphics/include/IndirectReadSafety.hpp"
#include <cstdio>

using AgcDriver::Graphics::IndirectReadNeedsLeaseFinish;

int main() {
    bool ok = true;
    const auto expect = [&](bool value, const char* text) {
        if (value) return;
        std::fprintf(stderr, "FAIL: %s\n", text);
        ok = false;
    };
    expect(!IndirectReadNeedsLeaseFinish(true, false, true), "settled arguments without a count buffer requested a lease finish");
    expect(!IndirectReadNeedsLeaseFinish(true, true, true), "settled arguments and count requested a lease finish");
    expect(IndirectReadNeedsLeaseFinish(false, false, true), "unsettled arguments skipped the lease finish");
    expect(IndirectReadNeedsLeaseFinish(true, true, false), "unsettled count skipped the lease finish");
    expect(IndirectReadNeedsLeaseFinish(false, true, true), "unsettled arguments with settled count skipped the lease finish");
    if (ok) std::puts("indirect read safety tests passed");
    return ok ? 0 : 1;
}
