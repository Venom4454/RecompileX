#include "prx/libSceAgcDriver/Graphics/include/LaneConditions.hpp"
#include <algorithm>
#include <cstddef>
#include <spirv/unified1/spirv.hpp>
#include <vector>

namespace AgcDriver::Graphics {

namespace {

constexpr std::size_t HeaderWords = 5;
constexpr std::uint32_t LargestIdBound = 0x3fffffu;

bool readsOtherLanes(std::uint32_t opcode) {
    return (opcode >= spv::OpGroupNonUniformElect && opcode <= spv::OpGroupNonUniformQuadSwap) || (opcode >= spv::OpDPdx && opcode <= spv::OpFwidthCoarse) || (opcode >= spv::OpSubgroupBallotKHR && opcode <= spv::OpSubgroupReadInvocationKHR);
}

bool plainArithmetic(std::uint32_t opcode) {
    switch (opcode) {
        case spv::OpExtInst:
        case spv::OpVectorShuffle:
        case spv::OpCompositeConstruct:
        case spv::OpCompositeExtract:
        case spv::OpCompositeInsert:
        case spv::OpCopyObject:
        case spv::OpTranspose:
            return true;
        default:
            return (opcode >= spv::OpConvertFToU && opcode < spv::OpDPdx) || opcode == spv::OpVectorExtractDynamic || opcode == spv::OpVectorInsertDynamic;
    }
}

}

bool SelectsLaneResults(std::span<const std::uint32_t> spirv) {
    if (spirv.size() < HeaderWords || spirv[0] != spv::MagicNumber || spirv[3] > LargestIdBound) return false;
    std::vector<bool> fromLanes(spirv[3]);
    const auto holdsLanes = [&](std::uint32_t id) { return id < fromLanes.size() && fromLanes[id]; };
    for (std::size_t at = HeaderWords; at < spirv.size();) {
        const std::uint32_t opcode = spirv[at] & spv::OpCodeMask;
        const std::size_t length = spirv[at] >> spv::WordCountShift;
        if (length == 0 || length > spirv.size() - at) return false;
        const auto operands = length > 3u ? spirv.subspan(at + 3u, length - 3u) : std::span<const std::uint32_t>{};
        const bool lanes = readsOtherLanes(opcode);
        if (lanes || plainArithmetic(opcode)) {
            const bool lazy = opcode == spv::OpSelect || opcode == spv::OpLogicalAnd || opcode == spv::OpLogicalOr;
            if (lazy && !operands.empty() && std::ranges::any_of(operands.subspan(1), holdsLanes)) return true;
            if (length > 2u && spirv[at + 2u] < fromLanes.size() && (lanes || std::ranges::any_of(operands, holdsLanes))) fromLanes[spirv[at + 2u]] = true;
        }
        at += length;
    }
    return false;
}

std::uint32_t ShaderModuleGeneration([[maybe_unused]] std::span<const std::uint32_t> spirv) {
#ifdef __APPLE__
    return SelectsLaneResults(spirv) ? 0x4000u : 0u;
#else
    return 0u;
#endif
}

}
