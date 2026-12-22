#ifndef CORE_RECOMPILER_SRC_TRANSLATIONPARTITION_HPP
#define CORE_RECOMPILER_SRC_TRANSLATIONPARTITION_HPP

#include <algorithm>
#include <cstddef>
#include <span>

namespace rx {

constexpr std::size_t FunctionBudget(std::size_t bytes, std::size_t instructions, std::size_t labels, std::size_t budget) {
    if (!budget) return bytes;
    if (bytes >= budget || instructions > budget / 128) return budget;
    const auto base = std::max(bytes, instructions * 128);
    if (labels > (budget - base) / 256) return budget;
    return base + labels * 256;
}

constexpr std::size_t TranslationPartCount(std::span<const std::size_t> functionSizes, std::size_t targetBytes,
                                           std::size_t fallbackParts) {
    if (targetBytes == 0) return fallbackParts == 0 ? 1 : fallbackParts;
    std::size_t parts = 1;
    std::size_t inPart = 0;
    for (const auto bytes : functionSizes) {
        const auto remaining = inPart < targetBytes ? targetBytes - inPart : 0;
        if (inPart != 0 && bytes > remaining) {
            ++parts;
            inPart = 0;
        }
        if (bytes >= targetBytes) inPart = targetBytes;
        else inPart += bytes;
    }
    return parts;
}

constexpr bool StartTranslationPart(std::size_t bytesInPart, std::size_t nextFunctionBytes, std::size_t budget,
                                    std::size_t partIndex, std::size_t partCount) {
    if (bytesInPart == 0 || partCount <= 1 || partIndex >= partCount - 1) return false;
    return nextFunctionBytes > budget - (bytesInPart < budget ? bytesInPart : budget);
}

}

#endif
