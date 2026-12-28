#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 64;
constexpr std::uint32_t Inputs = 4;
constexpr std::uint32_t Results = 16;
constexpr std::uint32_t Batches = 24;
alignas(256) std::array<std::uint32_t, Threads * Inputs> Input{};
alignas(256) std::array<std::uint32_t, Threads * Results> Output{};

enum class Kind { Halves, Float, Close, Word };
enum class Skip { None, AnyNan, Infinite };

struct Result {
    const char* name;
    Kind kind;
    std::uint32_t steps;
    Skip skip = Skip::None;
    bool product = false;
};

alignas(256) constexpr std::array<std::uint32_t, 78> ScalarHalfCode{
    0x34020084, 0x34060086, 0xe0301000, 0x80000401, 0xe0301004, 0x80000501, 0xe0301008, 0x80000601,
    0xe030100c, 0x80000701, 0xbf8c3f70, 0x7e1e0306, 0x7e200306, 0x7e220306, 0x7e260306, 0x7e280306,
    0x7e2a0306, 0x7e2e0306, 0x7e300306, 0x7e320306, 0x64140b04, 0x66160b04, 0x68180b04, 0x6a1a0b04,
    0x741c0b04, 0xd539020f, 0x20020b04, 0xd7511010, 0x041a0b04, 0xd7544811, 0x441a0b04, 0xd7570012,
    0x03fe0a80, 0x00003a00, 0xd7570013, 0x041a0b04, 0xd74ba814, 0x441a0b04, 0x7e2aa904, 0x7e2cab05,
    0x7e2ebf04, 0x64300af9, 0x04051504, 0x6a320af9, 0x25040504, 0xe0701000, 0x80010a03, 0xe0701004,
    0x80010b03, 0xe0701008, 0x80010c03, 0xe070100c, 0x80010d03, 0xe0701010, 0x80010e03, 0xe0701014,
    0x80010f03, 0xe0701018, 0x80011003, 0xe070101c, 0x80011103, 0xe0701020, 0x80011203, 0xe0701024,
    0x80011303, 0xe0701028, 0x80011403, 0xe070102c, 0x80011503, 0xe0701030, 0x80011603, 0xe0701034,
    0x80011703, 0xe0701038, 0x80011803, 0xe070103c, 0x80011903, 0xbf810000,
};

constexpr std::array<Result, 16> ScalarHalfResults{{
    {"v_add_f16 v10, v4, v5", Kind::Halves, 1u},
    {"v_sub_f16 v11, v4, v5", Kind::Halves, 1u},
    {"v_subrev_f16 v12, v4, v5", Kind::Halves, 1u},
    {"v_mul_f16 v13, v4, v5", Kind::Halves, 1u},
    {"v_min_f16 v14, v4, v5", Kind::Halves, 1u},
    {"v_max_f16 v15, -v4, |v5|", Kind::Halves, 1u},
    {"v_min3_f16 v16, v4, v5, v6 op_sel:[0,1,0,0]", Kind::Halves, 1u},
    {"v_max3_f16 v17, v4, -v5, v6 op_sel:[1,0,0,1]", Kind::Halves, 1u},
    {"v_med3_f16 v18, 0, v5, 0x3a00", Kind::Halves, 1u},
    {"v_med3_f16 v19, v4, v5, v6", Kind::Halves, 1u, Skip::AnyNan},
    {"v_fma_f16 v20, v4, -v5, v6 op_sel:[1,0,1,0] clamp", Kind::Halves, 1u, Skip::None, true},
    {"v_rcp_f16 v21, v4", Kind::Halves, 1u},
    {"v_sqrt_f16 v22, v5", Kind::Halves, 1u},
    {"v_fract_f16 v23, v4", Kind::Halves, 1u, Skip::Infinite},
    {"v_add_f16_sdwa v24, v4, v5 dst_sel:WORD_1 dst_unused:UNUSED_PRESERVE src0_sel:WORD_1 src1_sel:WORD_0", Kind::Halves, 1u},
    {"v_mul_f16_sdwa v25, v4, |v5| dst_sel:WORD_1 dst_unused:UNUSED_PAD src0_sel:WORD_0 src1_sel:WORD_1", Kind::Halves, 1u},
}};

