#include "TranslationPartition.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <array>

namespace {

void Require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

}

int main() {
    constexpr std::size_t mebibyte = 1024u * 1024u;
    constexpr std::size_t target = 64u * mebibyte;
    Require(rx::TranslationPartCount({}, target, 32) == 1, "empty output must use one unit");
    const std::array<std::size_t, 1> exact{target};
    Require(rx::TranslationPartCount(exact, target, 32) == 1, "one exact target must use one unit");
    const std::array<std::size_t, 2> over{target, 1};
    Require(rx::TranslationPartCount(over, target, 32) == 2, "whole-function target partition count failed");
    const std::array<std::size_t, 4> balanced{48u * mebibyte, 48u * mebibyte, 48u * mebibyte, 49u * mebibyte};
    Require(rx::TranslationPartCount(balanced, target, 32) == 4, "multi-unit partition count failed");
    const std::array<std::size_t, 1> oversizedFunction{128u * mebibyte};
    Require(rx::TranslationPartCount(oversizedFunction, target, 32) == 1,
            "one function larger than the target must not create empty synthetic units");
    Require(rx::TranslationPartCount(exact, 0, 0) == 1, "zero fallback must be normalized");
    Require(!rx::StartTranslationPart(0, std::numeric_limits<std::size_t>::max(), 64u * mebibyte, 0, 4),
            "an individual function must never be split");
    Require(rx::StartTranslationPart(40u * mebibyte, 30u * mebibyte, 64u * mebibyte, 0, 4),
            "complete functions should move when they exceed remaining target room");
    Require(!rx::StartTranslationPart(40u * mebibyte, 30u * mebibyte, 64u * mebibyte, 3, 4),
            "last unit must accept all remaining complete functions");
    Require(rx::FunctionBudget(60, 2, 0, 1024) == 256, "dense instructions lost their charge");
    Require(rx::FunctionBudget(400, 2, 2, 1024) == 912, "control flow must count toward the unit budget");
    Require(rx::FunctionBudget(60, std::numeric_limits<std::size_t>::max(), 0, 1024) == 1024, "instruction budget must saturate");
    Require(rx::FunctionBudget(60, 1, std::numeric_limits<std::size_t>::max(), 1024) == 1024, "label budget must saturate");
    Require(rx::FunctionBudget(60, 1, std::numeric_limits<std::size_t>::max(), 0) == 60, "fixed-count mode must keep byte weights");
    std::cout << "translation partition tests: 14 passed\n";
}
