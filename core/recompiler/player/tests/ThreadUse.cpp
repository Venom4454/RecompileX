#include "../ThreadUse.hpp"

#include <cstdlib>
#include <iostream>

static void Expect(const std::string& got, const std::string& want) {
    if (got == want) return;
    std::cerr << "got:  " << got << "\nwant: " << want << '\n';
    std::exit(1);
}

int main() {
    constexpr std::uint64_t Ms = 1000000;
    rx::player::ThreadUse use;
    Expect(use.Report({{1, "draw", 5 * Ms, 1 * Ms}, {2, "", 3 * Ms, 0}}, 1000 * Ms, 8), "");
    Expect(use.Report({{1, "draw", 25 * Ms, 11 * Ms}, {2, "", 4 * Ms, 0}, {3, "", 7 * Ms, 2 * Ms}, {4, "idle", 0, 0}}, 1000 * Ms, 8),
           "processor ms, own+system, over 1000 ms: all x4 28+12; draw 20+10, unnamed x2 8+2");
    Expect(use.Report({{1, "draw", 26 * Ms, 11 * Ms}, {3, "", 2 * Ms, 2 * Ms}, {5, "late", 9 * Ms, 0}}, 1000 * Ms, 1),
           "processor ms, own+system, over 1000 ms: all x3 10+0; late 9+0");
    std::cout << "thread use tests passed\n";
    return 0;
}