alignas(256) constexpr std::array<std::uint32_t, 82> PackedHalfCode{
    0x34020084, 0x34060086, 0xe0301000, 0x80000401, 0xe0301004, 0x80000501, 0xe0301008, 0x80000601,
    0xe030100c, 0x80000701, 0xbf8c3f70, 0x7e1e0306, 0x7e200306, 0x7e220306, 0x7e260306, 0x7e280306,
    0x7e2a0306, 0x7e2e0306, 0x7e300306, 0x7e320306, 0xcc0f400a, 0x18020b04, 0xcc10480b, 0x10020b04,
    0xcc0e420c, 0x3c1a0b04, 0xcc11400d, 0x18020b04, 0xcc12500e, 0x58020b04, 0x781e0b04, 0xcc104010,
    0x10020af6, 0xcc0fc011, 0x18020b04, 0xcc206812, 0x1c1a0b04, 0xcc214213, 0x9c1a0b04, 0xcc22d014,
    0x1c1a0b04, 0xd7110815, 0x00020b04, 0xd7570016, 0x020208f2, 0x7e2e1507, 0x7e301705, 0x7e3202f9,
    0x00041504, 0xe0701000, 0x80010a03, 0xe0701004, 0x80010b03, 0xe0701008, 0x80010c03, 0xe070100c,
    0x80010d03, 0xe0701010, 0x80010e03, 0xe0701014, 0x80010f03, 0xe0701018, 0x80011003, 0xe070101c,
    0x80011103, 0xe0701020, 0x80011203, 0xe0701024, 0x80011303, 0xe0701028, 0x80011403, 0xe070102c,
    0x80011503, 0xe0701030, 0x80011603, 0xe0701034, 0x80011703, 0xe0701038, 0x80011803, 0xe070103c,
    0x80011903, 0xbf810000,
};

constexpr std::array<Result, 16> PackedHalfResults{{
    {"v_pk_add_f16 v10, v4, v5", Kind::Halves, 1u},
    {"v_pk_mul_f16 v11, v4, v5 op_sel:[1,0] op_sel_hi:[0,1]", Kind::Halves, 1u},
    {"v_pk_fma_f16 v12, v4, v5, v6 neg_lo:[1,0,0] neg_hi:[0,1,0]", Kind::Halves, 1u, Skip::None, true},
    {"v_pk_min_f16 v13, v4, v5", Kind::Halves, 1u},
    {"v_pk_max_f16 v14, v4, v5 op_sel:[0,1] neg_lo:[0,1]", Kind::Halves, 1u},
    {"v_pk_fmac_f16 v15, v4, v5", Kind::Halves, 1u, Skip::None, true},
    {"v_pk_mul_f16 v16, 4.0, v5 op_sel_hi:[0,1]", Kind::Halves, 1u},
    {"v_pk_add_f16 v17, v4, v5 clamp", Kind::Halves, 1u},
    {"v_fma_mix_f32 v18, v4, v5, v6 op_sel:[1,0,1] op_sel_hi:[1,1,1]", Kind::Float, 4u, Skip::None, true},
    {"v_fma_mixlo_f16 v19, v4, |v5|, -v6 op_sel_hi:[1,1,1]", Kind::Halves, 1u},
    {"v_fma_mixhi_f16 v20, v4, v5, v6 op_sel:[0,1,0] op_sel_hi:[1,1,1] clamp", Kind::Halves, 1u},
    {"v_pack_b32_f16 v21, v4, v5 op_sel:[1,0,0]", Kind::Halves, 1u},
    {"v_med3_f16 v22, 1.0, v4, 0", Kind::Halves, 1u},
    {"v_cvt_f16_f32 v23, v7", Kind::Halves, 1u},
    {"v_cvt_f32_f16 v24, v5", Kind::Float, 4u},
    {"v_mov_b32_sdwa v25, v4 dst_sel:WORD_1 dst_unused:UNUSED_PRESERVE src0_sel:WORD_0", Kind::Word, 0u},
}};

