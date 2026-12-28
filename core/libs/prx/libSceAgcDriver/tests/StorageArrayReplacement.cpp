#include "prx/libSceAgcDriver/Graphics/include/StorageArrayReplacement.hpp"
#include <cstdio>

using AgcDriver::Graphics::StorageArrayExtent;
using AgcDriver::Graphics::StorageArraySupersedes;

int main() {
    bool ok = true;
    const auto expect = [&](bool value, const char* text) {
        if (value) return;
        std::fprintf(stderr, "FAIL: %s\n", text);
        ok = false;
    };
    const StorageArrayExtent smaller{true, true, 0x100000u, 0u, 5u, 7u, 2048u, 1024u, 3u, 32u, 1u, 0x200000u};
    const StorageArrayExtent larger{true, true, 0x100000u, 0u, 15u, 7u, 2048u, 1024u, 3u, 32u, 1u, 0x200000u};
    expect(StorageArraySupersedes(smaller, larger), "matching larger array did not supersede the smaller cached array");
    expect(!StorageArraySupersedes(larger, smaller), "a smaller array superseded a larger cached array");
    auto mismatch = larger;
    mismatch.baseAddress += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a different base address was treated as the same surface");
    mismatch = larger;
    mismatch.pipeBankXor += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a different pipe bank xor was treated as the same surface");
    mismatch = larger;
    mismatch.width += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a different width was treated as the same surface");
    mismatch = larger;
    mismatch.height += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a different height was treated as the same surface");
    mismatch = larger;
    mismatch.tileMode += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a different tile mode was treated as the same surface");
    mismatch = larger;
    mismatch.format += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a different format was treated as the same surface");
    mismatch = larger;
    mismatch.mipCount += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a different mip count was treated as the same surface");
    mismatch = larger;
    mismatch.dccAddress += 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "different DCC metadata was treated as the same surface");
    mismatch = larger;
    mismatch.baseArray = 1u;
    expect(!StorageArraySupersedes(smaller, mismatch), "a nonzero larger base array was accepted");
    mismatch = smaller;
    mismatch.arrayOr2D = false;
    expect(!StorageArraySupersedes(mismatch, larger), "an unrelated dimension was accepted");
    mismatch = larger;
    mismatch.array = false;
    expect(!StorageArraySupersedes(smaller, mismatch), "a non-array larger resource was accepted");
    if (ok) std::puts("storage array replacement tests passed");
    return ok ? 0 : 1;
}
