#include "Translation/TranslationContext.hpp"
#include "Recompiler.hpp"
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <utility>

namespace ShaderRecompiler {

namespace {

HostFloat16Operation hostOperation(IrOpcode opcode) {
    switch (opcode) {
        case IrOpcode::FPMul32: return HostFloat16Operation::Mul;
        case IrOpcode::FPFma32: return HostFloat16Operation::Fma;
        case IrOpcode::FPMin32: return HostFloat16Operation::Min;
        case IrOpcode::FPMax32: return HostFloat16Operation::Max;
        case IrOpcode::FPMinTri32: return HostFloat16Operation::MinTri;
        case IrOpcode::FPMaxTri32: return HostFloat16Operation::MaxTri;
        case IrOpcode::FPMedTri32: return HostFloat16Operation::MedTri;
        default: return HostFloat16Operation::Add;
    }
}

}

bool TranslationContext::constantOperand(const RdnaOperand& operand) {
    return operand.kind == RdnaOperandKind::LiteralConstant || operand.kind == RdnaOperandKind::IntegerInlineConstant || operand.kind == RdnaOperandKind::FloatInlineConstant;
}

IrU32 TranslationContext::packLanes(const IrU32& low, bool lowTakesHigh, const IrU32& high, bool highTakesHigh) {
    return IrU32(ir.Emit(IrOpcode::PackLanes16x2, IrType::U32, {&low.Value(), &high.Value(), &ir.Constant(PackLanesControl{lowTakesHigh, highTakesHigh}.Encode())}));
}

std::pair<IrU32, bool> TranslationContext::halfWord(const RdnaOperand& operand, bool high) {
    if ((operand.sdwaSel != 4u && operand.sdwaSel != 5u) || operand.sdwaSext) return {readF16SourceBits(operand), high};
    if (high) return {IrU32(ir.Constant(0u)), false};
    RdnaOperand whole = operand;
    whole.sdwaSel = 6u;
    return {readF16SourceBits(whole), operand.sdwaSel == 5u};
}

IrF32 TranslationContext::hostHalfAsF32(const RdnaOperand& operand, bool high, bool negate) {
    const auto [word, lane] = halfWord(operand, high);
    IrF32 value(ir.Emit(IrOpcode::HostHalfToF32, IrType::F32, {&word.Value(), &ir.Constant(lane ? 1u : 0u)}));
    if (operand.absolute) value = IrF32(ir.Emit(IrOpcode::FPAbs32, IrType::F32, {&value.Value()}));
    if (negate) value = IrF32(ir.Emit(IrOpcode::FPNeg32, IrType::F32, {&value.Value()}));
    return value;
}

bool TranslationContext::hostFloat16Applies(const RdnaInstruction& inst) const {
    return hostMath && nativeFloat16Mode() && !fp16Overflow() && (inst.destination.omod == 0u || !outputModifierApplies(6u));
}

bool TranslationContext::hostFloat16(const RdnaInstruction& inst, IrOpcode opcode, bool accumulator, bool packed, bool reverse) {
    HostFloat16Control control;
    control.operation = hostOperation(opcode);
    control.bothLanes = packed;
    control.saturate = inst.destination.clamp;
    std::array<RdnaOperand, 3> operands{};
    const std::uint32_t count = control.SourceCount();
    for (std::uint32_t index = 0u; index < count; ++index) operands[index] = accumulator && index == 2u ? accumulatorOperand(inst) : sourceAt(inst, reverse ? count - 1u - index : index);
    if (opcode == IrOpcode::FPSub32) operands[1].negate = !operands[1].negate;
    if (control.operation == HostFloat16Operation::MedTri) {
        for (std::uint32_t index = 0u; index < 2u; ++index) {
            if (constantOperand(operands[2]) && !constantOperand(operands[index])) {
                std::swap(operands[index], operands[2]);
                break;
            }
        }
    }
    std::array<IrValue*, 3> words{&ir.Constant(0u), &ir.Constant(0u), &ir.Constant(0u)};
    for (std::uint32_t index = 0u; index < count; ++index) {
        const RdnaOperand& operand = operands[index];
        const auto [word, low] = halfWord(operand, operand.opSel);
        words[index] = &word.Value();
        control.sources[index][0] = {low, operand.absolute, operand.negate};
        if (packed) control.sources[index][1] = {operand.opSelHi, operand.absolute, operand.negateHi};
    }
    const IrU32 result(ir.Emit(IrOpcode::HostFloat16x2, IrType::U32, {words[0], words[1], words[2], &ir.Constant(control.Encode())}));
    if (packed) writeRawU32(inst.destination, result);
    else write16Bits(inst.destination, result);
    return true;
}

bool TranslationContext::hostFloat16Unary(const RdnaInstruction& inst, IrOpcode opcode) {
    const RdnaOperand& operand = sourceAt(inst, 0u);
    const IrF32 argument = hostHalfAsF32(operand, operand.opSel, operand.negate);
    IrF32 result(ir.Emit(opcode, IrType::F32, {&argument.Value()}));
    if (opcode == IrOpcode::FPFract32) result = IrF32(ir.Emit(IrOpcode::FPMin32, IrType::F32, {&result.Value(), &ir.ConstantF32(std::bit_cast<float>(0x3f7fe000u))}));
    writeHostHalf(inst.destination, result);
    return true;
}

bool TranslationContext::hostFloat16Mix(const RdnaInstruction& inst, bool accumulator) {
    std::array<IrValue*, 3> args{};
    for (std::uint32_t index = 0u; index < args.size(); ++index) args[index] = &readMixF32(accumulator && index == 2u ? accumulatorOperand(inst) : sourceAt(inst, index)).Value();
    writeHostHalf(inst.destination, IrF32(ir.Emit(IrOpcode::FPFma32, IrType::F32, {args[0], args[1], args[2]})));
    return true;
}

void TranslationContext::writeHostHalf(const RdnaOperand& destination, IrF32 value) {
    if (destination.clamp) value = IrF32(ir.Emit(IrOpcode::FPSaturate32, IrType::F32, {&value.Value()}));
    write16Bits(destination, f16ResultBits(value, {}));
}

IrU1 TranslationContext::classMatch(IrU32 magnitude, IrU1 negative, const FloatClassLimits& limits, std::uint32_t mask) {
    constexpr std::array<std::uint32_t, 6> NegativeBits{5u, 4u, 3u, 2u, 0u, 1u};
    constexpr std::array<std::uint32_t, 6> PositiveBits{6u, 7u, 8u, 9u, 0u, 1u};
    const std::array<std::uint32_t, 7> starts{0u, 1u, limits.normal, limits.infinity, limits.infinity + 1u, limits.quietNan, 0u};
    const auto matches = [&](const std::array<std::uint32_t, 6>& bits) {
        IrU1 any(ir.ConstantBool(false));
        for (std::size_t first = 0u; first < bits.size();) {
            if (((mask >> bits[first]) & 1u) == 0u) {
                ++first;
                continue;
            }
            std::size_t last = first;
            while (last + 1u < bits.size() && ((mask >> bits[last + 1u]) & 1u) != 0u) ++last;
            const bool open = last + 1u == bits.size();
            IrValue* inside = nullptr;
            if (first == 0u && open) inside = &ir.ConstantBool(true);
            else if (first == 0u) inside = &ir.ULessThan(magnitude.Value(), ir.Constant(starts[last + 1u]));
            else if (open) inside = &ir.UGreaterThan(magnitude.Value(), ir.Constant(starts[first] - 1u));
            else if (starts[last + 1u] - starts[first] == 1u) inside = &ir.IEqual(magnitude.Value(), ir.Constant(starts[first]));
            else inside = &ir.ULessThan(ir.ISub(magnitude.Value(), ir.Constant(starts[first])), ir.Constant(starts[last + 1u] - starts[first]));
            any = IrU1(ir.LogicalOr(any.Value(), *inside));
            first = last + 1u;
        }
        return any;
    };
    bool symmetric = true;
    for (std::size_t index = 0u; index < NegativeBits.size(); ++index) symmetric = symmetric && ((mask >> NegativeBits[index]) & 1u) == ((mask >> PositiveBits[index]) & 1u);
    const IrU1 positive = matches(PositiveBits);
    if (symmetric) return positive;
    const IrU1 opposite = matches(NegativeBits);
    return IrU1(ir.LogicalOr(ir.LogicalAnd(negative.Value(), opposite.Value()), ir.LogicalAnd(ir.LogicalNot(negative.Value()), positive.Value())));
}

std::optional<std::uint32_t> TranslationContext::constantClassMask(const RdnaOperand& mask, const RdnaOperand& value, bool negate) {
    if (!constantOperand(mask) || mask.sdwaSel != 6u) return std::nullopt;
    const std::uint32_t classes = mask.value & 0x3ffu;
    if (!value.absolute) return classes;
    constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 4> Pairs{{{2u, 9u}, {3u, 8u}, {4u, 7u}, {5u, 6u}}};
    std::uint32_t result = classes & 3u;
    for (const auto& [negative, positive] : Pairs) {
        if (((classes >> (negate ? negative : positive)) & 1u) != 0u) result |= (1u << negative) | (1u << positive);
    }
    return result;
}

}