alignas(256) constexpr std::array<std::uint32_t, 76> SingleCode{
    0x34020084, 0x34060086, 0xe0301000, 0x80000401, 0xe0301004, 0x80000501, 0xe0301008, 0x80000601,
    0xe030100c, 0x80000701, 0xbf8c3f70, 0x7e1e0306, 0x7e200306, 0x7e220306, 0x7e260306, 0x7e280306,
    0x7e2a0306, 0x7e2e0306, 0x7e300306, 0x7e320306, 0x1e140b04, 0xd510000b, 0x20020b04, 0xd551000c,
    0x041a0b04, 0xd554020d, 0x041a0b04, 0xd557000e, 0x020208ff, 0x42c80000, 0xd557000f, 0x041a0b04,
    0x7e204104, 0x7e225504, 0x7e246705, 0x7e265d05, 0x7e284f05, 0x7e2a4b06, 0x7e2c6b06, 0x7e2e6d06,
    0xd54b8018, 0x841a0b04, 0x5e320f04, 0xe0701000, 0x80010a03, 0xe0701004, 0x80010b03, 0xe0701008,
    0x80010c03, 0xe070100c, 0x80010d03, 0xe0701010, 0x80010e03, 0xe0701014, 0x80010f03, 0xe0701018,
    0x80011003, 0xe070101c, 0x80011103, 0xe0701020, 0x80011203, 0xe0701024, 0x80011303, 0xe0701028,
    0x80011403, 0xe070102c, 0x80011503, 0xe0701030, 0x80011603, 0xe0701034, 0x80011703, 0xe0701038,
    0x80011803, 0xe070103c, 0x80011903, 0xbf810000,
};

constexpr std::array<Result, 16> SingleResults{{
    {"v_min_f32 v10, v4, v5", Kind::Float, 4u},
    {"v_max_f32 v11, -v4, v5", Kind::Float, 4u},
    {"v_min3_f32 v12, v4, v5, v6", Kind::Float, 4u},
    {"v_max3_f32 v13, v4, |v5|, v6", Kind::Float, 4u},
    {"v_med3_f32 v14, 0x42c80000, v4, 0", Kind::Float, 4u},
    {"v_med3_f32 v15, v4, v5, v6", Kind::Float, 0u, Skip::AnyNan},
    {"v_fract_f32 v16, v4", Kind::Float, 1u, Skip::Infinite},
    {"v_rcp_f32 v17, v4", Kind::Float, 4u},
    {"v_sqrt_f32 v18, v5", Kind::Float, 4u},
    {"v_rsq_f32 v19, v5", Kind::Float, 4u},
    {"v_log_f32 v20, v5", Kind::Close, 0u, Skip::Infinite},
    {"v_exp_f32 v21, v6", Kind::Float, 64u},
    {"v_sin_f32 v22, v6", Kind::Close, 0u, Skip::Infinite},
    {"v_cos_f32 v23, v6", Kind::Close, 0u, Skip::Infinite},
    {"v_fma_f32 v24, v4, v5, -v6 clamp", Kind::Float, 4u, Skip::None, true},
    {"v_cvt_pkrtz_f16_f32 v25, v4, v7", Kind::Halves, 1u},
}};

alignas(256) constexpr std::array<std::uint32_t, 101> CompareCode{
    0x34020084, 0x34060086, 0xe0301000, 0x80000401, 0xe0301004, 0x80000501, 0xe0301008, 0x80000601,
    0xe030100c, 0x80000701, 0xbf8c3f70, 0x7e1e0306, 0x7e200306, 0x7e220306, 0x7e260306, 0x7e280306,
    0x7e2a0306, 0x7e2e0306, 0x7e300306, 0x7e320306, 0xd48f006a, 0x00017104, 0xd501000a, 0x01a90280,
    0xd48f016a, 0x20017104, 0xd501000b, 0x01a90280, 0xd488006a, 0x0001ff07, 0x000001f8, 0xd501000c,
    0x01a90280, 0xd488016a, 0x0001ff07, 0x00000207, 0xd501000d, 0x01a90280, 0xd48f006a, 0x00010705,
    0xd501000e, 0x01a90280, 0x7c020d07, 0xd501000f, 0x01a90280, 0x7c120d07, 0xd5010010, 0x01a90280,
    0x7d980b04, 0xd5010011, 0x01a90280, 0x7dda0b04, 0xd5010012, 0x01a90280, 0xcc0a4813, 0x10020b04,
    0xcc044014, 0x10020a83, 0xd7034815, 0x00020b04, 0x7e2c0cf9, 0x00050604, 0x362e0af9, 0x06051404,
    0xd7070018, 0x00020a85, 0xcc094019, 0x141a0b04, 0xe0701000, 0x80010a03, 0xe0701004, 0x80010b03,
    0xe0701008, 0x80010c03, 0xe070100c, 0x80010d03, 0xe0701010, 0x80010e03, 0xe0701014, 0x80010f03,
    0xe0701018, 0x80011003, 0xe070101c, 0x80011103, 0xe0701020, 0x80011203, 0xe0701024, 0x80011303,
    0xe0701028, 0x80011403, 0xe070102c, 0x80011503, 0xe0701030, 0x80011603, 0xe0701034, 0x80011703,
    0xe0701038, 0x80011803, 0xe070103c, 0x80011903, 0xbf810000,
};

