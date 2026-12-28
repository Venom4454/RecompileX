#include "prx/libSceAgcDriver/Graphics/include/DrawResourcePhaseTotals.hpp"
#include <cstdio>

int main() {
    AgcDriver::Graphics::DrawResourcePhaseTotals totals;
    totals.bindingsUs = 1;
    totals.imageResolveUs = 2;
    totals.uploadUs = 3;
    totals.descriptorsUs = 4;
    totals.otherUs = 5;
    totals.addressOtherUs = 6;
    totals.Reset();
    if (totals.bindingsUs != 0 || totals.imageResolveUs != 0 || totals.uploadUs != 0 ||
        totals.descriptorsUs != 0 || totals.otherUs != 0 || totals.addressOtherUs != 0) return 1;
    std::puts("draw resource phase totals reset passed");
    return 0;
}
