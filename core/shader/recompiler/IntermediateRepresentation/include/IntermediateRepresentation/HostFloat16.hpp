#ifndef CORE_SHADER_RECOMPILIER_INTERMEDIATEREPRESENTATION_INCLUDE_INTERMEDIATEREPRESENTATION_HOSTFLOAT16_HPP
#define CORE_SHADER_RECOMPILIER_INTERMEDIATEREPRESENTATION_INCLUDE_INTERMEDIATEREPRESENTATION_HOSTFLOAT16_HPP

#include <array>
#include <cstdint>

namespace ShaderRecompiler {

enum class HostFloat16Operation : std::uint32_t {
    Add,
    Mul,
    Fma,
    Min,
    Max,
    MinTri,
    MaxTri,
    MedTri
};

struct HostFloat16Source {
    bool high = false;
    bool absolute = false;
    bool negate = false;
};

struct HostFloat16Control {
    static constexpr std::uint32_t OperationBits = 4u;
    static constexpr std::uint32_t BothLanesBit = 1u << OperationBits;
    static constexpr std::uint32_t SaturateBit = BothLanesBit << 1u;
    static constexpr std::uint32_t SourceShift = OperationBits + 2u;
    static constexpr std::uint32_t SourceBits = 3u;

    HostFloat16Operation operation = HostFloat16Operation::Add;
    bool bothLanes = false;
    bool saturate = false;
    std::array<std::array<HostFloat16Source, 2>, 3> sources{};

    [[nodiscard]] constexpr std::uint32_t SourceCount() const {
        switch (operation) {
            case HostFloat16Operation::Add:
            case HostFloat16Operation::Mul:
            case HostFloat16Operation::Min:
            case HostFloat16Operation::Max: return 2u;
            default: return 3u;
        }
    }

    [[nodiscard]] constexpr std::uint32_t Encode() const {
        std::uint32_t bits = static_cast<std::uint32_t>(operation) | (bothLanes ? BothLanesBit : 0u) | (saturate ? SaturateBit : 0u);
        std::uint32_t shift = SourceShift;
        for (const auto& source : sources) {
            for (const auto& lane : source) {
                bits |= ((lane.high ? 1u : 0u) | (lane.absolute ? 2u : 0u) | (lane.negate ? 4u : 0u)) << shift;
                shift += SourceBits;
            }
        }
        return bits;
    }

    [[nodiscard]] static constexpr HostFloat16Control Decode(std::uint32_t bits) {
        HostFloat16Control control;
        control.operation = static_cast<HostFloat16Operation>(bits & (BothLanesBit - 1u));
        control.bothLanes = (bits & BothLanesBit) != 0u;
        control.saturate = (bits & SaturateBit) != 0u;
        std::uint32_t shift = SourceShift;
        for (auto& source : control.sources) {
            for (auto& lane : source) {
                const std::uint32_t field = bits >> shift;
                lane = {(field & 1u) != 0u, (field & 2u) != 0u, (field & 4u) != 0u};
                shift += SourceBits;
            }
        }
        return control;
    }
};

struct PackLanesControl {
    bool lowTakesHigh = false;
    bool highTakesHigh = false;

    [[nodiscard]] constexpr std::uint32_t Encode() const { return (lowTakesHigh ? 1u : 0u) | (highTakesHigh ? 2u : 0u); }
    [[nodiscard]] static constexpr PackLanesControl Decode(std::uint32_t bits) { return {(bits & 1u) != 0u, (bits & 2u) != 0u}; }
};

}

#endif