constexpr std::array<Result, 16> CompareResults{{
    {"v_cmp_class_f16 vcc, v4, 0x38", Kind::Word, 0u},
    {"v_cmp_class_f16 vcc, -|v4|, 56", Kind::Word, 0u},
    {"v_cmp_class_f32 vcc, v7, 0x1f8", Kind::Word, 0u},
    {"v_cmp_class_f32 vcc, |v7|, 0x207", Kind::Word, 0u},
    {"v_cmp_class_f16 vcc, v5, 3", Kind::Word, 0u},
    {"v_cmp_lt_f32 vcc, v7, v6", Kind::Word, 0u},
    {"v_cmp_nge_f32 vcc, v7, v6", Kind::Word, 0u},
    {"v_cmp_gt_f16 vcc, v4, v5", Kind::Word, 0u},
    {"v_cmp_neq_f16 vcc, v4, v5", Kind::Word, 0u},
    {"v_pk_add_u16 v19, v4, v5 op_sel:[1,0] op_sel_hi:[0,1]", Kind::Word, 0u},
    {"v_pk_lshlrev_b16 v20, 3, v5 op_sel_hi:[0,1]", Kind::Word, 0u},
    {"v_add_nc_u16 v21, v4, v5 op_sel:[1,0,1]", Kind::Word, 0u},
    {"v_cvt_f32_u32_sdwa v22, v4 dst_sel:DWORD dst_unused:UNUSED_PAD src0_sel:WORD_1", Kind::Float, 4u},
    {"v_and_b32_sdwa v23, v4, v5 dst_sel:WORD_0 dst_unused:UNUSED_PRESERVE src0_sel:WORD_1 src1_sel:DWORD", Kind::Word, 0u},
    {"v_lshrrev_b16 v24, 5, v5", Kind::Word, 0u},
    {"v_pk_mad_u16 v25, v4, v5, v6 op_sel_hi:[0,1,1]", Kind::Word, 0u},
}};

struct Program {
    const char* name;
    std::span<const std::uint32_t> code;
    const std::array<Result, Results>& results;
};

const std::array<Program, 4> Programs{{{"scalar halves", ScalarHalfCode, ScalarHalfResults}, {"packed halves", PackedHalfCode, PackedHalfResults}, {"single precision", SingleCode, SingleResults}, {"tests and integers", CompareCode, CompareResults}}};

std::uint64_t Seed = 0x9e3779b97f4a7c15ull;

std::uint32_t Next() {
    Seed += 0x9e3779b97f4a7c15ull;
    std::uint64_t z = Seed;
    z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27u)) * 0x94d049bb133111ebull;
    return static_cast<std::uint32_t>(z ^ (z >> 31u));
}

std::uint32_t Half() {
    const std::uint32_t bits = Next();
    const std::uint32_t sign = (bits >> 31u) << 15u;
    const std::uint32_t mantissa = bits & 0x3ffu;
    switch ((bits >> 16u) % 16u) {
    case 0u: return sign;
    case 1u: return sign | 0x7c00u;
    case 2u: return sign | 0x7c00u | std::max(mantissa, 1u);
    case 3u: return sign | 0x3c00u;
    default: return sign | ((9u + (bits >> 20u) % 12u) << 10u) | mantissa;
    }
}

std::uint32_t Single() {
    const std::uint32_t bits = Next();
    const std::uint32_t sign = bits & 0x80000000u;
    const std::uint32_t mantissa = bits & 0x7fffffu;
    switch (Next() % 16u) {
    case 0u: return sign;
    case 1u: return sign | 0x7f800000u;
    case 2u: return sign | 0x7f800000u | std::max(mantissa, 1u);
    case 3u: return sign | 0x3f800000u;
    default: return sign | ((117u + (bits >> 23u) % 18u) << 23u) | mantissa;
    }
}

