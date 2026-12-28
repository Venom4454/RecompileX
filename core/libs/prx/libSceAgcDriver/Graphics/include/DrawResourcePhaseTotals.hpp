#pragma once

namespace AgcDriver::Graphics {

struct DrawResourcePhaseTotals {
    double bindingsUs = 0;
    double imageResolveUs = 0;
    double uploadUs = 0;
    double descriptorsUs = 0;
    double otherUs = 0;
    double addressOtherUs = 0;

    void Reset() noexcept {
        bindingsUs = 0;
        imageResolveUs = 0;
        uploadUs = 0;
        descriptorsUs = 0;
        otherUs = 0;
        addressOtherUs = 0;
    }
};

}
