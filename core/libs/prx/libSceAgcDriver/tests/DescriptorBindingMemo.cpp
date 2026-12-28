#include "prx/libSceAgcDriver/Graphics/include/DescriptorBindingMemo.hpp"
#include <cstdio>

using AgcDriver::Graphics::DescriptorBindingMemo;

int main() {
    DescriptorBindingMemo<std::uintptr_t, std::uintptr_t> memo;
    bool ok = true;
    const auto expect = [&](bool value, const char* text) {
        if (value) return;
        std::fprintf(stderr, "FAIL: %s\n", text);
        ok = false;
    };
    expect(memo.NeedsBind(false, 0, 1, 0, 11), "unsuppressed binding was skipped");
    expect(memo.NeedsBind(true, 0, 1, 0, 11), "enabled suppression did not bind after an unsuppressed bind");
    expect(!memo.NeedsBind(true, 0, 1, 0, 11), "enabled suppression did not memoize an identical binding");
    expect(memo.NeedsBind(false, 0, 1, 0, 12), "suppression-disabled bind was skipped");
    expect(memo.NeedsBind(true, 0, 1, 0, 11), "suppression-disabled bind left stale descriptor memo state");
    expect(!memo.NeedsBind(true, 0, 1, 0, 11), "rebound descriptor was not memoized");
    expect(memo.NeedsBind(0, 1, 1, 12), "a distinct set index was not bound");
    expect(!memo.NeedsBind(0, 1, 0, 11), "another set index invalidated a compatible binding");
    expect(memo.NeedsBind(0, 1, 0, 13), "changed descriptor set was not rebound");
    expect(memo.NeedsBind(0, 2, 0, 11), "layout change did not require rebinding");
    expect(memo.NeedsBind(0, 1, 0, 11), "return to a previous layout incorrectly reused stale binding state");
    expect(memo.NeedsBind(1, 1, 0, 11), "another bind point shared descriptor state");
    expect(!memo.NeedsBind(0, 1, 0, 11), "another bind point invalidated graphics state");
    memo.InvalidatePoint(0);
    expect(memo.NeedsBind(0, 1, 0, 11), "bind-point invalidation did not clear graphics bindings");
    expect(!memo.NeedsBind(1, 1, 0, 11), "bind-point invalidation cleared another bind point");
    memo.Invalidate();
    expect(memo.NeedsBind(0, 1, 0, 11), "explicit invalidation did not clear bindings");
    DescriptorBindingMemo<std::uintptr_t, std::uintptr_t> bounded;
    for (std::uint32_t index = 0; index < 64; ++index) expect(bounded.NeedsBind(0, 1, index, index + 1u), "a new entry in the bounded memo was skipped");
    expect(bounded.NeedsBind(0, 1, 64, 65), "overflow entry was incorrectly skipped");
    expect(bounded.NeedsBind(0, 1, 64, 65), "overflow entry was incorrectly treated as cached");
    if (ok) std::puts("descriptor binding memo tests passed");
    return ok ? 0 : 1;
}