std::array<std::uint32_t, 4> BufferDescriptor(const void* data, std::uint32_t bytes) {
    const auto address = reinterpret_cast<std::uintptr_t>(data);
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu), bytes, 0x31016facu};
}

std::string Hex(std::uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08x", value);
    return text;
}

bool HalfNan(std::uint32_t half) { return (half & 0x7fffu) > 0x7c00u; }
bool SingleNan(std::uint32_t bits) { return (bits & 0x7fffffffu) > 0x7f800000u; }

bool Within(std::uint32_t lhs, std::uint32_t rhs, std::uint32_t signBit, std::uint32_t steps) {
    const auto order = [&](std::uint32_t bits) { return (bits & signBit) != 0u ? -static_cast<std::int64_t>(bits & (signBit - 1u)) : static_cast<std::int64_t>(bits); };
    return std::abs(order(lhs) - order(rhs)) <= static_cast<std::int64_t>(steps);
}

bool SameHalf(std::uint32_t lhs, std::uint32_t rhs, std::uint32_t steps) {
    return (HalfNan(lhs) && HalfNan(rhs)) || (!HalfNan(lhs) && !HalfNan(rhs) && Within(lhs, rhs, 0x8000u, steps));
}

bool Matches(const Result& result, std::uint32_t expected, std::uint32_t actual) {
    switch (result.kind) {
    case Kind::Word: return expected == actual;
    case Kind::Halves: return SameHalf(expected & 0xffffu, actual & 0xffffu, result.steps) && SameHalf(expected >> 16u, actual >> 16u, result.steps);
    case Kind::Float: return (SingleNan(expected) && SingleNan(actual)) || (!SingleNan(expected) && !SingleNan(actual) && Within(expected, actual, 0x80000000u, result.steps));
    case Kind::Close: return (SingleNan(expected) && SingleNan(actual)) || expected == actual || std::abs(std::bit_cast<float>(expected) - std::bit_cast<float>(actual)) <= 4.0e-6f * std::max(1.0f, std::abs(std::bit_cast<float>(expected)));
    }
    return false;
}

float HalfValue(std::uint32_t half) {
    const std::uint32_t exponent = (half >> 10u) & 0x1fu;
    const float magnitude = exponent == 0u ? std::ldexp(static_cast<float>(half & 0x3ffu), -24) : std::ldexp(static_cast<float>(0x400u | (half & 0x3ffu)), static_cast<int>(exponent) - 25);
    return (half & 0x8000u) != 0u ? -magnitude : magnitude;
}

bool NearProduct(const Result& result, std::uint32_t expected, std::uint32_t actual, std::uint32_t lhs, std::uint32_t rhs) {
    const auto largest = [&](std::uint32_t word) { return result.kind == Kind::Float && !std::string_view(result.name).starts_with("v_fma_mix") ? std::abs(std::bit_cast<float>(word)) : std::max(std::abs(HalfValue(word & 0xffffu)), std::abs(HalfValue(word >> 16u))); };
    const float product = largest(lhs) * largest(rhs);
    if (!std::isfinite(product)) return false;
    if (result.kind == Kind::Float) return std::abs(std::bit_cast<float>(expected) - std::bit_cast<float>(actual)) <= std::ldexp(product, -22);
    for (const std::uint32_t shift : {0u, 16u}) {
        if (SameHalf((expected >> shift) & 0xffffu, (actual >> shift) & 0xffffu, 1u)) continue;
        if (!(std::abs(HalfValue((expected >> shift) & 0xffffu) - HalfValue((actual >> shift) & 0xffffu)) <= std::ldexp(product, -9))) return false;
    }
    return true;
}

bool Skipped(const Result& result, std::span<const std::uint32_t> row, bool single) {
    if (result.skip == Skip::None) return false;
    for (const std::uint32_t word : row) {
        for (const std::uint32_t half : {word & 0xffffu, word >> 16u}) {
            if (single) break;
            if (HalfNan(half) || (result.skip == Skip::Infinite && (half & 0x7fffu) == 0x7c00u)) return true;
        }
        if (single && (SingleNan(word) || (result.skip == Skip::Infinite && (word & 0x7fffffffu) == 0x7f800000u))) return true;
    }
    return false;
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        auto target = device->Target();
        target.hostShaderMath = false;
        const auto supports = [&](spv::Capability capability) { return std::ranges::find(target.supportedCapabilities, static_cast<std::uint32_t>(capability)) != target.supportedCapabilities.end(); };
        const bool halves = supports(spv::CapabilityFloat16) && supports(spv::CapabilityRoundingModeRTE) && supports(spv::CapabilityDenormPreserve);
        const bool run = halves || std::getenv("APS5_TEST_NATIVE_FLOAT16") != nullptr;
        std::vector<std::uint32_t> capabilities(target.supportedCapabilities.begin(), target.supportedCapabilities.end());
        for (const auto capability : {spv::CapabilityFloat16, spv::CapabilityRoundingModeRTE, spv::CapabilityDenormPreserve}) {
            if (!supports(capability)) capabilities.push_back(capability);
        }
        std::vector<std::string_view> extensions(target.supportedExtensions.begin(), target.supportedExtensions.end());
        if (std::ranges::find(extensions, "SPV_KHR_float_controls") == extensions.end()) extensions.push_back("SPV_KHR_float_controls");
        target.supportedCapabilities = capabilities;
        target.supportedExtensions = extensions;
        target.float16DenormPreserve = true;
        auto hostTarget = target;
        hostTarget.hostShaderMath = true;

        std::uint64_t compared = 0u;
        for (const auto& program : Programs) {
            std::vector<std::uint32_t> userData(8, 0u);
            const auto input = BufferDescriptor(Input.data(), static_cast<std::uint32_t>(Input.size() * 4u));
            const auto output = BufferDescriptor(Output.data(), static_cast<std::uint32_t>(Output.size() * 4u));
            std::copy(input.begin(), input.end(), userData.begin());
            std::copy(output.begin(), output.end(), userData.begin() + 4);
            const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(program.code.data()), std::as_bytes(program.code)}}};
            const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0u, {false, false, false}, false, 1};
            const auto compile = [&](const ShaderRecompiler::SpirvTarget& shaderTarget) {
                ShaderRecompiler::RecompileRequest request{
                    {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(program.code.data()), program.code, 0, {}},
                    {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
                    shaderTarget,
                    {0, 0, 0, 128}
                };
                request.useCache = false;
                request.context.floatMode = ShaderRecompiler::ShaderFloatMode{0xc0u, true, false, false};
                return ShaderRecompiler::Recompile(request);
            };
            const auto exact = compile(target);
            const auto host = compile(hostTarget);
            Require(host.spirv.size() < exact.spirv.size(), std::string("host shader math: ") + program.name + " takes " + std::to_string(host.spirv.size()) + " words, the exact translation " + std::to_string(exact.spirv.size()));
            if (!run) continue;
            const auto dispatch = [&](const auto& result) {
                Output.fill(0xdeadbeefu);
                device->Dispatch(result, 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(program.code.data()));
                device->WaitIdle();
                return Output;
            };
            const bool single = &program.results == &SingleResults;
            for (std::uint32_t batch = 0; batch < Batches; ++batch) {
                for (std::size_t index = 0u; index < Input.size(); ++index) Input[index] = single || index % Inputs == 3u || (index % Inputs == 2u && &program.results == &CompareResults) ? Single() : Half() | (Half() << 16u);
                const auto expected = dispatch(exact);
                const auto actual = dispatch(host);
                for (std::uint32_t tid = 0; tid < Threads; ++tid) {
                    const std::span<const std::uint32_t> row(&Input[tid * Inputs], Inputs);
                    for (std::uint32_t index = 0; index < Results; ++index) {
                        const auto& result = program.results[index];
                        if (Skipped(result, row.first(3u), single)) continue;
                        ++compared;
                        Require(Matches(result, expected[tid * Results + index], actual[tid * Results + index]) || (result.product && NearProduct(result, expected[tid * Results + index], actual[tid * Results + index], row[0], row[1])), std::string("host shader math: ") + result.name + " with v4=" + Hex(row[0]) + " v5=" + Hex(row[1]) + " v6=" + Hex(row[2]) + " v7=" + Hex(row[3]) + " is " + Hex(actual[tid * Results + index]) + ", the exact translation gives " + Hex(expected[tid * Results + index]));
                    }
                }
            }
        }
        std::printf("host shader math tests passed (%llu results%s)\n", static_cast<unsigned long long>(compared), run ? "" : "; sizes only, the device has no native f16 with RTE rounding and kept denormals");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
