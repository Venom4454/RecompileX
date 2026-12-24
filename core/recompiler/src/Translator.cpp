#include "Translator.hpp"
#include "TranslationPartition.hpp"
#include "CheckedSize.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <fstream>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rx {
namespace {

struct Decoded {
    std::uint64_t address = 0;
    ZydisDecodedInstruction instruction{};
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};

    std::uint64_t Next() const { return address + instruction.length; }
    const ZydisDecodedOperand& Op(unsigned index) const { return operands[index]; }
    unsigned Visible() const { return instruction.operand_count_visible; }
};

std::string Literal(std::uint64_t value) {
    return std::format("0x{:x}ull", value);
}

std::string Unsigned(unsigned bits) {
    switch (bits) {
    case 8: return "std::uint8_t";
    case 16: return "std::uint16_t";
    case 32: return "std::uint32_t";
    case 64: return "std::uint64_t";
    default: throw std::logic_error(std::format("no integer type of {} bits", bits));
    }
}

std::string Signed(unsigned bits) {
    switch (bits) {
    case 8: return "std::int8_t";
    case 16: return "std::int16_t";
    case 32: return "std::int32_t";
    case 64: return "std::int64_t";
    default: throw std::logic_error(std::format("no integer type of {} bits", bits));
    }
}

std::uint64_t Mask(unsigned bits) {
    return bits >= 64 ? ~0ull : (1ull << bits) - 1;
}

int GprIndex(ZydisRegister reg) {
    const ZydisRegister enclosing = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, reg);
    if (enclosing >= ZYDIS_REGISTER_RAX && enclosing <= ZYDIS_REGISTER_R15) return enclosing - ZYDIS_REGISTER_RAX;
    return -1;
}

bool IsHighByte(ZydisRegister reg) {
    return reg == ZYDIS_REGISTER_AH || reg == ZYDIS_REGISTER_CH || reg == ZYDIS_REGISTER_DH || reg == ZYDIS_REGISTER_BH;
}

int VectorIndex(ZydisRegister reg) {
    if (reg >= ZYDIS_REGISTER_XMM0 && reg <= ZYDIS_REGISTER_XMM15) return reg - ZYDIS_REGISTER_XMM0;
    if (reg >= ZYDIS_REGISTER_YMM0 && reg <= ZYDIS_REGISTER_YMM15) return reg - ZYDIS_REGISTER_YMM0;
    return -1;
}

bool IsGpr(const ZydisDecodedOperand& operand) {
    return operand.type == ZYDIS_OPERAND_TYPE_REGISTER && GprIndex(operand.reg.value) >= 0;
}

bool IsVector(const ZydisDecodedOperand& operand) {
    return operand.type == ZYDIS_OPERAND_TYPE_REGISTER && VectorIndex(operand.reg.value) >= 0;
}

bool IsMemory(const ZydisDecodedOperand& operand) {
    return operand.type == ZYDIS_OPERAND_TYPE_MEMORY && operand.mem.type != ZYDIS_MEMOP_TYPE_AGEN;
}

std::string Condition(ZydisMnemonic mnemonic) {
    switch (mnemonic) {
    case ZYDIS_MNEMONIC_JO: case ZYDIS_MNEMONIC_SETO: case ZYDIS_MNEMONIC_CMOVO: return "flags.of";
    case ZYDIS_MNEMONIC_JNO: case ZYDIS_MNEMONIC_SETNO: case ZYDIS_MNEMONIC_CMOVNO: return "!flags.of";
    case ZYDIS_MNEMONIC_JB: case ZYDIS_MNEMONIC_SETB: case ZYDIS_MNEMONIC_CMOVB: return "flags.cf";
    case ZYDIS_MNEMONIC_JNB: case ZYDIS_MNEMONIC_SETNB: case ZYDIS_MNEMONIC_CMOVNB: return "!flags.cf";
    case ZYDIS_MNEMONIC_JZ: case ZYDIS_MNEMONIC_SETZ: case ZYDIS_MNEMONIC_CMOVZ: return "flags.zf";
    case ZYDIS_MNEMONIC_JNZ: case ZYDIS_MNEMONIC_SETNZ: case ZYDIS_MNEMONIC_CMOVNZ: return "!flags.zf";
    case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_SETBE: case ZYDIS_MNEMONIC_CMOVBE: return "(flags.cf || flags.zf)";
    case ZYDIS_MNEMONIC_JNBE: case ZYDIS_MNEMONIC_SETNBE: case ZYDIS_MNEMONIC_CMOVNBE: return "!(flags.cf || flags.zf)";
    case ZYDIS_MNEMONIC_JS: case ZYDIS_MNEMONIC_SETS: case ZYDIS_MNEMONIC_CMOVS: return "flags.sf";
    case ZYDIS_MNEMONIC_JNS: case ZYDIS_MNEMONIC_SETNS: case ZYDIS_MNEMONIC_CMOVNS: return "!flags.sf";
    case ZYDIS_MNEMONIC_JP: case ZYDIS_MNEMONIC_SETP: case ZYDIS_MNEMONIC_CMOVP: return "flags.pf";
    case ZYDIS_MNEMONIC_JNP: case ZYDIS_MNEMONIC_SETNP: case ZYDIS_MNEMONIC_CMOVNP: return "!flags.pf";
    case ZYDIS_MNEMONIC_JL: case ZYDIS_MNEMONIC_SETL: case ZYDIS_MNEMONIC_CMOVL: return "(flags.sf != flags.of)";
    case ZYDIS_MNEMONIC_JNL: case ZYDIS_MNEMONIC_SETNL: case ZYDIS_MNEMONIC_CMOVNL: return "(flags.sf == flags.of)";
    case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_SETLE: case ZYDIS_MNEMONIC_CMOVLE: return "(flags.zf || flags.sf != flags.of)";
    case ZYDIS_MNEMONIC_JNLE: case ZYDIS_MNEMONIC_SETNLE: case ZYDIS_MNEMONIC_CMOVNLE: return "(!flags.zf && flags.sf == flags.of)";
    case ZYDIS_MNEMONIC_JRCXZ: return "(r1 == 0)";
    case ZYDIS_MNEMONIC_JECXZ: return "(static_cast<std::uint32_t>(r1) == 0)";
    default: return {};
    }
}

bool IsConditionalJump(ZydisMnemonic mnemonic) {
    switch (mnemonic) {
    case ZYDIS_MNEMONIC_JO: case ZYDIS_MNEMONIC_JNO: case ZYDIS_MNEMONIC_JB: case ZYDIS_MNEMONIC_JNB:
    case ZYDIS_MNEMONIC_JZ: case ZYDIS_MNEMONIC_JNZ: case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_JNBE:
    case ZYDIS_MNEMONIC_JS: case ZYDIS_MNEMONIC_JNS: case ZYDIS_MNEMONIC_JP: case ZYDIS_MNEMONIC_JNP:
    case ZYDIS_MNEMONIC_JL: case ZYDIS_MNEMONIC_JNL: case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_JNLE:
    case ZYDIS_MNEMONIC_JRCXZ: case ZYDIS_MNEMONIC_JECXZ:
        return true;
    default:
        return false;
    }
}

std::string FunctionName(std::uint64_t address) {
    return std::format("F_{:x}", address);
}

std::string LabelName(std::uint64_t address) {
    return std::format("L_{:x}", address);
}

class FunctionEmitter {
public:
    FunctionEmitter(const ElfImage& image, const std::vector<std::uint64_t>& starts, const ImageSymbol& function, TranslationReport& report,
                    const JumpImports& jumps, std::ostream& output, const TranslationTarget& target = {}, const TranslationProgress* progress = nullptr)
        : image_(image), starts_(starts), function_(function), report_(report), jumps_(jumps), out_(output), target_(target), progress_(progress) {}

    std::size_t Labels() const {
        return indirectJump_ ? instructionCount_ : labels_.size();
    }

    void Emit(const char* linkage = "static ", bool localDeclarations = false) {
        localDeclarations_ = localDeclarations;
        Decode();
        Analyze();
        out_ << linkage << "void " << FunctionName(function_.address) << "(rx::GuestContext* ctx) {\n";
        for (int index = 0; index < 16; ++index) {
            if (usedGpr_ & (1u << index)) out_ << std::format("    std::uint64_t r{0} = ctx->gpr[{0}];\n", index);
            if (usedVector_ & (1u << index)) out_ << std::format("    rx::V128 v{0} = rx::ContextVector(ctx, {0});\n", index);
            if (usedUpper_ & (1u << index)) out_ << std::format("    rx::V128 h{0} = rx::ContextUpper(ctx, {0});\n", index);
        }
        out_ << "    rx::Flags flags;\n";
        out_ << "    static_cast<void>(flags);\n";
        const bool indirect = indirectJump_;
        if (indirect) out_ << "    std::uint64_t rx_jump_target = 0;\n    std::uint64_t rx_jump_source = 0;\n";
        const auto bytes = image_.Bytes(function_.address, function_.size);
        ZydisDecoder decoder;
        ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        std::uint64_t offset = 0;
        std::size_t labelIndex = 0;
        std::optional<Decoded> last;
        for (std::size_t index = 0; index < instructionCount_; ++index) {
            Decoded decoded;
            decoded.address = function_.address + offset;
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, bytes.data() + offset, bytes.size() - static_cast<std::size_t>(offset),
                                                   &decoded.instruction, decoded.operands)))
                throw std::runtime_error(std::format("function {:#x} decoded inconsistently during emission", function_.address));
            if (indirect || (labelIndex < labels_.size() && labels_[labelIndex] == decoded.address)) {
                out_ << LabelName(decoded.address) << ":;\n";
                if (!indirect) ++labelIndex;
            }
            EmitInstruction(decoded);
            offset += decoded.instruction.length;
            last = decoded;
            if (progress_ && *progress_ && (index + 1) % 16384 == 0)
                (*progress_)(std::format("emitted function {:#x}: {} instructions", function_.address, index + 1));
        }
        if ((undecodable_ == 0 && offset != bytes.size()) || (undecodable_ != 0 && function_.address + offset != undecodable_))
            throw std::runtime_error(std::format("function {:#x} decoded inconsistently at the end of emission", function_.address));
        if (!indirect && labelIndex != labels_.size())
            throw std::runtime_error(std::format("function {:#x} branch target did not match a decoded instruction boundary", function_.address));
        const std::uint64_t end = last ? last->Next() : function_.address;
        if (undecodable_ != 0) {
            ++report_.unsupported["(undecodable bytes)"];
            ++report_.unsupportedInstructions;
            Line(std::format("{}rx::Unimplemented(ctx, rx_module_base + {}, \"undecodable bytes\");", SyncOut(), Literal(undecodable_)));
        } else if (!last || !IsTerminator(*last)) {
            EmitTransfer(end, end);
        }
        if (indirect) {
            out_ << "rx_indirect:;\n";
            Line("switch (rx_jump_target - rx_module_base) {");
            std::uint64_t dispatchOffset = 0;
            while (dispatchOffset < bytes.size()) {
                Decoded dispatch;
                dispatch.address = function_.address + dispatchOffset;
                if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, bytes.data() + dispatchOffset,
                                                       bytes.size() - static_cast<std::size_t>(dispatchOffset),
                                                       &dispatch.instruction, dispatch.operands))) break;
                Line(std::format("case {}: goto {};", Literal(dispatch.address), LabelName(dispatch.address)));
                dispatchOffset += dispatch.instruction.length;
            }
            Line(std::format("default: {}rx::Dispatch(ctx, rx_jump_source, rx_jump_target); return;", SyncOut()));
            Line("}");
        }
        out_ << "}\n\n";
    }

private:
    void Decode() {
        ZydisDecoder decoder;
        ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        if (function_.size > UINT64_MAX - function_.address) throw std::runtime_error("function address range overflows");
        const auto bytes = image_.Bytes(function_.address, function_.size);
        if (function_.size > std::numeric_limits<std::size_t>::max() || bytes.size() != static_cast<std::size_t>(function_.size))
            throw std::runtime_error(std::format("function {:#x} is not fully backed by file data in its ELF load segment", function_.address));
        std::uint64_t offset = 0;
        instructionCount_ = 0;
        while (offset < bytes.size()) {
            Decoded decoded;
            decoded.address = function_.address + offset;
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, bytes.data() + offset, bytes.size() - offset, &decoded.instruction, decoded.operands))) {
                undecodable_ = decoded.address;
                break;
            }
            offset += decoded.instruction.length;
            ++instructionCount_;
            if (progress_ && *progress_ && instructionCount_ % 16384 == 0)
                (*progress_)(std::format("decoded function {:#x}: {} instructions", function_.address, instructionCount_));
        }
        report_.instructions += instructionCount_;
    }

    void Note(ZydisRegister reg, bool written, bool vex) {
        if (const int index = GprIndex(reg); index >= 0) {
            usedGpr_ |= 1u << index;
            if (written) writtenGpr_ |= 1u << index;
        }
        if (const int index = VectorIndex(reg); index >= 0) {
            usedVector_ |= 1u << index;
            if (written) writtenVector_ |= 1u << index;
            if (vex) {
                usedUpper_ |= 1u << index;
                if (written) writtenUpper_ |= 1u << index;
            }
        }
    }

    void Analyze() {
        usedGpr_ = writtenGpr_ = 1u << 4;
        labels_.clear();
        indirectJump_ = false;
        const auto bytes = image_.Bytes(function_.address, function_.size);
        ZydisDecoder decoder;
        ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        std::uint64_t offset = 0;
        for (std::size_t instructionIndex = 0; instructionIndex < instructionCount_; ++instructionIndex) {
            Decoded decoded;
            decoded.address = function_.address + offset;
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, bytes.data() + offset, bytes.size() - static_cast<std::size_t>(offset),
                                                   &decoded.instruction, decoded.operands)))
                throw std::runtime_error(std::format("function {:#x} decoded inconsistently during analysis", function_.address));
            offset += decoded.instruction.length;
            const bool vex = decoded.instruction.encoding == ZYDIS_INSTRUCTION_ENCODING_VEX;
            for (unsigned index = 0; index < decoded.instruction.operand_count; ++index) {
                const auto& operand = decoded.Op(index);
                if (operand.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                    Note(operand.reg.value, (operand.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0, vex);
                } else if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY) {
                    Note(operand.mem.base, false, false);
                    Note(operand.mem.index, false, false);
                }
            }
            const auto mnemonic = decoded.instruction.mnemonic;
            if (StringWidth(decoded) != 0) {
                for (const int index : {0, 1, 6, 7}) usedGpr_ |= 1u << index;
                for (const int index : {0, 1, 6, 7}) writtenGpr_ |= 1u << index;
            }
            if (mnemonic == ZYDIS_MNEMONIC_VZEROUPPER || mnemonic == ZYDIS_MNEMONIC_VZEROALL) {
                usedUpper_ = writtenUpper_ = 0xFFFF;
                if (mnemonic == ZYDIS_MNEMONIC_VZEROALL) usedVector_ = writtenVector_ = 0xFFFF;
            }
            if ((IsConditionalJump(mnemonic) || mnemonic == ZYDIS_MNEMONIC_JMP) && decoded.Op(0).type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                std::uint64_t target = 0;
                ZydisCalcAbsoluteAddress(&decoded.instruction, &decoded.Op(0), decoded.address, &target);
                const auto end = function_.address + function_.size;
                if (target >= function_.address && target < end) labels_.push_back(target);
            }
            if (mnemonic == ZYDIS_MNEMONIC_JMP && decoded.Op(0).type != ZYDIS_OPERAND_TYPE_IMMEDIATE) indirectJump_ = true;
            if (progress_ && *progress_ && (instructionIndex + 1) % 16384 == 0)
                (*progress_)(std::format("analyzed function {:#x}: {} instructions", function_.address, instructionIndex + 1));
        }
        std::sort(labels_.begin(), labels_.end());
        labels_.erase(std::unique(labels_.begin(), labels_.end()), labels_.end());
        std::size_t labelIndex = 0;
        auto labelOutput = labels_.begin();
        offset = 0;
        while (offset < bytes.size() && labelIndex < labels_.size()) {
            Decoded decoded;
            decoded.address = function_.address + offset;
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, bytes.data() + offset, bytes.size() - static_cast<std::size_t>(offset),
                                                   &decoded.instruction, decoded.operands))) break;
            while (labelIndex < labels_.size() && labels_[labelIndex] < decoded.address) ++labelIndex;
            if (labelIndex < labels_.size() && labels_[labelIndex] == decoded.address) {
                *labelOutput++ = labels_[labelIndex];
                ++labelIndex;
            }
            offset += decoded.instruction.length;
        }
        labels_.erase(labelOutput, labels_.end());
        if (undecodable_) usedGpr_ = writtenGpr_ = 0xFFFF;
    }

    static bool IsTerminator(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        return mnemonic == ZYDIS_MNEMONIC_RET || mnemonic == ZYDIS_MNEMONIC_JMP || mnemonic == ZYDIS_MNEMONIC_UD2 ||
            mnemonic == ZYDIS_MNEMONIC_HLT || mnemonic == ZYDIS_MNEMONIC_INT3;
    }

    std::string SyncOut() const {
        std::string text;
        for (int index = 0; index < 16; ++index) {
            if (writtenGpr_ & (1u << index)) text += std::format("ctx->gpr[{0}] = r{0}; ", index);
            if (writtenVector_ & (1u << index)) text += std::format("rx::SetContextVector(ctx, {0}, v{0}); ", index);
            if (writtenUpper_ & (1u << index)) text += std::format("rx::SetContextUpper(ctx, {0}, h{0}); ", index);
        }
        return text;
    }

    std::string SyncIn() const {
        std::string text;
        for (int index = 0; index < 16; ++index) {
            if ((usedGpr_ & CallerSavedGpr & (1u << index)) != 0) text += std::format("r{0} = ctx->gpr[{0}]; ", index);
            if ((usedVector_ & ReturnVectors & (1u << index)) != 0) text += std::format("v{0} = rx::ContextVector(ctx, {0}); ", index);
            if ((usedUpper_ & ReturnVectors & (1u << index)) != 0) text += std::format("h{0} = rx::ContextUpper(ctx, {0}); ", index);
        }
        return text;
    }

    static constexpr std::uint32_t CallerSavedGpr = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) |
        (1u << 10) | (1u << 11);
    static constexpr std::uint32_t ReturnVectors = (1u << 0) | (1u << 1);

    std::string Address(const Decoded& decoded) const {
        return "rx_module_base + " + Literal(decoded.address);
    }

    void Line(const std::string& text) {
        out_ << "    " << text << "\n";
    }

    void Unsupported(const Decoded& decoded, std::string_view reason = {}) {
        char text[96];
        ZydisFormatter formatter;
        ZydisFormatterInit(&formatter, ZYDIS_FORMATTER_STYLE_INTEL);
        ZydisFormatterFormatInstruction(&formatter, &decoded.instruction, decoded.operands, decoded.instruction.operand_count_visible,
            text, sizeof(text), decoded.address, nullptr);
        std::string key = ZydisMnemonicGetString(decoded.instruction.mnemonic);
        if (!reason.empty()) key += std::string(" (") + std::string(reason) + ")";
        ++report_.unsupported[key];
        ++report_.unsupportedInstructions;
        std::string escaped;
        for (const char character : std::string_view(text)) {
            if (character == '"' || character == '\\') escaped += '\\';
            escaped += character;
        }
        Line(std::format("{}rx::Unimplemented(ctx, {}, \"{}\");", SyncOut(), Address(decoded), escaped));
    }

    std::string ReadGpr(ZydisRegister reg) const {
        const int index = GprIndex(reg);
        const unsigned bits = ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64, reg);
        if (IsHighByte(reg)) return std::format("static_cast<std::uint8_t>(r{} >> 8)", index);
        if (bits == 64) return std::format("r{}", index);
        return std::format("static_cast<{}>(r{})", Unsigned(bits), index);
    }

    std::string WriteGpr(ZydisRegister reg, const std::string& value) const {
        const int index = GprIndex(reg);
        const unsigned bits = ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64, reg);
        if (IsHighByte(reg)) {
            return std::format("r{0} = (r{0} & ~0xFF00ull) | (static_cast<std::uint64_t>(static_cast<std::uint8_t>({1})) << 8);", index, value);
        }
        switch (bits) {
        case 64: return std::format("r{} = static_cast<std::uint64_t>({});", index, value);
        case 32: return std::format("r{} = static_cast<std::uint32_t>({});", index, value);
        case 16: return std::format("r{0} = (r{0} & ~0xFFFFull) | static_cast<std::uint16_t>({1});", index, value);
        case 8: return std::format("r{0} = (r{0} & ~0xFFull) | static_cast<std::uint8_t>({1});", index, value);
        default: throw std::logic_error("unexpected register width");
        }
    }

    std::string EffectiveAddress(const Decoded& decoded, const ZydisDecodedOperand& operand) const {
        const auto& memory = operand.mem;
        std::string address;
        if (memory.base == ZYDIS_REGISTER_RIP) {
            address = "rx_module_base + " + Literal(decoded.Next());
        } else if (memory.base != ZYDIS_REGISTER_NONE) {
            address = std::format("static_cast<std::uint64_t>({})", ReadGpr(memory.base));
        }
        if (memory.index != ZYDIS_REGISTER_NONE) {
            const std::string index = std::format("static_cast<std::uint64_t>({})", ReadGpr(memory.index));
            const std::string scaled = memory.scale > 1 ? std::format("{} * {}", index, memory.scale) : index;
            address = address.empty() ? scaled : address + " + " + scaled;
        }
        if (memory.disp.has_displacement && memory.disp.value != 0) {
            const std::string displacement = Literal(static_cast<std::uint64_t>(memory.disp.value));
            address = address.empty() ? displacement : address + " + " + displacement;
        }
        if (address.empty()) address = "0ull";
        if (decoded.instruction.address_width == 32) address = std::format("static_cast<std::uint32_t>({})", address);
        if (memory.segment == ZYDIS_REGISTER_FS) address = std::format("ctx->fsBase + ({})", address);
        if (memory.segment == ZYDIS_REGISTER_GS) address = std::format("ctx->gsBase + ({})", address);
        return address;
    }

    std::string Immediate(const ZydisDecodedOperand& operand, unsigned bits) const {
        const std::uint64_t value = operand.imm.is_signed ? static_cast<std::uint64_t>(operand.imm.value.s) : operand.imm.value.u;
        return std::format("static_cast<{}>({})", Unsigned(bits), Literal(value & Mask(bits)));
    }

    bool LoadsApplicationAreaEnd(const Decoded& decoded) const {
        const auto& source = decoded.Op(1);
        return target_.applicationAreaEnd != ConsoleApplicationAreaEnd && decoded.instruction.operand_width == 64 && IsGpr(decoded.Op(0)) &&
            source.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && source.imm.value.u == ConsoleApplicationAreaEnd;
    }

    static bool IsStack(const ZydisDecodedOperand& operand) {
        return operand.mem.base == ZYDIS_REGISTER_RSP && operand.mem.segment != ZYDIS_REGISTER_FS && operand.mem.segment != ZYDIS_REGISTER_GS;
    }

    std::string Read(const ZydisDecodedOperand& operand, unsigned bits) const {
        switch (operand.type) {
        case ZYDIS_OPERAND_TYPE_REGISTER:
            return std::format("static_cast<{}>({})", Unsigned(bits), ReadGpr(operand.reg.value));
        case ZYDIS_OPERAND_TYPE_MEMORY:
            return std::format("rx::{}<{}>(ea)", IsStack(operand) ? "Load" : "LoadShared", Unsigned(bits));
        case ZYDIS_OPERAND_TYPE_IMMEDIATE:
            return Immediate(operand, bits);
        default:
            throw std::logic_error("unreadable operand");
        }
    }

    std::string Write(const ZydisDecodedOperand& operand, unsigned bits, const std::string& value) const {
        switch (operand.type) {
        case ZYDIS_OPERAND_TYPE_REGISTER:
            return WriteGpr(operand.reg.value, value);
        case ZYDIS_OPERAND_TYPE_MEMORY:
            return std::format("rx::{}<{}>(ea, static_cast<{}>({}));", IsStack(operand) ? "Store" : "StoreShared", Unsigned(bits), Unsigned(bits), value);
        default:
            throw std::logic_error("unwritable operand");
        }
    }

    bool SupportedOperands(const Decoded& decoded) const {
        for (unsigned index = 0; index < decoded.Visible(); ++index) {
            const auto& operand = decoded.Op(index);
            if (operand.type == ZYDIS_OPERAND_TYPE_REGISTER && !IsGpr(operand) && !IsVector(operand)) return false;
            if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY && operand.mem.index != ZYDIS_REGISTER_NONE && GprIndex(operand.mem.index) < 0) return false;
            if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY && operand.mem.segment != ZYDIS_REGISTER_DS && operand.mem.segment != ZYDIS_REGISTER_SS &&
                operand.mem.segment != ZYDIS_REGISTER_ES && operand.mem.segment != ZYDIS_REGISTER_CS && operand.mem.segment != ZYDIS_REGISTER_FS &&
                operand.mem.segment != ZYDIS_REGISTER_GS && operand.mem.segment != ZYDIS_REGISTER_NONE) {
                return false;
            }
        }
        return true;
    }

    std::optional<std::uint64_t> PltSlot(std::uint64_t target) const {
        if (!image_.IsExecutable(target)) return std::nullopt;
        const auto bytes = image_.Bytes(target, 32);
        ZydisDecoder decoder;
        ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        Decoded decoded;
        std::uint64_t offset = 0;
        for (int step = 0; step < 2; ++step) {
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, bytes.data() + offset, bytes.size() - offset, &decoded.instruction, decoded.operands))) return std::nullopt;
            decoded.address = target + offset;
            if (decoded.instruction.mnemonic == ZYDIS_MNEMONIC_ENDBR64 && step == 0) {
                offset += decoded.instruction.length;
                continue;
            }
            const auto& operand = decoded.Op(0);
            if (decoded.instruction.mnemonic != ZYDIS_MNEMONIC_JMP || operand.type != ZYDIS_OPERAND_TYPE_MEMORY || operand.mem.base != ZYDIS_REGISTER_RIP ||
                operand.mem.index != ZYDIS_REGISTER_NONE) {
                return std::nullopt;
            }
            return decoded.Next() + static_cast<std::uint64_t>(operand.mem.disp.value);
        }
        return std::nullopt;
    }

    std::optional<JumpImport> JumpImportAt(std::uint64_t slot) const {
        const auto found = jumps_.find(slot);
        if (found == jumps_.end()) return std::nullopt;
        return found->second;
    }

    std::optional<JumpImport> JumpImportOf(std::uint64_t target) const {
        if (const auto slot = PltSlot(target)) return JumpImportAt(*slot);
        return std::nullopt;
    }

    std::string ReloadAll() const {
        std::string text;
        for (int index = 0; index < 16; ++index) {
            if (usedGpr_ & (1u << index)) text += std::format("r{0} = ctx->gpr[{0}]; ", index);
            if (usedVector_ & (1u << index)) text += std::format("v{0} = rx::ContextVector(ctx, {0}); ", index);
            if (usedUpper_ & (1u << index)) text += std::format("h{0} = rx::ContextUpper(ctx, {0}); ", index);
        }
        return text;
    }

    void EmitJumpImport(JumpImport kind, const std::string& returnAddress) {
        if (kind == JumpImport::LongJump) {
            Line(std::format("{}rx::GuestLongJump(ctx, ctx->gpr[rx::Rdi], static_cast<std::int32_t>(ctx->gpr[rx::Rsi]));", SyncOut()));
            return;
        }
        Line("{");
        Line(std::format("{}const std::uint64_t rx_jump_buffer = ctx->gpr[rx::Rdi];", SyncOut()));
        Line(std::format("rx::GuestSetJump(ctx, rx_jump_buffer, {});", returnAddress));
        Line(std::format("if (rx_host_setjmp(rx::JumpAnchorFor(ctx, rx_jump_buffer)) != 0) {{ {}}} else {{ ctx->gpr[rx::Rax] = 0; {}}}", ReloadAll(), SyncIn()));
        Line("}");
    }

    std::string TargetOf(std::uint64_t target) const {
        if (const auto slot = PltSlot(target)) return std::format("rx::Load<std::uint64_t>(rx_module_base + {})", Literal(*slot));
        return "rx_module_base + " + Literal(target);
    }

    bool localDeclarations_ = false;

    void DeclareTarget(std::uint64_t target) {
        if (localDeclarations_) Line(std::format("[[gnu::visibility(\"hidden\")]] void {}(rx::GuestContext*);", FunctionName(target)));
    }

    void EmitTransfer(std::uint64_t source, std::uint64_t target) {
        if (std::binary_search(labels_.begin(), labels_.end(), target)) {
            Line("goto " + LabelName(target) + ";");
        } else if (std::binary_search(starts_.begin(), starts_.end(), target)) {
            DeclareTarget(target);
            Line(std::format("{}{}(ctx); return;", SyncOut(), FunctionName(target)));
        } else if (JumpImportOf(target) == JumpImport::LongJump) {
            EmitJumpImport(JumpImport::LongJump, {});
        } else if (PltSlot(target)) {
            Line(std::format("{}rx::Dispatch(ctx, rx_module_base + {}, {}); return;", SyncOut(), Literal(source), TargetOf(target)));
        } else {
            Line(std::format("{}rx::Dispatch(ctx, rx_module_base + {}, rx_module_base + {}); return;", SyncOut(), Literal(source), Literal(target)));
        }
    }

    void EmitCall(const Decoded& decoded) {
        const auto& operand = decoded.Op(0);
        const std::string returnAddress = "rx_module_base + " + Literal(decoded.Next());
        if (operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            std::uint64_t target = 0;
            ZydisCalcAbsoluteAddress(&decoded.instruction, &operand, decoded.address, &target);
            if (const auto jump = JumpImportOf(target)) {
                EmitJumpImport(*jump, returnAddress);
                return;
            }
            Line(std::format("r4 -= 8; rx::Store<std::uint64_t>(r4, {});", returnAddress));
            if (std::binary_search(starts_.begin(), starts_.end(), target)) {
                DeclareTarget(target);
                Line(std::format("{}{}(ctx); {}", SyncOut(), FunctionName(target), SyncIn()));
            } else {
                Line(std::format("{}rx::Dispatch(ctx, {}, {}); {}", SyncOut(), Address(decoded), TargetOf(target), SyncIn()));
            }
            return;
        }
        if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY && operand.mem.base == ZYDIS_REGISTER_RIP && operand.mem.index == ZYDIS_REGISTER_NONE) {
            if (const auto jump = JumpImportAt(decoded.Next() + static_cast<std::uint64_t>(operand.mem.disp.value))) {
                EmitJumpImport(*jump, returnAddress);
                return;
            }
        }
        Line(std::format("const std::uint64_t target = {};", Read(operand, 64)));
        Line(std::format("r4 -= 8; rx::Store<std::uint64_t>(r4, {});", returnAddress));
        Line(std::format("{}rx::Dispatch(ctx, {}, target); {}", SyncOut(), Address(decoded), SyncIn()));
    }

    void EmitJump(const Decoded& decoded) {
        const auto& operand = decoded.Op(0);
        if (operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            std::uint64_t target = 0;
            ZydisCalcAbsoluteAddress(&decoded.instruction, &operand, decoded.address, &target);
            EmitTransfer(decoded.address, target);
            return;
        }
        if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY && operand.mem.base == ZYDIS_REGISTER_RIP && operand.mem.index == ZYDIS_REGISTER_NONE &&
            JumpImportAt(decoded.Next() + static_cast<std::uint64_t>(operand.mem.disp.value)) == JumpImport::LongJump) {
            EmitJumpImport(JumpImport::LongJump, {});
            return;
        }
        Line(std::format("rx_jump_target = {};", Read(operand, 64)));
        Line(std::format("rx_jump_source = {};", Address(decoded)));
        Line("goto rx_indirect;");
    }

    void EmitVectorMove(const Decoded& decoded) {
        const auto& destination = decoded.Op(0);
        const auto& source = decoded.Op(1);
        if (IsVector(destination) && IsVector(source)) {
            Line(std::format("v{} = v{};", VectorIndex(destination.reg.value), VectorIndex(source.reg.value)));
        } else if (IsVector(destination) && IsMemory(source)) {
            Line(std::format("v{} = rx::LoadVector(ea);", VectorIndex(destination.reg.value)));
        } else if (IsMemory(destination) && IsVector(source)) {
            Line(std::format("rx::StoreVector(ea, v{});", VectorIndex(source.reg.value)));
        } else {
            Unsupported(decoded, "operands");
        }
    }

    void EmitScalarMove(const Decoded& decoded) {
        const auto& destination = decoded.Op(0);
        const auto& source = decoded.Op(1);
        const unsigned bits = decoded.instruction.mnemonic == ZYDIS_MNEMONIC_MOVD ? 32 : 64;
        if (IsVector(destination) && IsVector(source)) {
            Line(std::format("v{} = rx::V128{{v{}.lo, 0}};", VectorIndex(destination.reg.value), VectorIndex(source.reg.value)));
        } else if (IsVector(destination)) {
            Line(std::format("v{} = rx::V128{{static_cast<std::uint64_t>({}), 0}};", VectorIndex(destination.reg.value), Read(source, bits)));
        } else if (IsVector(source)) {
            Line(Write(destination, bits, std::format("static_cast<{}>(v{}.lo)", Unsigned(bits), VectorIndex(source.reg.value))));
        } else {
            Unsupported(decoded, "operands");
        }
    }

    void EmitVectorLogic(const Decoded& decoded, std::string_view operation, bool invertDestination) {
        const auto& destination = decoded.Op(0);
        const auto& source = decoded.Op(1);
        if (!IsVector(destination) || !(IsVector(source) || IsMemory(source))) {
            Unsupported(decoded, "operands");
            return;
        }
        const int target = VectorIndex(destination.reg.value);
        const std::string value = IsVector(source) ? std::format("v{}", VectorIndex(source.reg.value)) : "rx::LoadVector(ea)";
        Line(std::format("{{ const rx::V128 source = {}; v{} = rx::V128{{{}v{}.lo {} source.lo, {}v{}.hi {} source.hi}}; }}", value, target,
            invertDestination ? "~" : "", target, operation, invertDestination ? "~" : "", target, operation));
    }

    void EmitBinary(const Decoded& decoded, std::string_view helper, bool store) {
        const auto& destination = decoded.Op(0);
        const unsigned bits = destination.size;
        const std::string type = Unsigned(bits);
        const std::string value = std::format("rx::{}<{}>(flags, {}, {})", helper, type, Read(destination, bits), Read(decoded.Op(1), bits));
        if (store) Line(Write(destination, bits, value));
        else Line(value + ";");
    }

    void EmitLogic(const Decoded& decoded, std::string_view operation, bool store) {
        const auto& destination = decoded.Op(0);
        const unsigned bits = destination.size;
        const std::string type = Unsigned(bits);
        if (decoded.instruction.mnemonic == ZYDIS_MNEMONIC_XOR && IsGpr(destination) && IsGpr(decoded.Op(1)) &&
            destination.reg.value == decoded.Op(1).reg.value) {
            Line(Write(destination, bits, std::format("rx::Logic<{}>(flags, 0)", type)));
            return;
        }
        const std::string value = std::format("rx::Logic<{0}>(flags, static_cast<{0}>({1} {2} {3}))", type, Read(destination, bits), operation,
            Read(decoded.Op(1), bits));
        if (store) Line(Write(destination, bits, value));
        else Line(value + ";");
    }

    void EmitUnary(const Decoded& decoded, std::string_view helper) {
        const auto& destination = decoded.Op(0);
        const unsigned bits = destination.size;
        Line(Write(destination, bits, std::format("rx::{}<{}>(flags, {})", helper, Unsigned(bits), Read(destination, bits))));
    }

    void EmitShift(const Decoded& decoded, std::string_view helper) {
        const auto& destination = decoded.Op(0);
        const unsigned bits = destination.size;
        std::string count = "static_cast<std::uint8_t>(1)";
        if (decoded.Visible() > 1) count = Read(decoded.Op(1), 8);
        Line(Write(destination, bits, std::format("rx::{}<{}>(flags, {}, {})", helper, Unsigned(bits), Read(destination, bits), count)));
    }

    void EmitMultiply(const Decoded& decoded, bool isSigned) {
        const unsigned bits = decoded.Op(0).size;
        const std::string type = Unsigned(bits);
        const std::string helper = isSigned ? "Imul" : "Mul";
        if (bits == 8) {
            Line(std::format("{{ const auto product = rx::{}<std::uint8_t>(flags, static_cast<std::uint8_t>(r0), {}); "
                             "r0 = (r0 & ~0xFFFFull) | (static_cast<std::uint64_t>(product.high) << 8) | product.low; }}",
                helper, Read(decoded.Op(0), 8)));
            return;
        }
        Line(std::format("{{ const auto product = rx::{}<{}>(flags, static_cast<{}>(r0), {}); {} {} }}", helper, type, type, Read(decoded.Op(0), bits),
            WriteGpr(RegisterOf(0, bits), "product.low"), WriteGpr(RegisterOf(2, bits), "product.high")));
    }

    void EmitDivide(const Decoded& decoded, bool isSigned) {
        const unsigned bits = decoded.Op(0).size;
        const std::string type = Unsigned(bits);
        const std::string helper = isSigned ? "Idiv" : "Div";
        if (bits == 8) {
            Line(std::format("{{ const auto result = rx::{}<std::uint8_t>(ctx, {}, static_cast<std::uint8_t>(r0 >> 8), static_cast<std::uint8_t>(r0), {}); "
                             "r0 = (r0 & ~0xFFFFull) | (static_cast<std::uint64_t>(result.high) << 8) | result.low; }}",
                helper, Address(decoded), Read(decoded.Op(0), 8)));
            return;
        }
        Line(std::format("{{ const auto result = rx::{}<{}>(ctx, {}, static_cast<{}>(r2), static_cast<{}>(r0), {}); {} {} }}", helper, type, Address(decoded),
            type, type, Read(decoded.Op(0), bits), WriteGpr(RegisterOf(0, bits), "result.low"), WriteGpr(RegisterOf(2, bits), "result.high")));
    }

    static unsigned StringWidth(const Decoded& decoded) {
        if (decoded.instruction.encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY) return 0;
        for (unsigned index = 0; index < decoded.Visible(); ++index) {
            if (IsVector(decoded.Op(index))) return 0;
        }
        switch (decoded.instruction.mnemonic) {
        case ZYDIS_MNEMONIC_MOVSB: case ZYDIS_MNEMONIC_STOSB: case ZYDIS_MNEMONIC_LODSB: case ZYDIS_MNEMONIC_CMPSB: case ZYDIS_MNEMONIC_SCASB: return 8;
        case ZYDIS_MNEMONIC_MOVSW: case ZYDIS_MNEMONIC_STOSW: case ZYDIS_MNEMONIC_LODSW: case ZYDIS_MNEMONIC_CMPSW: case ZYDIS_MNEMONIC_SCASW: return 16;
        case ZYDIS_MNEMONIC_MOVSD: case ZYDIS_MNEMONIC_STOSD: case ZYDIS_MNEMONIC_LODSD: case ZYDIS_MNEMONIC_CMPSD: case ZYDIS_MNEMONIC_SCASD: return 32;
        case ZYDIS_MNEMONIC_MOVSQ: case ZYDIS_MNEMONIC_STOSQ: case ZYDIS_MNEMONIC_LODSQ: case ZYDIS_MNEMONIC_CMPSQ: case ZYDIS_MNEMONIC_SCASQ: return 64;
        default: return 0;
        }
    }

    bool EmitString(const Decoded& decoded) {
        const unsigned w = StringWidth(decoded);
        if (w == 0) return false;
        const std::string type = Unsigned(w);
        const auto attributes = decoded.instruction.attributes;
        const bool repeat = (attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE)) != 0;
        const bool whileEqual = (attributes & ZYDIS_ATTRIB_HAS_REPNE) == 0;
        const std::string accumulator = std::format("static_cast<{}>(r0)", type);
        const std::string count = repeat ? "r1" : "single";
        const std::string prefix = repeat ? "" : "std::uint64_t single = 1; ";
        switch (decoded.instruction.mnemonic) {
        case ZYDIS_MNEMONIC_MOVSB: case ZYDIS_MNEMONIC_MOVSW: case ZYDIS_MNEMONIC_MOVSD: case ZYDIS_MNEMONIC_MOVSQ:
            Line(std::format("{{ {}rx::RepeatMove<{}>(r7, r6, {}); }}", prefix, type, count));
            return true;
        case ZYDIS_MNEMONIC_STOSB: case ZYDIS_MNEMONIC_STOSW: case ZYDIS_MNEMONIC_STOSD: case ZYDIS_MNEMONIC_STOSQ:
            Line(std::format("{{ {}rx::RepeatStore<{}>(r7, {}, {}); }}", prefix, type, count, accumulator));
            return true;
        case ZYDIS_MNEMONIC_CMPSB: case ZYDIS_MNEMONIC_CMPSW: case ZYDIS_MNEMONIC_CMPSD: case ZYDIS_MNEMONIC_CMPSQ:
            Line(std::format("{{ {}rx::RepeatCompare<{}>(flags, r7, r6, {}, {}); }}", prefix, type, count, whileEqual ? "true" : "false"));
            return true;
        case ZYDIS_MNEMONIC_SCASB: case ZYDIS_MNEMONIC_SCASW: case ZYDIS_MNEMONIC_SCASD: case ZYDIS_MNEMONIC_SCASQ:
            Line(std::format("{{ {}rx::RepeatScan<{}>(flags, r7, {}, {}, {}); }}", prefix, type, count, accumulator, whileEqual ? "true" : "false"));
            return true;
        case ZYDIS_MNEMONIC_LODSB: case ZYDIS_MNEMONIC_LODSW: case ZYDIS_MNEMONIC_LODSD: case ZYDIS_MNEMONIC_LODSQ:
            if (repeat) return false;
            Line(std::format("{{ const {0} value = rx::Load<{0}>(r6); r6 += {1}; {2} }}", type, w / 8, WriteGpr(w == 8 ? ZYDIS_REGISTER_AL : RegisterOf(0, w), "value")));
            return true;
        default:
            return false;
        }
    }

    static bool IsAtomic(const Decoded& decoded) {
        if ((decoded.instruction.attributes & ZYDIS_ATTRIB_HAS_LOCK) != 0) return true;
        switch (decoded.instruction.mnemonic) {
        case ZYDIS_MNEMONIC_XADD:
        case ZYDIS_MNEMONIC_CMPXCHG:
        case ZYDIS_MNEMONIC_CMPXCHG8B:
        case ZYDIS_MNEMONIC_CMPXCHG16B:
            return true;
        default:
            return false;
        }
    }

    bool EmitAtomic(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        const auto& op0 = decoded.Op(0);
        const auto& op1 = decoded.Op(1);
        const unsigned w = op0.size;
        const std::string type = w <= 64 ? Unsigned(w) : std::string{};
        const bool memory = IsMemory(op0);
        const auto fetch = [&](std::string_view op, const std::string& value, const std::string& flagsLine) {
            Line(std::format("{{ const {0} value = {1}; const {0} old = rx::AtomicFetch<{0}, rx::AtomicOp::{2}>(ea, value); {3} }}", type, value, op, flagsLine));
        };
        const auto update = [&](const std::string& body, bool carry) {
            Line(std::format("{{ {0}rx::AtomicUpdate<{1}>(ea, [&]({1} value) {{ {2}return static_cast<{1}>({3}); }}); }}", carry ? "const bool carry = flags.cf; " : "", type,
                carry ? "flags.cf = carry; " : "", body));
        };
        switch (mnemonic) {
        case ZYDIS_MNEMONIC_ADD:
            if (!memory) return false;
            fetch("Add", Read(op1, w), std::format("rx::Add<{}>(flags, old, value);", type));
            return true;
        case ZYDIS_MNEMONIC_SUB:
            if (!memory) return false;
            fetch("Sub", Read(op1, w), std::format("rx::Sub<{}>(flags, old, value);", type));
            return true;
        case ZYDIS_MNEMONIC_AND:
        case ZYDIS_MNEMONIC_OR:
        case ZYDIS_MNEMONIC_XOR: {
            if (!memory) return false;
            const std::string op = mnemonic == ZYDIS_MNEMONIC_AND ? "And" : mnemonic == ZYDIS_MNEMONIC_OR ? "Or" : "Xor";
            const std::string symbol = mnemonic == ZYDIS_MNEMONIC_AND ? "&" : mnemonic == ZYDIS_MNEMONIC_OR ? "|" : "^";
            fetch(op, Read(op1, w), std::format("rx::Logic<{0}>(flags, static_cast<{0}>(old {1} value));", type, symbol));
            return true;
        }
        case ZYDIS_MNEMONIC_INC:
            if (!memory) return false;
            fetch("Add", "1", std::format("rx::Inc<{}>(flags, old);", type));
            return true;
        case ZYDIS_MNEMONIC_DEC:
            if (!memory) return false;
            fetch("Sub", "1", std::format("rx::Dec<{}>(flags, old);", type));
            return true;
        case ZYDIS_MNEMONIC_NEG:
            if (!memory) return false;
            update(std::format("rx::Neg<{}>(flags, value)", type), false);
            return true;
        case ZYDIS_MNEMONIC_NOT:
            if (!memory) return false;
            update("~value", false);
            return true;
        case ZYDIS_MNEMONIC_ADC:
        case ZYDIS_MNEMONIC_SBB: {
            if (!memory) return false;
            Line(std::format("{{ const {0} operand = {1};", type, Read(op1, w)));
            update(std::format("rx::{}<{}>(flags, value, operand)", mnemonic == ZYDIS_MNEMONIC_ADC ? "Adc" : "Sbb", type), true);
            Line("}");
            return true;
        }
        case ZYDIS_MNEMONIC_BTS:
        case ZYDIS_MNEMONIC_BTR:
        case ZYDIS_MNEMONIC_BTC: {
            if (!memory || op1.type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return false;
            const std::string mask = std::format("static_cast<{0}>({0}{{1}} << {1})", type, op1.imm.value.u & (w - 1));
            const std::string op = mnemonic == ZYDIS_MNEMONIC_BTS ? "Or" : mnemonic == ZYDIS_MNEMONIC_BTR ? "And" : "Xor";
            const std::string value = mnemonic == ZYDIS_MNEMONIC_BTR ? std::format("static_cast<{}>(~{})", type, mask) : mask;
            fetch(op, value, std::format("flags.cf = (old & {}) != 0;", mask));
            return true;
        }
        case ZYDIS_MNEMONIC_XCHG:
            EmitBody(decoded);
            return true;
        case ZYDIS_MNEMONIC_XADD:
            if (memory) {
                fetch("Add", Read(op1, w), std::format("rx::Add<{}>(flags, old, value); {}", type, Write(op1, w, "old")));
            } else {
                Line(std::format("{{ const {0} destination = {1}; const {0} sum = rx::Add<{0}>(flags, destination, {2}); {3} {4} }}", type, Read(op0, w), Read(op1, w),
                    Write(op1, w, "destination"), Write(op0, w, "sum")));
            }
            return true;
        case ZYDIS_MNEMONIC_CMPXCHG: {
            const ZydisRegister accumulator = w == 8 ? ZYDIS_REGISTER_AL : RegisterOf(0, w);
            const std::string expected = ReadGpr(accumulator);
            if (memory) {
                Line(std::format("{{ const {0} expected = {1}; const {0} observed = rx::AtomicCompareExchange<{0}>(ea, expected, {2}); rx::Sub<{0}>(flags, expected, observed); "
                                 "if (!flags.zf) {{ {3} }} }}",
                    type, expected, Read(op1, w), WriteGpr(accumulator, "observed")));
            } else {
                Line(std::format("{{ const {0} expected = {1}; const {0} current = {2}; rx::Sub<{0}>(flags, expected, current); if (flags.zf) {{ {3} }} else {{ {4} {5} }} }}",
                    type, expected, Read(op0, w), Write(op0, w, Read(op1, w)), WriteGpr(accumulator, "current"), Write(op0, w, "current")));
            }
            return true;
        }
        case ZYDIS_MNEMONIC_CMPXCHG8B:
            Line("{ const std::uint64_t expected = (r2 << 32) | static_cast<std::uint32_t>(r0); const std::uint64_t desired = (r1 << 32) | static_cast<std::uint32_t>(r3); "
                 "const std::uint64_t observed = rx::AtomicCompareExchange<std::uint64_t>(ea, expected, desired); flags.zf = observed == expected; "
                 "if (!flags.zf) { r0 = static_cast<std::uint32_t>(observed); r2 = observed >> 32; } }");
            return true;
        case ZYDIS_MNEMONIC_CMPXCHG16B:
            Line("{ const unsigned __int128 expected = (static_cast<unsigned __int128>(r2) << 64) | r0; const unsigned __int128 desired = (static_cast<unsigned __int128>(r1) << 64) | r3; "
                 "const unsigned __int128 observed = rx::AtomicCompareExchange16(ea, expected, desired); flags.zf = observed == expected; "
                 "if (!flags.zf) { r0 = static_cast<std::uint64_t>(observed); r2 = static_cast<std::uint64_t>(observed >> 64); } }");
            return true;
        default:
            return false;
        }
    }

    static ZydisRegister RegisterOf(int index, unsigned bits) {
        switch (bits) {
        case 16: return ZydisRegisterEncode(ZYDIS_REGCLASS_GPR16, static_cast<ZyanU8>(index));
        case 32: return ZydisRegisterEncode(ZYDIS_REGCLASS_GPR32, static_cast<ZyanU8>(index));
        case 64: return ZydisRegisterEncode(ZYDIS_REGCLASS_GPR64, static_cast<ZyanU8>(index));
        default: throw std::logic_error("unexpected register width");
        }
    }

    void EmitInstruction(const Decoded& decoded) {
        const auto& instruction = decoded.instruction;
        if (!SupportedOperands(decoded)) {
            Unsupported(decoded, "operands");
            return;
        }
        const bool vex = instruction.encoding == ZYDIS_INSTRUCTION_ENCODING_VEX;
        if (!vex && instruction.encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY) {
            Unsupported(decoded, "encoding");
            return;
        }
        out_ << "    {\n";
        for (unsigned index = 0; index < decoded.Visible(); ++index) {
            if (IsMemory(decoded.Op(index))) {
                Line(std::format("const std::uint64_t ea = {};", EffectiveAddress(decoded, decoded.Op(index))));
                Line("static_cast<void>(ea);");
                break;
            }
        }
        if (vex) {
            if (!EmitAvx(decoded)) Unsupported(decoded);
        } else if (StringWidth(decoded) != 0) {
            if (!EmitString(decoded)) Unsupported(decoded, "string");
        } else if (IsAtomic(decoded)) {
            if (!EmitAtomic(decoded)) Unsupported(decoded, "lock");
        } else {
            EmitBody(decoded);
        }
        out_ << "    }\n";
    }

    void EmitBody(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        const auto& op0 = decoded.Op(0);
        const unsigned width = op0.size;
        if (const std::string condition = Condition(mnemonic); !condition.empty()) {
            if (IsConditionalJump(mnemonic)) {
                std::uint64_t target = 0;
                ZydisCalcAbsoluteAddress(&decoded.instruction, &op0, decoded.address, &target);
                Line("if (" + condition + ") {");
                EmitTransfer(decoded.address, target);
                Line("}");
            } else if (mnemonic >= ZYDIS_MNEMONIC_SETB && mnemonic <= ZYDIS_MNEMONIC_SETZ) {
                Line(Write(op0, 8, std::format("static_cast<std::uint8_t>({} ? 1 : 0)", condition)));
            } else {
                Line(Write(op0, width, std::format("{} ? {} : {}", condition, Read(decoded.Op(1), width), Read(op0, width))));
            }
            return;
        }
        switch (mnemonic) {
        case ZYDIS_MNEMONIC_CPUID:
            Line("{ const auto values = rx::GuestCpuid(static_cast<std::uint32_t>(r0), static_cast<std::uint32_t>(r1)); r0 = values[0]; r3 = values[1]; r1 = values[2]; "
                 "r2 = values[3]; }");
            return;
        case ZYDIS_MNEMONIC_RDTSC:
            Line("{ const std::uint64_t ticks = rx::GuestReadTsc(); r0 = static_cast<std::uint32_t>(ticks); r2 = ticks >> 32; }");
            return;
        case ZYDIS_MNEMONIC_RDTSCP:
            Line("{ const std::uint64_t ticks = rx::GuestReadTsc(); r0 = static_cast<std::uint32_t>(ticks); r2 = ticks >> 32; r1 = 0; }");
            return;
        case ZYDIS_MNEMONIC_XGETBV:
            Line("{ const std::uint64_t value = rx::GuestXgetbv(static_cast<std::uint32_t>(r1)); r0 = static_cast<std::uint32_t>(value); r2 = value >> 32; }");
            return;
        case ZYDIS_MNEMONIC_STMXCSR:
            Line("rx::Store<std::uint32_t>(ea, ctx->mxcsr);");
            return;
        case ZYDIS_MNEMONIC_LDMXCSR:
            Line("ctx->mxcsr = rx::Load<std::uint32_t>(ea);");
            return;
        case ZYDIS_MNEMONIC_FNSTCW:
            Line("rx::Store<std::uint16_t>(ea, ctx->x87Control);");
            return;
        case ZYDIS_MNEMONIC_FLDCW:
            Line("ctx->x87Control = rx::Load<std::uint16_t>(ea);");
            return;
        case ZYDIS_MNEMONIC_FNSTSW:
            if (IsMemory(op0)) Line("rx::Store<std::uint16_t>(ea, ctx->x87Status);");
            else Line(Write(op0, 16, "ctx->x87Status"));
            return;
        case ZYDIS_MNEMONIC_CLC: Line("flags.cf = false;"); return;
        case ZYDIS_MNEMONIC_STC: Line("flags.cf = true;"); return;
        case ZYDIS_MNEMONIC_CMC: Line("flags.cf = !flags.cf;"); return;
        case ZYDIS_MNEMONIC_MFENCE:
            Line("rx::Fence();");
            return;
        case ZYDIS_MNEMONIC_LFENCE:
            Line("rx::FenceAcquire();");
            return;
        case ZYDIS_MNEMONIC_SFENCE:
            Line("rx::FenceRelease();");
            return;
        case ZYDIS_MNEMONIC_NOP:
        case ZYDIS_MNEMONIC_ENDBR64:
        case ZYDIS_MNEMONIC_PAUSE:
        case ZYDIS_MNEMONIC_PREFETCHT0:
        case ZYDIS_MNEMONIC_PREFETCHT1:
        case ZYDIS_MNEMONIC_PREFETCHT2:
        case ZYDIS_MNEMONIC_PREFETCHNTA:
            return;
        case ZYDIS_MNEMONIC_MOV:
            if (LoadsApplicationAreaEnd(decoded)) {
                report_.movedAreaEnds.push_back(decoded.address);
                Line(Write(op0, width, std::format("static_cast<{}>({})", Unsigned(width), Literal(target_.applicationAreaEnd))));
            } else if (IsGpr(op0) || IsMemory(op0)) Line(Write(op0, width, Read(decoded.Op(1), width)));
            else Unsupported(decoded, "operands");
            return;
        case ZYDIS_MNEMONIC_MOVZX:
            Line(Write(op0, width, Read(decoded.Op(1), decoded.Op(1).size)));
            return;
        case ZYDIS_MNEMONIC_MOVSX:
        case ZYDIS_MNEMONIC_MOVSXD: {
            const unsigned sourceBits = decoded.Op(1).size;
            Line(Write(op0, width, std::format("static_cast<{}>(static_cast<{}>(static_cast<{}>({})))", Unsigned(width), Signed(width),
                Signed(sourceBits), Read(decoded.Op(1), sourceBits))));
            return;
        }
        case ZYDIS_MNEMONIC_LEA:
            Line(WriteGpr(op0.reg.value, EffectiveAddress(decoded, decoded.Op(1))));
            return;
        case ZYDIS_MNEMONIC_ADD: EmitBinary(decoded, "Add", true); return;
        case ZYDIS_MNEMONIC_ADC: EmitBinary(decoded, "Adc", true); return;
        case ZYDIS_MNEMONIC_SUB: EmitBinary(decoded, "Sub", true); return;
        case ZYDIS_MNEMONIC_SBB: EmitBinary(decoded, "Sbb", true); return;
        case ZYDIS_MNEMONIC_CMP: EmitBinary(decoded, "Sub", false); return;
        case ZYDIS_MNEMONIC_AND: EmitLogic(decoded, "&", true); return;
        case ZYDIS_MNEMONIC_OR: EmitLogic(decoded, "|", true); return;
        case ZYDIS_MNEMONIC_XOR: EmitLogic(decoded, "^", true); return;
        case ZYDIS_MNEMONIC_TEST: EmitLogic(decoded, "&", false); return;
        case ZYDIS_MNEMONIC_NOT:
            Line(Write(op0, width, std::format("static_cast<{}>(~{})", Unsigned(width), Read(op0, width))));
            return;
        case ZYDIS_MNEMONIC_NEG: EmitUnary(decoded, "Neg"); return;
        case ZYDIS_MNEMONIC_INC: EmitUnary(decoded, "Inc"); return;
        case ZYDIS_MNEMONIC_DEC: EmitUnary(decoded, "Dec"); return;
        case ZYDIS_MNEMONIC_SHL: EmitShift(decoded, "Shl"); return;
        case ZYDIS_MNEMONIC_SHLD:
        case ZYDIS_MNEMONIC_SHRD:
            Line(Write(op0, width, std::format("rx::{}<{}>(flags, {}, {}, {})", mnemonic == ZYDIS_MNEMONIC_SHLD ? "ShiftLeftDouble" : "ShiftRightDouble", Unsigned(width),
                Read(op0, width), Read(decoded.Op(1), width), Read(decoded.Op(2), 8))));
            return;
        case ZYDIS_MNEMONIC_SHR: EmitShift(decoded, "Shr"); return;
        case ZYDIS_MNEMONIC_SAR: EmitShift(decoded, "Sar"); return;
        case ZYDIS_MNEMONIC_ROL: EmitShift(decoded, "Rol"); return;
        case ZYDIS_MNEMONIC_ROR: EmitShift(decoded, "Ror"); return;
        case ZYDIS_MNEMONIC_IMUL:
            if (decoded.Visible() == 1) {
                EmitMultiply(decoded, true);
            } else {
                const auto& left = decoded.Visible() == 3 ? decoded.Op(1) : op0;
                const auto& right = decoded.Visible() == 3 ? decoded.Op(2) : decoded.Op(1);
                Line(Write(op0, width, std::format("rx::ImulTruncate<{}>(flags, {}, {})", Unsigned(width), Read(left, width), Read(right, width))));
            }
            return;
        case ZYDIS_MNEMONIC_MUL: EmitMultiply(decoded, false); return;
        case ZYDIS_MNEMONIC_DIV: EmitDivide(decoded, false); return;
        case ZYDIS_MNEMONIC_IDIV: EmitDivide(decoded, true); return;
        case ZYDIS_MNEMONIC_PUSH:
            if (decoded.instruction.operand_width != 64) {
                Unsupported(decoded, "width");
                return;
            }
            Line(std::format("{{ const std::uint64_t value = {}; r4 -= 8; rx::Store<std::uint64_t>(r4, value); }}", Read(op0, 64)));
            return;
        case ZYDIS_MNEMONIC_POP:
            if (width != 64) {
                Unsupported(decoded, "width");
                return;
            }
            Line(std::format("{{ const std::uint64_t value = rx::Load<std::uint64_t>(r4); r4 += 8; {} }}", Write(op0, 64, "value")));
            return;
        case ZYDIS_MNEMONIC_LEAVE:
            Line("r4 = r5; r5 = rx::Load<std::uint64_t>(r4); r4 += 8;");
            return;
        case ZYDIS_MNEMONIC_CALL: EmitCall(decoded); return;
        case ZYDIS_MNEMONIC_JMP: EmitJump(decoded); return;
        case ZYDIS_MNEMONIC_RET: {
            const std::uint64_t extra = decoded.Visible() > 0 ? op0.imm.value.u : 0;
            Line(std::format("r4 += {}; {}return;", 8 + extra, SyncOut()));
            return;
        }
        case ZYDIS_MNEMONIC_XCHG: {
            const auto& op1 = decoded.Op(1);
            if (IsMemory(op0) || IsMemory(op1)) {
                const auto& reg = IsMemory(op0) ? op1 : op0;
                Line(std::format("{{ const {0} old = rx::AtomicExchange<{0}>(ea, {1}); {2} }}", Unsigned(width), Read(reg, width), Write(reg, width, "old")));
            } else {
                Line(std::format("{{ const {} left = {}; {} {} }}", Unsigned(width), Read(op0, width), Write(op0, width, Read(op1, width)),
                    Write(op1, width, "left")));
            }
            return;
        }
        case ZYDIS_MNEMONIC_BSWAP:
            Line(Write(op0, width, std::format("__builtin_bswap{}({})", width, Read(op0, width))));
            return;
        case ZYDIS_MNEMONIC_MOVBE:
            Line(Write(op0, width, std::format("__builtin_bswap{}({})", width, Read(decoded.Op(1), width))));
            return;
        case ZYDIS_MNEMONIC_CBW: Line("r0 = (r0 & ~0xFFFFull) | static_cast<std::uint16_t>(static_cast<std::int16_t>(static_cast<std::int8_t>(r0)));"); return;
        case ZYDIS_MNEMONIC_CWDE: Line("r0 = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(r0)));"); return;
        case ZYDIS_MNEMONIC_CDQE: Line("r0 = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(r0)));"); return;
        case ZYDIS_MNEMONIC_CWD: Line("r2 = (r2 & ~0xFFFFull) | ((r0 & 0x8000) ? 0xFFFFull : 0);"); return;
        case ZYDIS_MNEMONIC_CDQ: Line("r2 = (r0 & 0x80000000ull) ? 0xFFFFFFFFull : 0;"); return;
        case ZYDIS_MNEMONIC_CQO: Line("r2 = (r0 >> 63) ? ~0ull : 0;"); return;
        case ZYDIS_MNEMONIC_BT:
            if (IsMemory(op0) && decoded.Op(1).type == ZYDIS_OPERAND_TYPE_REGISTER) {
                Unsupported(decoded, "memory bit string");
                return;
            }
            Line(std::format("flags.cf = (({} >> ({} & {})) & 1) != 0;", Read(op0, width), Read(decoded.Op(1), width), width - 1));
            return;
        case ZYDIS_MNEMONIC_BTS:
        case ZYDIS_MNEMONIC_BTR:
        case ZYDIS_MNEMONIC_BTC: {
            if (IsMemory(op0) && decoded.Op(1).type == ZYDIS_OPERAND_TYPE_REGISTER) {
                Unsupported(decoded, "memory bit string");
                return;
            }
            const std::string update = mnemonic == ZYDIS_MNEMONIC_BTS ? "value | mask" : mnemonic == ZYDIS_MNEMONIC_BTR ? "value & ~mask" : "value ^ mask";
            Line(std::format("{{ const {0} value = {1}; const {0} mask = static_cast<{0}>({0}{{1}} << ({2} & {3})); flags.cf = (value & mask) != 0; {4} }}",
                Unsigned(width), Read(op0, width), Read(decoded.Op(1), width), width - 1, Write(op0, width, std::format("static_cast<{}>({})", Unsigned(width), update))));
            return;
        }
        case ZYDIS_MNEMONIC_BSF:
        case ZYDIS_MNEMONIC_BSR: {
            const std::string builtin = mnemonic == ZYDIS_MNEMONIC_BSF ? std::format("__builtin_ctzll(source)")
                                                                     : std::format("{} - __builtin_clzll(source)", 63);
            Line(std::format("{{ const std::uint64_t source = {}; flags.zf = source == 0; if (source != 0) {{ {} }} }}", Read(decoded.Op(1), width),
                Write(op0, width, builtin)));
            return;
        }
        case ZYDIS_MNEMONIC_TZCNT:
            Line(std::format("{{ const {0} source = {1}; const {0} result = source == 0 ? {2} : static_cast<{0}>(__builtin_ctzll(source)); "
                             "flags.cf = source == 0; flags.zf = result == 0; {3} }}",
                Unsigned(width), Read(decoded.Op(1), width), width, Write(op0, width, "result")));
            return;
        case ZYDIS_MNEMONIC_LZCNT:
            Line(std::format("{{ const {0} source = {1}; const {0} result = source == 0 ? {2} : static_cast<{0}>(__builtin_clzll(source) - {3}); "
                             "flags.cf = source == 0; flags.zf = result == 0; {4} }}",
                Unsigned(width), Read(decoded.Op(1), width), width, 64 - width, Write(op0, width, "result")));
            return;
        case ZYDIS_MNEMONIC_POPCNT:
            Line(std::format("{{ const {0} source = {1}; flags = rx::Flags{{}}; flags.zf = source == 0; {2} }}", Unsigned(width), Read(decoded.Op(1), width),
                Write(op0, width, "__builtin_popcountll(source)")));
            return;
        case ZYDIS_MNEMONIC_MOVAPS:
        case ZYDIS_MNEMONIC_MOVUPS:
        case ZYDIS_MNEMONIC_MOVAPD:
        case ZYDIS_MNEMONIC_MOVUPD:
        case ZYDIS_MNEMONIC_MOVDQA:
        case ZYDIS_MNEMONIC_MOVDQU:
            EmitVectorMove(decoded);
            return;
        case ZYDIS_MNEMONIC_MOVD:
        case ZYDIS_MNEMONIC_MOVQ:
            EmitScalarMove(decoded);
            return;
        case ZYDIS_MNEMONIC_PXOR: case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_XORPD: EmitVectorLogic(decoded, "^", false); return;
        case ZYDIS_MNEMONIC_PAND: case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ANDPD: EmitVectorLogic(decoded, "&", false); return;
        case ZYDIS_MNEMONIC_POR: case ZYDIS_MNEMONIC_ORPS: case ZYDIS_MNEMONIC_ORPD: EmitVectorLogic(decoded, "|", false); return;
        case ZYDIS_MNEMONIC_PANDN: case ZYDIS_MNEMONIC_ANDNPS: case ZYDIS_MNEMONIC_ANDNPD: EmitVectorLogic(decoded, "&", true); return;
        case ZYDIS_MNEMONIC_UD2:
        case ZYDIS_MNEMONIC_INT3:
        case ZYDIS_MNEMONIC_HLT:
            ++report_.traps;
            Line(std::format("{}rx::Trap(ctx, {});", SyncOut(), Address(decoded)));
            return;
        default:
            if (!EmitVector(decoded)) Unsupported(decoded);
            return;
        }
    }

    std::string Half(const ZydisDecodedOperand& operand, unsigned half) const {
        if (IsVector(operand)) return std::format("{}{}", half == 0 ? "v" : "h", VectorIndex(operand.reg.value));
        if (IsMemory(operand)) {
            if (operand.size >= 128) return half == 0 ? "rx::LoadVector(ea)" : "rx::LoadVector(ea + 16)";
            return std::format("rx::Low<{0}>(rx::Load<{0}>(ea))", Unsigned(operand.size));
        }
        if (IsGpr(operand)) return std::format("rx::Low<{0}>({1})", Unsigned(operand.size), Read(operand, operand.size));
        throw std::logic_error("unexpected vector source");
    }

    static unsigned ImmediateOf(const ZydisDecodedOperand& operand) {
        return static_cast<unsigned>(operand.imm.value.u & 0xFF);
    }

    struct LaneInputs {
        std::string a;
        std::string b;
        std::string mask;
        std::string count;
        const ZydisDecodedOperand* source = nullptr;
        unsigned imm = 0;
        unsigned half = 0;
    };

    std::string LaneExpression(ZydisMnemonic mnemonic, const LaneInputs& in) const {
        const std::string& a = in.a;
        const std::string& b = in.b;
        const unsigned imm = in.imm;
        const auto binary = [&](std::string_view lane, std::string_view expression) {
            return std::format("rx::Map<{0}>({1}, {2}, []({0} a, {0} b) {{ return {3}; }})", lane, a, b, expression);
        };
        const auto scalar = [&](std::string_view lane, std::string_view expression) {
            return std::format("rx::MapLow<{0}>({1}, {2}, []({0} a, {0} b) {{ return {3}; }})", lane, a, b, expression);
        };
        const auto unary = [&](std::string_view lane, std::string_view expression) {
            return std::format("rx::MapUnary<{0}>({1}, []({0} b) {{ return {2}; }})", lane, b, expression);
        };
        const auto convert = [&](std::string_view from, std::string_view to, int count, std::string_view expression) {
            return std::format("rx::ConvertLanes<{0}, {1}, {2}>({3}, []({0} b) {{ return {4}; }})", from, to, count, b, expression);
        };
        const auto shift = [&](std::string_view helper, std::string_view lane) { return std::format("rx::{}<{}>({}, {})", helper, lane, a, in.count); };
        const auto call = [&](std::string_view helper) { return std::format("rx::{}({}, {})", helper, a, b); };
        const auto typed = [&](std::string_view helper, std::string_view lane) { return std::format("rx::{}<{}>({}, {})", helper, lane, a, b); };
        const auto sourceIsVector = in.source != nullptr && IsVector(*in.source);
        const auto sourceIsMemory = in.source != nullptr && IsMemory(*in.source);
        switch (mnemonic) {
        case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS: case ZYDIS_MNEMONIC_MOVAPD: case ZYDIS_MNEMONIC_MOVUPD:
        case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVDQU: case ZYDIS_MNEMONIC_LDDQU: case ZYDIS_MNEMONIC_MOVNTDQA:
            return b;
        case ZYDIS_MNEMONIC_MOVD:
        case ZYDIS_MNEMONIC_MOVQ:
            if (in.source == nullptr) return {};
            if (sourceIsVector) return std::format("rx::V128{{({}).lo, 0}}", b);
            return std::format("rx::V128{{static_cast<std::uint64_t>({}), 0}}", Read(*in.source, mnemonic == ZYDIS_MNEMONIC_MOVD ? 32 : 64));
        case ZYDIS_MNEMONIC_PXOR: case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_XORPD: return call("Xor");
        case ZYDIS_MNEMONIC_PAND: case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ANDPD: return call("And");
        case ZYDIS_MNEMONIC_POR: case ZYDIS_MNEMONIC_ORPS: case ZYDIS_MNEMONIC_ORPD: return call("Or");
        case ZYDIS_MNEMONIC_PANDN: case ZYDIS_MNEMONIC_ANDNPS: case ZYDIS_MNEMONIC_ANDNPD: return call("AndNot");
        case ZYDIS_MNEMONIC_ADDSS: return scalar("float", "a + b");
        case ZYDIS_MNEMONIC_SUBSS: return scalar("float", "a - b");
        case ZYDIS_MNEMONIC_MULSS: return scalar("float", "a * b");
        case ZYDIS_MNEMONIC_DIVSS: return scalar("float", "a / b");
        case ZYDIS_MNEMONIC_MINSS: return scalar("float", "rx::MinX86(a, b)");
        case ZYDIS_MNEMONIC_MAXSS: return scalar("float", "rx::MaxX86(a, b)");
        case ZYDIS_MNEMONIC_SQRTSS: return scalar("float", "std::sqrt(b)");
        case ZYDIS_MNEMONIC_RCPSS: return scalar("float", "1.0f / b");
        case ZYDIS_MNEMONIC_RSQRTSS: return scalar("float", "1.0f / std::sqrt(b)");
        case ZYDIS_MNEMONIC_ADDSD: return scalar("double", "a + b");
        case ZYDIS_MNEMONIC_SUBSD: return scalar("double", "a - b");
        case ZYDIS_MNEMONIC_MULSD: return scalar("double", "a * b");
        case ZYDIS_MNEMONIC_DIVSD: return scalar("double", "a / b");
        case ZYDIS_MNEMONIC_MINSD: return scalar("double", "rx::MinX86(a, b)");
        case ZYDIS_MNEMONIC_MAXSD: return scalar("double", "rx::MaxX86(a, b)");
        case ZYDIS_MNEMONIC_SQRTSD: return scalar("double", "std::sqrt(b)");
        case ZYDIS_MNEMONIC_ADDPS: return binary("float", "a + b");
        case ZYDIS_MNEMONIC_SUBPS: return binary("float", "a - b");
        case ZYDIS_MNEMONIC_MULPS: return binary("float", "a * b");
        case ZYDIS_MNEMONIC_DIVPS: return binary("float", "a / b");
        case ZYDIS_MNEMONIC_MINPS: return binary("float", "rx::MinX86(a, b)");
        case ZYDIS_MNEMONIC_MAXPS: return binary("float", "rx::MaxX86(a, b)");
        case ZYDIS_MNEMONIC_SQRTPS: return unary("float", "std::sqrt(b)");
        case ZYDIS_MNEMONIC_RCPPS: return unary("float", "1.0f / b");
        case ZYDIS_MNEMONIC_RSQRTPS: return unary("float", "1.0f / std::sqrt(b)");
        case ZYDIS_MNEMONIC_ADDPD: return binary("double", "a + b");
        case ZYDIS_MNEMONIC_SUBPD: return binary("double", "a - b");
        case ZYDIS_MNEMONIC_MULPD: return binary("double", "a * b");
        case ZYDIS_MNEMONIC_DIVPD: return binary("double", "a / b");
        case ZYDIS_MNEMONIC_MINPD: return binary("double", "rx::MinX86(a, b)");
        case ZYDIS_MNEMONIC_MAXPD: return binary("double", "rx::MaxX86(a, b)");
        case ZYDIS_MNEMONIC_SQRTPD: return unary("double", "std::sqrt(b)");
        case ZYDIS_MNEMONIC_HADDPS: return typed("HorizontalAdd", "float");
        case ZYDIS_MNEMONIC_HADDPD: return typed("HorizontalAdd", "double");
        case ZYDIS_MNEMONIC_HSUBPS: return typed("HorizontalSubtract", "float");
        case ZYDIS_MNEMONIC_HSUBPD: return typed("HorizontalSubtract", "double");
        case ZYDIS_MNEMONIC_ADDSUBPS: return typed("AddSubtract", "float");
        case ZYDIS_MNEMONIC_ADDSUBPD: return typed("AddSubtract", "double");
        case ZYDIS_MNEMONIC_DPPS: return std::format("rx::DotProduct<float>({}, {}, {})", a, b, imm);
        case ZYDIS_MNEMONIC_DPPD: return std::format("rx::DotProduct<double>({}, {}, {})", a, b, imm);
        case ZYDIS_MNEMONIC_CMPSS: return scalar("float", std::format("rx::CompareMask(a, b, {})", imm & 7));
        case ZYDIS_MNEMONIC_CMPSD: return scalar("double", std::format("rx::CompareMask(a, b, {})", imm & 7));
        case ZYDIS_MNEMONIC_CMPPS: return binary("float", std::format("rx::CompareMask(a, b, {})", imm & 7));
        case ZYDIS_MNEMONIC_CMPPD: return binary("double", std::format("rx::CompareMask(a, b, {})", imm & 7));
        case ZYDIS_MNEMONIC_MOVSS:
        case ZYDIS_MNEMONIC_MOVSD: {
            const std::string lane = mnemonic == ZYDIS_MNEMONIC_MOVSS ? "std::uint32_t" : "std::uint64_t";
            if (sourceIsVector) return std::format("rx::WithLane<{0}>({1}, 0, rx::Lane<{0}>({2}, 0))", lane, a, b);
            if (sourceIsMemory) return b;
            return {};
        }
        case ZYDIS_MNEMONIC_CVTSI2SS:
        case ZYDIS_MNEMONIC_CVTSI2SD: {
            const std::string type = mnemonic == ZYDIS_MNEMONIC_CVTSI2SS ? "float" : "double";
            return std::format("rx::WithLane<{0}>({1}, 0, static_cast<{0}>(static_cast<{2}>({3})))", type, a, Signed(in.source->size), Read(*in.source, in.source->size));
        }
        case ZYDIS_MNEMONIC_CVTSS2SD: return std::format("rx::WithLane<double>({}, 0, static_cast<double>(rx::Lane<float>({}, 0)))", a, b);
        case ZYDIS_MNEMONIC_CVTSD2SS: return std::format("rx::WithLane<float>({}, 0, static_cast<float>(rx::Lane<double>({}, 0)))", a, b);
        case ZYDIS_MNEMONIC_CVTDQ2PS: return convert("std::int32_t", "float", 4, "static_cast<float>(b)");
        case ZYDIS_MNEMONIC_CVTTPS2DQ: return convert("float", "std::int32_t", 4, "rx::ConvertTruncate<std::int32_t>(b)");
        case ZYDIS_MNEMONIC_CVTPS2DQ: return convert("float", "std::int32_t", 4, "rx::ConvertRound<std::int32_t>(b)");
        case ZYDIS_MNEMONIC_CVTDQ2PD: return convert("std::int32_t", "double", 2, "static_cast<double>(b)");
        case ZYDIS_MNEMONIC_CVTTPD2DQ: return convert("double", "std::int32_t", 2, "rx::ConvertTruncate<std::int32_t>(b)");
        case ZYDIS_MNEMONIC_CVTPD2DQ: return convert("double", "std::int32_t", 2, "rx::ConvertRound<std::int32_t>(b)");
        case ZYDIS_MNEMONIC_CVTPS2PD: return convert("float", "double", 2, "static_cast<double>(b)");
        case ZYDIS_MNEMONIC_CVTPD2PS: return convert("double", "float", 2, "static_cast<float>(b)");
        case ZYDIS_MNEMONIC_ROUNDSS: return scalar("float", std::format("rx::RoundMode(b, {})", imm));
        case ZYDIS_MNEMONIC_ROUNDSD: return scalar("double", std::format("rx::RoundMode(b, {})", imm));
        case ZYDIS_MNEMONIC_ROUNDPS: return unary("float", std::format("rx::RoundMode(b, {})", imm));
        case ZYDIS_MNEMONIC_ROUNDPD: return unary("double", std::format("rx::RoundMode(b, {})", imm));
        case ZYDIS_MNEMONIC_SHUFPS: return std::format("rx::ShuffleFloat({}, {}, {})", a, b, imm);
        case ZYDIS_MNEMONIC_SHUFPD: return std::format("rx::ShuffleDouble({}, {}, {})", a, b, (imm >> (2 * in.half)) & 3);
        case ZYDIS_MNEMONIC_PSHUFD: return std::format("rx::Shuffle32({}, {})", b, imm);
        case ZYDIS_MNEMONIC_PSHUFLW: return std::format("rx::ShuffleLowWords({}, {})", b, imm);
        case ZYDIS_MNEMONIC_PSHUFHW: return std::format("rx::ShuffleHighWords({}, {})", b, imm);
        case ZYDIS_MNEMONIC_PSHUFB: return call("ShuffleBytes");
        case ZYDIS_MNEMONIC_PHMINPOSUW:
            return std::format("[](rx::V128 x) {{ std::uint64_t best = x.lo & 0xFFFF; std::uint64_t at = 0; for (unsigned k = 1; k < 8; ++k) {{ "
                "const std::uint64_t word = ((k < 4 ? x.lo : x.hi) >> (16 * (k & 3))) & 0xFFFF; if (word < best) {{ best = word; at = k; }} }} "
                "return rx::V128{{best | (at << 16), 0}}; }}({})", b);
        case ZYDIS_MNEMONIC_PALIGNR: return std::format("rx::AlignRight({}, {}, {})", a, b, imm);
        case ZYDIS_MNEMONIC_UNPCKLPS: case ZYDIS_MNEMONIC_PUNPCKLDQ: return typed("UnpackLow", "std::uint32_t");
        case ZYDIS_MNEMONIC_UNPCKHPS: case ZYDIS_MNEMONIC_PUNPCKHDQ: return typed("UnpackHigh", "std::uint32_t");
        case ZYDIS_MNEMONIC_UNPCKLPD: case ZYDIS_MNEMONIC_PUNPCKLQDQ: return typed("UnpackLow", "std::uint64_t");
        case ZYDIS_MNEMONIC_UNPCKHPD: case ZYDIS_MNEMONIC_PUNPCKHQDQ: return typed("UnpackHigh", "std::uint64_t");
        case ZYDIS_MNEMONIC_PUNPCKLBW: return typed("UnpackLow", "std::uint8_t");
        case ZYDIS_MNEMONIC_PUNPCKHBW: return typed("UnpackHigh", "std::uint8_t");
        case ZYDIS_MNEMONIC_PUNPCKLWD: return typed("UnpackLow", "std::uint16_t");
        case ZYDIS_MNEMONIC_PUNPCKHWD: return typed("UnpackHigh", "std::uint16_t");
        case ZYDIS_MNEMONIC_MOVLHPS: return std::format("rx::V128{{({}).lo, ({}).lo}}", a, b);
        case ZYDIS_MNEMONIC_MOVHLPS: return std::format("rx::V128{{({}).hi, ({}).hi}}", b, a);
        case ZYDIS_MNEMONIC_MOVHPS: case ZYDIS_MNEMONIC_MOVHPD:
            if (!sourceIsMemory) return {};
            return std::format("rx::V128{{({}).lo, ({}).lo}}", a, b);
        case ZYDIS_MNEMONIC_MOVLPS: case ZYDIS_MNEMONIC_MOVLPD:
            if (!sourceIsMemory) return {};
            return std::format("rx::V128{{({}).lo, ({}).hi}}", b, a);
        case ZYDIS_MNEMONIC_MOVDDUP: return std::format("rx::Broadcast<std::uint64_t>(({}).lo)", b);
        case ZYDIS_MNEMONIC_MOVSLDUP: return std::format("rx::Shuffle32({}, 0xA0)", b);
        case ZYDIS_MNEMONIC_MOVSHDUP: return std::format("rx::Shuffle32({}, 0xF5)", b);
        case ZYDIS_MNEMONIC_PADDB: return binary("std::uint8_t", "a + b");
        case ZYDIS_MNEMONIC_PADDW: return binary("std::uint16_t", "a + b");
        case ZYDIS_MNEMONIC_PADDD: return binary("std::uint32_t", "a + b");
        case ZYDIS_MNEMONIC_PADDQ: return binary("std::uint64_t", "a + b");
        case ZYDIS_MNEMONIC_PSUBB: return binary("std::uint8_t", "a - b");
        case ZYDIS_MNEMONIC_PSUBW: return binary("std::uint16_t", "a - b");
        case ZYDIS_MNEMONIC_PSUBD: return binary("std::uint32_t", "a - b");
        case ZYDIS_MNEMONIC_PSUBQ: return binary("std::uint64_t", "a - b");
        case ZYDIS_MNEMONIC_PADDSB: return binary("std::int8_t", "rx::Saturate<int, std::int8_t>(int{a} + b)");
        case ZYDIS_MNEMONIC_PADDSW: return binary("std::int16_t", "rx::Saturate<int, std::int16_t>(int{a} + b)");
        case ZYDIS_MNEMONIC_PSUBSB: return binary("std::int8_t", "rx::Saturate<int, std::int8_t>(int{a} - b)");
        case ZYDIS_MNEMONIC_PSUBSW: return binary("std::int16_t", "rx::Saturate<int, std::int16_t>(int{a} - b)");
        case ZYDIS_MNEMONIC_PADDUSB: return binary("std::uint8_t", "rx::Saturate<int, std::uint8_t>(int{a} + b)");
        case ZYDIS_MNEMONIC_PADDUSW: return binary("std::uint16_t", "rx::Saturate<int, std::uint16_t>(int{a} + b)");
        case ZYDIS_MNEMONIC_PSUBUSB: return binary("std::uint8_t", "rx::Saturate<int, std::uint8_t>(int{a} - b)");
        case ZYDIS_MNEMONIC_PSUBUSW: return binary("std::uint16_t", "rx::Saturate<int, std::uint16_t>(int{a} - b)");
        case ZYDIS_MNEMONIC_PCMPEQB: return binary("std::uint8_t", "a == b ? 0xFF : 0");
        case ZYDIS_MNEMONIC_PCMPEQW: return binary("std::uint16_t", "a == b ? 0xFFFF : 0");
        case ZYDIS_MNEMONIC_PCMPEQD: return binary("std::uint32_t", "a == b ? ~0u : 0u");
        case ZYDIS_MNEMONIC_PCMPEQQ: return binary("std::uint64_t", "a == b ? ~0ull : 0ull");
        case ZYDIS_MNEMONIC_PCMPGTB: return binary("std::int8_t", "a > b ? -1 : 0");
        case ZYDIS_MNEMONIC_PCMPGTW: return binary("std::int16_t", "a > b ? -1 : 0");
        case ZYDIS_MNEMONIC_PCMPGTD: return binary("std::int32_t", "a > b ? -1 : 0");
        case ZYDIS_MNEMONIC_PCMPGTQ: return binary("std::int64_t", "a > b ? -1 : 0");
        case ZYDIS_MNEMONIC_PMULLW: return binary("std::uint16_t", "a * b");
        case ZYDIS_MNEMONIC_PMULLD: return binary("std::uint32_t", "a * b");
        case ZYDIS_MNEMONIC_PMULHW: return binary("std::int16_t", "(int{a} * b) >> 16");
        case ZYDIS_MNEMONIC_PMULHUW: return binary("std::uint16_t", "(unsigned{a} * b) >> 16");
        case ZYDIS_MNEMONIC_PMULHRSW: return call("MultiplyHighRoundScale");
        case ZYDIS_MNEMONIC_PMULUDQ: return call("MultiplyUnsignedEven");
        case ZYDIS_MNEMONIC_PMULDQ: return call("MultiplySignedEven");
        case ZYDIS_MNEMONIC_PMADDWD: return call("MultiplyAddWords");
        case ZYDIS_MNEMONIC_PMADDUBSW: return call("MultiplyAddBytes");
        case ZYDIS_MNEMONIC_PSADBW: return typed("SumAbsoluteDifferences", "std::uint8_t");
        case ZYDIS_MNEMONIC_PAVGB: return binary("std::uint8_t", "(unsigned{a} + b + 1) >> 1");
        case ZYDIS_MNEMONIC_PAVGW: return binary("std::uint16_t", "(unsigned{a} + b + 1) >> 1");
        case ZYDIS_MNEMONIC_PMINUB: return binary("std::uint8_t", "a < b ? a : b");
        case ZYDIS_MNEMONIC_PMAXUB: return binary("std::uint8_t", "a > b ? a : b");
        case ZYDIS_MNEMONIC_PMINSB: return binary("std::int8_t", "a < b ? a : b");
        case ZYDIS_MNEMONIC_PMAXSB: return binary("std::int8_t", "a > b ? a : b");
        case ZYDIS_MNEMONIC_PMINUW: return binary("std::uint16_t", "a < b ? a : b");
        case ZYDIS_MNEMONIC_PMAXUW: return binary("std::uint16_t", "a > b ? a : b");
        case ZYDIS_MNEMONIC_PMINSW: return binary("std::int16_t", "a < b ? a : b");
        case ZYDIS_MNEMONIC_PMAXSW: return binary("std::int16_t", "a > b ? a : b");
        case ZYDIS_MNEMONIC_PMINUD: return binary("std::uint32_t", "a < b ? a : b");
        case ZYDIS_MNEMONIC_PMAXUD: return binary("std::uint32_t", "a > b ? a : b");
        case ZYDIS_MNEMONIC_PMINSD: return binary("std::int32_t", "a < b ? a : b");
        case ZYDIS_MNEMONIC_PMAXSD: return binary("std::int32_t", "a > b ? a : b");
        case ZYDIS_MNEMONIC_PABSB: return unary("std::int8_t", "b < 0 ? -b : b");
        case ZYDIS_MNEMONIC_PABSW: return unary("std::int16_t", "b < 0 ? -b : b");
        case ZYDIS_MNEMONIC_PABSD: return unary("std::int32_t", "b < 0 ? static_cast<std::int32_t>(0u - static_cast<std::uint32_t>(b)) : b");
        case ZYDIS_MNEMONIC_PSIGNB: return typed("Sign", "std::int8_t");
        case ZYDIS_MNEMONIC_PSIGNW: return typed("Sign", "std::int16_t");
        case ZYDIS_MNEMONIC_PSIGND: return typed("Sign", "std::int32_t");
        case ZYDIS_MNEMONIC_PHADDW: return typed("HorizontalAdd", "std::uint16_t");
        case ZYDIS_MNEMONIC_PHADDD: return typed("HorizontalAdd", "std::uint32_t");
        case ZYDIS_MNEMONIC_PHSUBW: return typed("HorizontalSubtract", "std::uint16_t");
        case ZYDIS_MNEMONIC_PHSUBD: return typed("HorizontalSubtract", "std::uint32_t");
        case ZYDIS_MNEMONIC_PHADDSW: return call("HorizontalSaturate<false>");
        case ZYDIS_MNEMONIC_PHSUBSW: return call("HorizontalSaturate<true>");
        case ZYDIS_MNEMONIC_PSLLW: return shift("ShiftLeft", "std::uint16_t");
        case ZYDIS_MNEMONIC_PSLLD: return shift("ShiftLeft", "std::uint32_t");
        case ZYDIS_MNEMONIC_PSLLQ: return shift("ShiftLeft", "std::uint64_t");
        case ZYDIS_MNEMONIC_PSRLW: return shift("ShiftRight", "std::uint16_t");
        case ZYDIS_MNEMONIC_PSRLD: return shift("ShiftRight", "std::uint32_t");
        case ZYDIS_MNEMONIC_PSRLQ: return shift("ShiftRight", "std::uint64_t");
        case ZYDIS_MNEMONIC_PSRAW: return shift("ShiftRightArithmetic", "std::uint16_t");
        case ZYDIS_MNEMONIC_PSRAD: return shift("ShiftRightArithmetic", "std::uint32_t");
        case ZYDIS_MNEMONIC_PSLLDQ: return std::format("rx::ByteShiftLeft({}, {})", a, imm);
        case ZYDIS_MNEMONIC_PSRLDQ: return std::format("rx::ByteShiftRight({}, {})", a, imm);
        case ZYDIS_MNEMONIC_PACKSSWB: return std::format("rx::Pack<std::int16_t, std::int8_t>({}, {})", a, b);
        case ZYDIS_MNEMONIC_PACKSSDW: return std::format("rx::Pack<std::int32_t, std::int16_t>({}, {})", a, b);
        case ZYDIS_MNEMONIC_PACKUSWB: return std::format("rx::Pack<std::int16_t, std::uint8_t>({}, {})", a, b);
        case ZYDIS_MNEMONIC_PACKUSDW: return std::format("rx::Pack<std::int32_t, std::uint16_t>({}, {})", a, b);
        case ZYDIS_MNEMONIC_PMOVZXBW: return std::format("rx::Extend<std::uint8_t, std::uint16_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVZXBD: return std::format("rx::Extend<std::uint8_t, std::uint32_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVZXBQ: return std::format("rx::Extend<std::uint8_t, std::uint64_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVZXWD: return std::format("rx::Extend<std::uint16_t, std::uint32_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVZXWQ: return std::format("rx::Extend<std::uint16_t, std::uint64_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVZXDQ: return std::format("rx::Extend<std::uint32_t, std::uint64_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVSXBW: return std::format("rx::Extend<std::int8_t, std::int16_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVSXBD: return std::format("rx::Extend<std::int8_t, std::int32_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVSXBQ: return std::format("rx::Extend<std::int8_t, std::int64_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVSXWD: return std::format("rx::Extend<std::int16_t, std::int32_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVSXWQ: return std::format("rx::Extend<std::int16_t, std::int64_t>({})", b);
        case ZYDIS_MNEMONIC_PMOVSXDQ: return std::format("rx::Extend<std::int32_t, std::int64_t>({})", b);
        case ZYDIS_MNEMONIC_BLENDPS: return std::format("rx::Blend<std::uint32_t>({}, {}, {})", a, b, (imm >> (4 * in.half)) & 0xF);
        case ZYDIS_MNEMONIC_BLENDPD: return std::format("rx::Blend<std::uint64_t>({}, {}, {})", a, b, (imm >> (2 * in.half)) & 3);
        case ZYDIS_MNEMONIC_PBLENDW: return std::format("rx::Blend<std::uint16_t>({}, {}, {})", a, b, imm);
        case ZYDIS_MNEMONIC_BLENDVPS: return std::format("rx::BlendVariable<float>({}, {}, {})", a, b, in.mask);
        case ZYDIS_MNEMONIC_BLENDVPD: return std::format("rx::BlendVariable<double>({}, {}, {})", a, b, in.mask);
        case ZYDIS_MNEMONIC_PBLENDVB: return std::format("rx::BlendBytes({}, {}, {})", a, b, in.mask);
        case ZYDIS_MNEMONIC_INSERTPS: return std::format("rx::InsertFloat({}, {}, {}, {})", a, b, imm, sourceIsMemory ? "true" : "false");
        case ZYDIS_MNEMONIC_PINSRB:
        case ZYDIS_MNEMONIC_PINSRW:
        case ZYDIS_MNEMONIC_PINSRD:
        case ZYDIS_MNEMONIC_PINSRQ: {
            const unsigned lane = mnemonic == ZYDIS_MNEMONIC_PINSRB ? 8 : mnemonic == ZYDIS_MNEMONIC_PINSRW ? 16 : mnemonic == ZYDIS_MNEMONIC_PINSRQ ? 64 : 32;
            return std::format("rx::WithLane<{0}>({1}, {2}, {3})", Unsigned(lane), a, imm % (128 / lane), Read(*in.source, lane));
        }
        default:
            return {};
        }
    }

    static bool IsFlagCompare(ZydisMnemonic mnemonic) {
        return mnemonic == ZYDIS_MNEMONIC_UCOMISS || mnemonic == ZYDIS_MNEMONIC_COMISS || mnemonic == ZYDIS_MNEMONIC_UCOMISD ||
            mnemonic == ZYDIS_MNEMONIC_COMISD;
    }

    void EmitFlagCompare(const Decoded& decoded, ZydisMnemonic mnemonic) {
        const std::string type = mnemonic == ZYDIS_MNEMONIC_UCOMISS || mnemonic == ZYDIS_MNEMONIC_COMISS ? "float" : "double";
        Line(std::format("rx::CompareFlags<{0}>(flags, rx::Lane<{0}>({1}, 0), rx::Lane<{0}>({2}, 0));", type, Half(decoded.Op(0), 0), Half(decoded.Op(1), 0)));
    }

    bool EmitVectorToScalar(const Decoded& decoded, ZydisMnemonic mnemonic) {
        const auto& op0 = decoded.Op(0);
        const auto& op1 = decoded.Op(1);
        switch (mnemonic) {
        case ZYDIS_MNEMONIC_MOVSS:
        case ZYDIS_MNEMONIC_MOVSD:
            if (!IsMemory(op0) || !IsVector(op1)) return false;
            Line(std::format("rx::Store<{0}>(ea, rx::Lane<{0}>({1}, 0));", mnemonic == ZYDIS_MNEMONIC_MOVSS ? "std::uint32_t" : "std::uint64_t", Half(op1, 0)));
            return true;
        case ZYDIS_MNEMONIC_MOVD:
        case ZYDIS_MNEMONIC_MOVQ: {
            if (!IsVector(op1)) return false;
            const unsigned bits = mnemonic == ZYDIS_MNEMONIC_MOVD ? 32 : 64;
            Line(Write(op0, bits, std::format("static_cast<{}>(({}).lo)", Unsigned(bits), Half(op1, 0))));
            return true;
        }
        case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS: case ZYDIS_MNEMONIC_MOVAPD: case ZYDIS_MNEMONIC_MOVUPD:
        case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVDQU:
        case ZYDIS_MNEMONIC_MOVNTPS: case ZYDIS_MNEMONIC_MOVNTPD: case ZYDIS_MNEMONIC_MOVNTDQ:
            if (!IsMemory(op0) || !IsVector(op1)) return false;
            Line(std::format("rx::StoreVector(ea, {});", Half(op1, 0)));
            if (op1.size == 256) Line(std::format("rx::StoreVector(ea + 16, {});", Half(op1, 1)));
            return true;
        case ZYDIS_MNEMONIC_MOVHPS:
        case ZYDIS_MNEMONIC_MOVHPD:
            if (!IsMemory(op0) || !IsVector(op1)) return false;
            Line(std::format("rx::Store<std::uint64_t>(ea, ({}).hi);", Half(op1, 0)));
            return true;
        case ZYDIS_MNEMONIC_MOVLPS:
        case ZYDIS_MNEMONIC_MOVLPD:
            if (!IsMemory(op0) || !IsVector(op1)) return false;
            Line(std::format("rx::Store<std::uint64_t>(ea, ({}).lo);", Half(op1, 0)));
            return true;
        case ZYDIS_MNEMONIC_MOVNTI:
            Line(Write(op0, op0.size, Read(op1, op0.size)));
            return true;
        case ZYDIS_MNEMONIC_CVTTSS2SI:
        case ZYDIS_MNEMONIC_CVTTSD2SI:
        case ZYDIS_MNEMONIC_CVTSS2SI:
        case ZYDIS_MNEMONIC_CVTSD2SI: {
            const bool truncate = mnemonic == ZYDIS_MNEMONIC_CVTTSS2SI || mnemonic == ZYDIS_MNEMONIC_CVTTSD2SI;
            const bool single = mnemonic == ZYDIS_MNEMONIC_CVTTSS2SI || mnemonic == ZYDIS_MNEMONIC_CVTSS2SI;
            Line(Write(op0, op0.size, std::format("static_cast<{}>(rx::{}<{}>(rx::Lane<{}>({}, 0)))", Unsigned(op0.size),
                truncate ? "ConvertTruncate" : "ConvertRound", Signed(op0.size), single ? "float" : "double", Half(op1, 0))));
            return true;
        }
        case ZYDIS_MNEMONIC_PMOVMSKB:
            if (op1.size == 256) {
                Line(Write(op0, op0.size, std::format("rx::ByteMoveMask({}) | (rx::ByteMoveMask({}) << 16)", Half(op1, 0), Half(op1, 1))));
            } else {
                Line(Write(op0, op0.size, std::format("rx::ByteMoveMask({})", Half(op1, 0))));
            }
            return true;
        case ZYDIS_MNEMONIC_MOVMSKPS:
        case ZYDIS_MNEMONIC_MOVMSKPD: {
            const std::string type = mnemonic == ZYDIS_MNEMONIC_MOVMSKPS ? "float" : "double";
            if (op1.size == 256) {
                Line(Write(op0, op0.size, std::format("rx::MoveMask<{0}>({1}) | (rx::MoveMask<{0}>({2}) << {3})", type, Half(op1, 0), Half(op1, 1),
                    mnemonic == ZYDIS_MNEMONIC_MOVMSKPS ? 4 : 2)));
            } else {
                Line(Write(op0, op0.size, std::format("rx::MoveMask<{}>({})", type, Half(op1, 0))));
            }
            return true;
        }
        case ZYDIS_MNEMONIC_PEXTRB:
        case ZYDIS_MNEMONIC_PEXTRW:
        case ZYDIS_MNEMONIC_PEXTRD:
        case ZYDIS_MNEMONIC_PEXTRQ:
        case ZYDIS_MNEMONIC_EXTRACTPS: {
            const unsigned lane = mnemonic == ZYDIS_MNEMONIC_PEXTRB ? 8 : mnemonic == ZYDIS_MNEMONIC_PEXTRW ? 16 : mnemonic == ZYDIS_MNEMONIC_PEXTRQ ? 64 : 32;
            const std::string value = std::format("rx::Lane<{}>({}, {})", Unsigned(lane), Half(op1, 0), ImmediateOf(decoded.Op(2)) % (128 / lane));
            Line(Write(op0, IsMemory(op0) ? lane : op0.size, value));
            return true;
        }
        default:
            return false;
        }
    }

    static std::string FieldMask(const std::string& length) {
        return std::format("({0} == 0 ? ~std::uint64_t{{0}} : (std::uint64_t{{1}} << {0}) - 1)", length);
    }

    bool EmitBitField(const Decoded& decoded, ZydisMnemonic mnemonic, int d) {
        const bool insert = mnemonic == ZYDIS_MNEMONIC_INSERTQ;
        const auto& op1 = decoded.Op(1);
        std::string length;
        std::string index;
        std::string source = "rx::V128{0, 0}";
        if (op1.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            if (insert || decoded.Visible() != 3) return false;
            length = std::to_string(ImmediateOf(op1) & 63);
            index = std::to_string(ImmediateOf(decoded.Op(2)) & 63);
        } else {
            if (!IsVector(op1)) return false;
            source = Half(op1, 0);
            if (decoded.Visible() == 4 && insert) {
                length = std::to_string(ImmediateOf(decoded.Op(2)) & 63);
                index = std::to_string(ImmediateOf(decoded.Op(3)) & 63);
            } else if (decoded.Visible() == 2) {
                const std::string fields = insert ? "s.hi" : "s.lo";
                length = std::format("static_cast<unsigned>({} & 63)", fields);
                index = std::format("static_cast<unsigned>(({} >> 8) & 63)", fields);
            } else {
                return false;
            }
        }
        const std::string result = insert
            ? std::format("rx::V128{{(v{0}.lo & ~(m << i)) | ((s.lo & m) << i), v{0}.hi}}", d)
            : std::format("rx::V128{{(v{0}.lo >> i) & m, v{0}.hi}}", d);
        Line(std::format("{{ const rx::V128 s = {0}; const unsigned l = {1}; const unsigned i = {2}; const std::uint64_t m = {3}; v{4} = {5}; }}", source, length, index,
            FieldMask("l"), d, result));
        return true;
    }

    bool EmitVector(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        const auto& op0 = decoded.Op(0);
        if (!IsVector(op0)) return EmitVectorToScalar(decoded, mnemonic);
        const int d = VectorIndex(op0.reg.value);
        if (mnemonic == ZYDIS_MNEMONIC_INSERTQ || mnemonic == ZYDIS_MNEMONIC_EXTRQ) return EmitBitField(decoded, mnemonic, d);
        if (IsFlagCompare(mnemonic)) {
            EmitFlagCompare(decoded, mnemonic);
            return true;
        }
        if (mnemonic == ZYDIS_MNEMONIC_PTEST) {
            Line(std::format("rx::TestFlags(flags, v{}, {});", d, Half(decoded.Op(1), 0)));
            return true;
        }
        LaneInputs in;
        in.a = std::format("v{}", d);
        const auto& source = decoded.Op(1);
        if (source.type != ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            in.source = &source;
            in.b = Half(source, 0);
            in.count = std::format("({}).lo", in.b);
        }
        const auto& last = decoded.Op(decoded.Visible() - 1);
        if (last.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            in.imm = ImmediateOf(last);
            in.count = std::to_string(in.imm);
        }
        in.mask = "v0";
        const std::string expression = LaneExpression(mnemonic, in);
        if (expression.empty()) return false;
        Line(std::format("v{} = {};", d, expression));
        return true;
    }

    static ZydisMnemonic LegacyMnemonic(ZydisMnemonic mnemonic) {
        static const auto table = [] {
            std::unordered_map<std::string, ZydisMnemonic> names;
            for (int value = 0; value <= ZYDIS_MNEMONIC_MAX_VALUE; ++value) {
                const auto current = static_cast<ZydisMnemonic>(value);
                if (const char* name = ZydisMnemonicGetString(current)) names.emplace(name, current);
            }
            return names;
        }();
        const std::string_view name = ZydisMnemonicGetString(mnemonic);
        if (name.size() < 2 || name[0] != 'v') return ZYDIS_MNEMONIC_INVALID;
        const auto found = table.find(std::string(name.substr(1)));
        return found == table.end() ? ZYDIS_MNEMONIC_INVALID : found->second;
    }

    void WriteVector(int index, const std::string& low, const std::string& high) {
        Line(std::format("{{ const rx::V128 low = {}; const rx::V128 high = {}; v{} = low; h{} = high; }}", low, high.empty() ? "rx::V128{0, 0}" : high, index, index));
    }

    void WriteVector(int index, const std::string& pair) {
        Line(std::format("{{ const rx::V256 pair = {}; v{} = pair.low; h{} = pair.high; }}", pair, index, index));
    }

    bool EmitFusedMultiply(const Decoded& decoded) {
        const std::string_view name = ZydisMnemonicGetString(decoded.instruction.mnemonic);
        if (!name.starts_with("vfm") && !name.starts_with("vfnm")) return false;
        const std::string_view suffix = name.substr(name.size() - 2);
        const std::string_view order = name.substr(name.size() - 5, 3);
        const std::string_view kind = name.substr(1, name.size() - 6);
        if (suffix != "ps" && suffix != "pd" && suffix != "ss" && suffix != "sd") return false;
        const std::string type = suffix[1] == 's' ? "float" : "double";
        const bool packed = suffix[0] == 'p';
        std::string product;
        std::string addend;
        if (order == "132") {
            product = "d, z";
            addend = "y";
        } else if (order == "213") {
            product = "y, d";
            addend = "z";
        } else if (order == "231") {
            product = "y, z";
            addend = "d";
        } else {
            return false;
        }
        std::string body;
        if (kind == "fmadd") body = std::format("std::fma({}, {})", product, addend);
        else if (kind == "fmsub") body = std::format("std::fma({}, -{})", product, addend);
        else if (kind == "fnmadd") body = std::format("std::fma(-{}, {})", product, addend);
        else if (kind == "fnmsub") body = std::format("std::fma(-{}, -{})", product, addend);
        else if (kind == "fmaddsub") body = std::format("(index & 1) != 0 ? std::fma({0}, {1}) : std::fma({0}, -{1})", product, addend);
        else if (kind == "fmsubadd") body = std::format("(index & 1) != 0 ? std::fma({0}, -{1}) : std::fma({0}, {1})", product, addend);
        else return false;
        const auto& destination = decoded.Op(0);
        const int d = VectorIndex(destination.reg.value);
        const auto expression = [&](unsigned half) {
            const std::string lambda = std::format("[]({0} d, {0} y, {0} z, int index) {{ static_cast<void>(index); return static_cast<{0}>({1}); }}", type, body);
            const std::string x = Half(destination, half);
            const std::string y = Half(decoded.Op(1), half);
            const std::string z = Half(decoded.Op(2), half);
            if (packed) return std::format("rx::Map3<{}>({}, {}, {}, {})", type, x, y, z, lambda);
            return std::format("rx::WithLane<{0}>({1}, 0, ({2})(rx::Lane<{0}>({1}, 0), rx::Lane<{0}>({3}, 0), rx::Lane<{0}>({4}, 0), 0))", type, x, lambda, y, z);
        };
        WriteVector(d, expression(0), destination.size == 256 ? expression(1) : std::string{});
        return true;
    }

    bool EmitAvxVector(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        const auto& op0 = decoded.Op(0);
        const int d = VectorIndex(op0.reg.value);
        const bool wide = op0.size == 256;
        std::vector<unsigned> registers;
        unsigned imm = 0;
        for (unsigned index = 0; index < decoded.Visible(); ++index) {
            if (decoded.Op(index).type == ZYDIS_OPERAND_TYPE_IMMEDIATE) imm = ImmediateOf(decoded.Op(index));
            else registers.push_back(index);
        }
        const auto half = [&](unsigned operand, unsigned part) { return Half(decoded.Op(registers.at(operand)), part); };
        switch (mnemonic) {
        case ZYDIS_MNEMONIC_VPTEST:
            if (wide) Line(std::format("rx::TestFlags(flags, {}, {}, {}, {});", half(0, 0), half(1, 0), half(0, 1), half(1, 1)));
            else Line(std::format("rx::TestFlags(flags, {}, {});", half(0, 0), half(1, 0)));
            return true;
        case ZYDIS_MNEMONIC_VTESTPS:
        case ZYDIS_MNEMONIC_VTESTPD: {
            const std::string type = mnemonic == ZYDIS_MNEMONIC_VTESTPS ? "float" : "double";
            const auto sign = [&](unsigned operand, unsigned part) { return std::format("rx::SignBits<{}>({})", type, half(operand, part)); };
            if (wide) Line(std::format("rx::TestFlags(flags, {}, {}, {}, {});", sign(0, 0), sign(1, 0), sign(0, 1), sign(1, 1)));
            else Line(std::format("rx::TestFlags(flags, {}, {});", sign(0, 0), sign(1, 0)));
            return true;
        }
        case ZYDIS_MNEMONIC_VBROADCASTSS:
        case ZYDIS_MNEMONIC_VPBROADCASTB:
        case ZYDIS_MNEMONIC_VPBROADCASTW:
        case ZYDIS_MNEMONIC_VPBROADCASTD:
        case ZYDIS_MNEMONIC_VBROADCASTSD:
        case ZYDIS_MNEMONIC_VPBROADCASTQ: {
            const unsigned lane = mnemonic == ZYDIS_MNEMONIC_VPBROADCASTB ? 8 : mnemonic == ZYDIS_MNEMONIC_VPBROADCASTW ? 16
                : (mnemonic == ZYDIS_MNEMONIC_VBROADCASTSD || mnemonic == ZYDIS_MNEMONIC_VPBROADCASTQ) ? 64 : 32;
            const auto& source = decoded.Op(registers.at(1));
            const std::string value = IsMemory(source) ? std::format("rx::Load<{}>(ea)", Unsigned(lane)) : std::format("rx::Lane<{}>({}, 0)", Unsigned(lane), half(1, 0));
            Line(std::format("{{ const rx::V128 value = rx::Broadcast<{}>({}); v{} = value; h{} = {}; }}", Unsigned(lane), value, d, d, wide ? "value" : "rx::V128{0, 0}"));
            return true;
        }
        case ZYDIS_MNEMONIC_VBROADCASTF128:
        case ZYDIS_MNEMONIC_VBROADCASTI128:
            Line(std::format("{{ const rx::V128 value = rx::LoadVector(ea); v{} = value; h{} = value; }}", d, d));
            return true;
        case ZYDIS_MNEMONIC_VINSERTF128:
        case ZYDIS_MNEMONIC_VINSERTI128:
            if ((imm & 1) != 0) WriteVector(d, half(1, 0), half(2, 0));
            else WriteVector(d, half(2, 0), half(1, 1));
            return true;
        case ZYDIS_MNEMONIC_VEXTRACTF128:
        case ZYDIS_MNEMONIC_VEXTRACTI128:
            WriteVector(d, half(1, (imm & 1) != 0 ? 1 : 0), {});
            return true;
        case ZYDIS_MNEMONIC_VPERM2F128:
        case ZYDIS_MNEMONIC_VPERM2I128:
            WriteVector(d, std::format("rx::Permute2x128({}, {}, {}, {}, {})", half(1, 0), half(1, 1), half(2, 0), half(2, 1), imm));
            return true;
        case ZYDIS_MNEMONIC_VPERMQ:
        case ZYDIS_MNEMONIC_VPERMPD:
            WriteVector(d, std::format("rx::Permute4x64({}, {}, {})", half(1, 0), half(1, 1), imm));
            return true;
        case ZYDIS_MNEMONIC_VPERMD:
        case ZYDIS_MNEMONIC_VPERMPS:
            WriteVector(d, std::format("rx::Permute8x32({}, {}, {}, {})", half(2, 0), half(2, 1), half(1, 0), half(1, 1)));
            return true;
        case ZYDIS_MNEMONIC_VPERMILPS:
        case ZYDIS_MNEMONIC_VPERMILPD: {
            const bool single = mnemonic == ZYDIS_MNEMONIC_VPERMILPS;
            const bool immediate = registers.size() == 2;
            const auto part = [&](unsigned which) {
                if (immediate && single) return std::format("rx::Shuffle32({}, {})", half(1, which), imm);
                if (immediate) return std::format("rx::ShuffleDouble({0}, {0}, {1})", half(1, which), (imm >> (2 * which)) & 3);
                return std::format("rx::PermuteVariable{}({}, {})", single ? 32 : 64, half(1, which), half(2, which));
            };
            WriteVector(d, part(0), wide ? part(1) : std::string{});
            return true;
        }
        case ZYDIS_MNEMONIC_VPBLENDD: {
            const auto part = [&](unsigned which) { return std::format("rx::Blend<std::uint32_t>({}, {}, {})", half(1, which), half(2, which), (imm >> (4 * which)) & 0xF); };
            WriteVector(d, part(0), wide ? part(1) : std::string{});
            return true;
        }
        case ZYDIS_MNEMONIC_VPSLLVD: case ZYDIS_MNEMONIC_VPSLLVQ:
        case ZYDIS_MNEMONIC_VPSRLVD: case ZYDIS_MNEMONIC_VPSRLVQ:
        case ZYDIS_MNEMONIC_VPSRAVD: {
            const bool quad = mnemonic == ZYDIS_MNEMONIC_VPSLLVQ || mnemonic == ZYDIS_MNEMONIC_VPSRLVQ;
            const unsigned bits = quad ? 64 : 32;
            std::string body;
            if (mnemonic == ZYDIS_MNEMONIC_VPSLLVD || mnemonic == ZYDIS_MNEMONIC_VPSLLVQ) body = std::format("b >= {} ? 0 : a << b", bits);
            else if (mnemonic == ZYDIS_MNEMONIC_VPSRAVD) body = "static_cast<std::uint32_t>(static_cast<std::int32_t>(a) >> (b >= 32 ? 31 : b))";
            else body = std::format("b >= {} ? 0 : a >> b", bits);
            const auto part = [&](unsigned which) {
                return std::format("rx::Map<{0}>({1}, {2}, []({0} a, {0} b) {{ return static_cast<{0}>({3}); }})", Unsigned(bits), half(1, which), half(2, which), body);
            };
            WriteVector(d, part(0), wide ? part(1) : std::string{});
            return true;
        }
        case ZYDIS_MNEMONIC_VMASKMOVPS: case ZYDIS_MNEMONIC_VMASKMOVPD:
        case ZYDIS_MNEMONIC_VPMASKMOVD: case ZYDIS_MNEMONIC_VPMASKMOVQ: {
            const bool quad = mnemonic == ZYDIS_MNEMONIC_VMASKMOVPD || mnemonic == ZYDIS_MNEMONIC_VPMASKMOVQ;
            const std::string type = quad ? "std::uint64_t" : "std::uint32_t";
            const auto part = [&](unsigned which) { return std::format("rx::MaskedLoad<{}>(ea + {}, {})", type, 16 * which, half(1, which)); };
            WriteVector(d, part(0), wide ? part(1) : std::string{});
            return true;
        }
        case ZYDIS_MNEMONIC_VCVTPH2PS:
            WriteVector(d, std::format("rx::HalvesToFloats({}, 0)", half(1, 0)), wide ? std::format("rx::HalvesToFloats({}, 4)", half(1, 0)) : std::string{});
            return true;
        case ZYDIS_MNEMONIC_VCVTPS2PH: {
            const auto& source = decoded.Op(registers.at(1));
            const std::string high = source.size == 256 ? std::format("rx::FloatsToHalves({}, {})", Half(source, 1), imm) : "0";
            WriteVector(d, std::format("rx::V128{{rx::FloatsToHalves({}, {}), {}}}", Half(source, 0), imm, high), {});
            return true;
        }
        case ZYDIS_MNEMONIC_VZEROUPPER:
        case ZYDIS_MNEMONIC_VZEROALL:
            return false;
        default:
            break;
        }
        if (EmitFusedMultiply(decoded)) return true;
        const ZydisMnemonic legacy = LegacyMnemonic(mnemonic);
        if (legacy == ZYDIS_MNEMONIC_INVALID || registers.size() < 2 || registers.size() > 4) return false;
        if (IsFlagCompare(legacy)) {
            EmitFlagCompare(decoded, legacy);
            return true;
        }
        const unsigned first = registers[1];
        const unsigned second = registers.size() >= 3 ? registers[2] : registers[1];
        const auto& source = decoded.Op(second);
        const bool hasImmediate = decoded.Op(decoded.Visible() - 1).type == ZYDIS_OPERAND_TYPE_IMMEDIATE;
        const std::string count = hasImmediate ? std::to_string(imm) : std::format("({}).lo", Half(source, 0));
        const auto inputs = [&](unsigned part) {
            LaneInputs in;
            in.a = Half(decoded.Op(first), part);
            in.b = Half(source, part);
            in.source = &source;
            in.imm = imm;
            in.half = part;
            in.count = count;
            if (registers.size() == 4) in.mask = Half(decoded.Op(registers[3]), part);
            return in;
        };
        unsigned widening = 0;
        switch (legacy) {
        case ZYDIS_MNEMONIC_PMOVZXBW: case ZYDIS_MNEMONIC_PMOVSXBW: case ZYDIS_MNEMONIC_PMOVZXWD: case ZYDIS_MNEMONIC_PMOVSXWD:
        case ZYDIS_MNEMONIC_PMOVZXDQ: case ZYDIS_MNEMONIC_PMOVSXDQ: case ZYDIS_MNEMONIC_CVTPS2PD: case ZYDIS_MNEMONIC_CVTDQ2PD:
            widening = 8;
            break;
        case ZYDIS_MNEMONIC_PMOVZXBD: case ZYDIS_MNEMONIC_PMOVSXBD: case ZYDIS_MNEMONIC_PMOVZXWQ: case ZYDIS_MNEMONIC_PMOVSXWQ:
            widening = 4;
            break;
        case ZYDIS_MNEMONIC_PMOVZXBQ: case ZYDIS_MNEMONIC_PMOVSXBQ:
            widening = 2;
            break;
        default:
            break;
        }
        const bool narrowing = (legacy == ZYDIS_MNEMONIC_CVTPD2PS || legacy == ZYDIS_MNEMONIC_CVTPD2DQ || legacy == ZYDIS_MNEMONIC_CVTTPD2DQ) && source.size == 256;
        const std::string low = LaneExpression(legacy, inputs(0));
        if (low.empty()) return false;
        if (narrowing) {
            WriteVector(d, std::format("rx::V128{{({}).lo, ({}).lo}}", low, LaneExpression(legacy, inputs(1))), {});
            return true;
        }
        if (!wide) {
            WriteVector(d, low, {});
            return true;
        }
        LaneInputs upper = inputs(1);
        if (widening != 0) {
            upper = inputs(0);
            upper.b = std::format("rx::ByteShiftRight({}, {})", Half(source, 0), widening);
        }
        WriteVector(d, low, LaneExpression(legacy, upper));
        return true;
    }

    bool EmitAvxToScalar(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        const auto& op0 = decoded.Op(0);
        switch (mnemonic) {
        case ZYDIS_MNEMONIC_VEXTRACTF128:
        case ZYDIS_MNEMONIC_VEXTRACTI128:
            Line(std::format("rx::StoreVector(ea, {});", Half(decoded.Op(1), (ImmediateOf(decoded.Op(2)) & 1) != 0 ? 1 : 0)));
            return true;
        case ZYDIS_MNEMONIC_VMASKMOVPS: case ZYDIS_MNEMONIC_VMASKMOVPD:
        case ZYDIS_MNEMONIC_VPMASKMOVD: case ZYDIS_MNEMONIC_VPMASKMOVQ: {
            const bool quad = mnemonic == ZYDIS_MNEMONIC_VMASKMOVPD || mnemonic == ZYDIS_MNEMONIC_VPMASKMOVQ;
            const std::string type = quad ? "std::uint64_t" : "std::uint32_t";
            Line(std::format("rx::MaskedStore<{}>(ea, {}, {});", type, Half(decoded.Op(1), 0), Half(decoded.Op(2), 0)));
            if (decoded.Op(2).size == 256) Line(std::format("rx::MaskedStore<{}>(ea + 16, {}, {});", type, Half(decoded.Op(1), 1), Half(decoded.Op(2), 1)));
            return true;
        }
        case ZYDIS_MNEMONIC_VCVTPS2PH: {
            const auto& source = decoded.Op(1);
            const unsigned control = ImmediateOf(decoded.Op(2));
            Line(std::format("rx::Store<std::uint64_t>(ea, rx::FloatsToHalves({}, {}));", Half(source, 0), control));
            if (source.size == 256) Line(std::format("rx::Store<std::uint64_t>(ea + 8, rx::FloatsToHalves({}, {}));", Half(source, 1), control));
            return true;
        }
        default:
            break;
        }
        static_cast<void>(op0);
        const ZydisMnemonic legacy = LegacyMnemonic(mnemonic);
        if (legacy == ZYDIS_MNEMONIC_INVALID) return false;
        return EmitVectorToScalar(decoded, legacy);
    }

    bool EmitBmi(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        const auto& op0 = decoded.Op(0);
        const unsigned w = op0.size;
        const std::string type = Unsigned(w);
        const auto result = [&](std::string_view value, std::string_view flagLines) {
            Line(std::format("{{ const {0} result = static_cast<{0}>({1}); {2} {3} }}", type, value, flagLines, Write(op0, w, "result")));
        };
        const std::string sign = std::format("flags.sf = (result >> {}) != 0; flags.zf = result == 0;", w - 1);
        switch (mnemonic) {
        case ZYDIS_MNEMONIC_ANDN:
            result(std::format("~{} & {}", Read(decoded.Op(1), w), Read(decoded.Op(2), w)), sign + " flags.cf = flags.of = false;");
            return true;
        case ZYDIS_MNEMONIC_BEXTR:
            result(std::format("rx::BitExtract<{}>({}, static_cast<std::uint8_t>({}), static_cast<std::uint8_t>({} >> 8))", type, Read(decoded.Op(1), w),
                Read(decoded.Op(2), w), Read(decoded.Op(2), w)), "flags.zf = result == 0; flags.cf = flags.of = false;");
            return true;
        case ZYDIS_MNEMONIC_BLSI:
            Line(std::format("{{ const {0} source = {1}; const {0} result = static_cast<{0}>(source & (0 - source)); {2} flags.cf = source != 0; flags.of = false; {3} }}",
                type, Read(decoded.Op(1), w), sign, Write(op0, w, "result")));
            return true;
        case ZYDIS_MNEMONIC_BLSMSK:
            Line(std::format("{{ const {0} source = {1}; const {0} result = static_cast<{0}>(source ^ (source - 1)); {2} flags.cf = source == 0; flags.of = false; {3} }}",
                type, Read(decoded.Op(1), w), sign, Write(op0, w, "result")));
            return true;
        case ZYDIS_MNEMONIC_BLSR:
            Line(std::format("{{ const {0} source = {1}; const {0} result = static_cast<{0}>(source & (source - 1)); {2} flags.cf = source == 0; flags.of = false; {3} }}",
                type, Read(decoded.Op(1), w), sign, Write(op0, w, "result")));
            return true;
        case ZYDIS_MNEMONIC_BZHI:
            Line(std::format("{{ const unsigned index = static_cast<std::uint8_t>({1}); const {0} result = rx::ZeroHighBits<{0}>({2}, index); {3} flags.cf = index > {4}; "
                             "flags.of = false; {5} }}",
                type, Read(decoded.Op(2), w), Read(decoded.Op(1), w), sign, w - 1, Write(op0, w, "result")));
            return true;
        case ZYDIS_MNEMONIC_MULX:
            Line(std::format("{{ rx::Flags unused; const auto product = rx::Mul<{0}>(unused, static_cast<{0}>(r2), {1}); {2} {3} }}", type, Read(decoded.Op(2), w),
                Write(decoded.Op(1), w, "product.low"), Write(op0, w, "product.high")));
            return true;
        case ZYDIS_MNEMONIC_PDEP:
            Line(Write(op0, w, std::format("rx::Deposit<{}>({}, {})", type, Read(decoded.Op(1), w), Read(decoded.Op(2), w))));
            return true;
        case ZYDIS_MNEMONIC_PEXT:
            Line(Write(op0, w, std::format("rx::Extract<{}>({}, {})", type, Read(decoded.Op(1), w), Read(decoded.Op(2), w))));
            return true;
        case ZYDIS_MNEMONIC_RORX:
            Line(Write(op0, w, std::format("rx::RotateRight<{}>({}, {})", type, Read(decoded.Op(1), w), ImmediateOf(decoded.Op(2)))));
            return true;
        case ZYDIS_MNEMONIC_SHLX:
            Line(Write(op0, w, std::format("static_cast<{0}>({1} << ({2} & {3}))", type, Read(decoded.Op(1), w), Read(decoded.Op(2), w), w - 1)));
            return true;
        case ZYDIS_MNEMONIC_SHRX:
            Line(Write(op0, w, std::format("static_cast<{0}>({1} >> ({2} & {3}))", type, Read(decoded.Op(1), w), Read(decoded.Op(2), w), w - 1)));
            return true;
        case ZYDIS_MNEMONIC_SARX:
            Line(Write(op0, w, std::format("static_cast<{0}>(static_cast<{1}>({2}) >> ({3} & {4}))", type, Signed(w), Read(decoded.Op(1), w), Read(decoded.Op(2), w), w - 1)));
            return true;
        default:
            return false;
        }
    }

    bool EmitAvx(const Decoded& decoded) {
        const auto mnemonic = decoded.instruction.mnemonic;
        if (mnemonic == ZYDIS_MNEMONIC_VZEROUPPER || mnemonic == ZYDIS_MNEMONIC_VZEROALL) {
            std::string text;
            for (int index = 0; index < 16; ++index) {
                text += std::format("h{} = rx::V128{{0, 0}}; ", index);
                if (mnemonic == ZYDIS_MNEMONIC_VZEROALL) text += std::format("v{} = rx::V128{{0, 0}}; ", index);
            }
            Line(text);
            return true;
        }
        if (mnemonic == ZYDIS_MNEMONIC_VSTMXCSR) {
            Line("rx::Store<std::uint32_t>(ea, ctx->mxcsr);");
            return true;
        }
        if (mnemonic == ZYDIS_MNEMONIC_VLDMXCSR) {
            Line("ctx->mxcsr = rx::Load<std::uint32_t>(ea);");
            return true;
        }
        const auto& op0 = decoded.Op(0);
        if (IsGpr(op0) && EmitBmi(decoded)) return true;
        if (IsVector(op0)) return EmitAvxVector(decoded);
        return EmitAvxToScalar(decoded);
    }

    const ElfImage& image_;
    const std::vector<std::uint64_t>& starts_;
    const ImageSymbol& function_;
    TranslationReport& report_;
    const JumpImports& jumps_;
    std::size_t instructionCount_ = 0;
    std::vector<std::uint64_t> labels_;
    std::uint32_t usedGpr_ = 0;
    std::uint32_t writtenGpr_ = 0;
    std::uint32_t usedVector_ = 0;
    std::uint32_t writtenVector_ = 0;
    std::uint32_t usedUpper_ = 0;
    std::uint32_t writtenUpper_ = 0;
    bool indirectJump_ = false;
    std::uint64_t undecodable_ = 0;
    std::ostream& out_;
    TranslationTarget target_;
    const TranslationProgress* progress_ = nullptr;
};

}

namespace {

struct LookupNames {
    std::string table = "rx_functions";
    std::string linkage = "extern \"C\" ";
    std::string lookup = "rx_lookup";
    std::string registered = "rx_module_registered";
};

void WriteLookupSource(std::ostream& source, const std::vector<ImageSymbol>& functions, const std::string& qualifier, const LookupNames& names = {}) {
    const std::string count = "sizeof(" + names.table + ") / sizeof(" + names.table + "[0])";
    source << "static const rx::FunctionEntry " << names.table << "[] = {\n";
    for (const auto& function : functions) source << "    {" << Literal(function.address) << ", " << qualifier << FunctionName(function.address) << "},\n";
    source << "};\n\n";
    source << names.linkage << "rx::GuestFunction " << names.lookup << "(std::uint64_t address) {\n";
    source << "    const std::uint64_t offset = address - rx_module_base;\n";
    source << "    std::size_t low = 0;\n";
    source << "    std::size_t high = " << count << ";\n";
    source << "    while (low < high) {\n";
    source << "        const std::size_t middle = (low + high) / 2;\n";
    source << "        if (" << names.table << "[middle].address < offset) low = middle + 1;\n";
    source << "        else high = middle;\n";
    source << "    }\n";
    source << "    if (low < " << count << " && " << names.table << "[low].address == offset) return " << names.table << "[low].function;\n";
    source << "    return nullptr;\n";
    source << "}\n\n";
    source << "static const bool " << names.registered << " = (rx::RegisterGuestModule(&" << names.lookup << ", &rx_module_base), true);\n";
}

const LookupNames EntryLookup{"rx_entries", "static ", "rx_entry_lookup", "rx_entries_registered"};

std::string PartName(std::size_t index) {
    char name[32];
    std::snprintf(name, sizeof(name), "Part%04zu.cpp", index);
    return name;
}

std::string EntryFileName(std::size_t index) {
    return std::format("Entries{:04}.cpp", index);
}

bool IsNumberedSource(const std::string& name, std::string_view prefix) {
    return name.starts_with(prefix) && name.ends_with(".cpp") && name.size() > prefix.size() + 4 &&
        std::all_of(name.begin() + static_cast<std::ptrdiff_t>(prefix.size()), name.end() - 4,
                    [](char character) { return character >= '0' && character <= '9'; });
}

const ImageSymbol* FunctionCovering(const std::vector<ImageSymbol>& functions, std::uint64_t address) {
    auto next = std::upper_bound(functions.begin(), functions.end(), address,
                                 [](std::uint64_t value, const ImageSymbol& symbol) { return value < symbol.address; });
    if (next == functions.begin()) return nullptr;
    --next;
    return address - next->address < std::max<std::uint64_t>(next->size, 1) ? &*next : nullptr;
}

class EntryScanner {
public:
    explicit EntryScanner(const ElfImage& image) : image_(image) {
        ZydisDecoderInit(&decoder_, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    }

    bool LooksLikeCode(std::uint64_t address) const {
        const auto bytes = image_.Bytes(address, ZYDIS_MAX_INSTRUCTION_LENGTH);
        if (bytes.size() >= 2 && bytes[0] == 0 && bytes[1] == 0) return false;
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        return ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder_, bytes.data(), bytes.size(), &instruction, operands)) &&
            instruction.mnemonic != ZYDIS_MNEMONIC_INT3;
    }

    bool IsImportStub(std::uint64_t address) const {
        const auto bytes = image_.Bytes(address, 2 * ZYDIS_MAX_INSTRUCTION_LENGTH);
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        std::size_t offset = 0;
        for (int step = 0; step < 2; ++step) {
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder_, bytes.data() + offset, bytes.size() - offset, &instruction, operands))) return false;
            if (instruction.mnemonic != ZYDIS_MNEMONIC_ENDBR64) break;
            offset += instruction.length;
        }
        return instruction.mnemonic == ZYDIS_MNEMONIC_JMP && operands[0].type == ZYDIS_OPERAND_TYPE_MEMORY &&
            operands[0].mem.base == ZYDIS_REGISTER_RIP && operands[0].mem.index == ZYDIS_REGISTER_NONE;
    }

    std::uint64_t Extent(std::uint64_t address, std::uint64_t limit) const {
        const auto bytes = image_.Bytes(address, limit - address);
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        std::uint64_t furthest = address;
        for (std::uint64_t offset = 0; offset < bytes.size();) {
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder_, bytes.data() + offset, bytes.size() - offset, &instruction, operands)))
                return std::max<std::uint64_t>(offset, 1);
            const std::uint64_t current = address + offset;
            offset += instruction.length;
            const bool jump = instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR;
            if ((jump || instruction.meta.category == ZYDIS_CATEGORY_COND_BR) && operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                std::uint64_t target = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[0], current, &target)) && target < limit)
                    furthest = std::max(furthest, target);
            } else if (jump && !(operands[0].type == ZYDIS_OPERAND_TYPE_MEMORY && operands[0].mem.base == ZYDIS_REGISTER_RIP)) {
                return bytes.size();
            }
            const bool ends = jump || instruction.mnemonic == ZYDIS_MNEMONIC_RET || instruction.mnemonic == ZYDIS_MNEMONIC_UD2 ||
                instruction.mnemonic == ZYDIS_MNEMONIC_HLT || instruction.mnemonic == ZYDIS_MNEMONIC_INT3;
            if (ends && address + offset > furthest) return offset;
        }
        return bytes.size();
    }

    template <typename Transfer, typename Pointer>
    void Scan(const ImageSymbol& function, Transfer&& transfer, Pointer&& pointer) const {
        const auto bytes = image_.Bytes(function.address, function.size);
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        for (std::uint64_t offset = 0; offset < bytes.size();) {
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder_, bytes.data() + offset, bytes.size() - offset, &instruction, operands))) return;
            const std::uint64_t address = function.address + offset;
            offset += instruction.length;
            std::uint64_t target = 0;
            const bool call = instruction.meta.category == ZYDIS_CATEGORY_CALL;
            if ((call || instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR || instruction.meta.category == ZYDIS_CATEGORY_COND_BR) &&
                operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[0], address, &target)) &&
                    (call || target < function.address || target - function.address >= function.size))
                    transfer(target);
            } else if (instruction.mnemonic == ZYDIS_MNEMONIC_LEA && operands[1].mem.base == ZYDIS_REGISTER_RIP) {
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[1], address, &target))) pointer(target);
            }
        }
    }

private:
    const ElfImage& image_;
    ZydisDecoder decoder_;
};

std::vector<std::uint64_t> FunctionStarts(const std::vector<ImageSymbol>& functions) {
    std::vector<std::uint64_t> starts;
    starts.reserve(functions.size());
    for (const auto& function : functions) starts.push_back(function.address);
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    return starts;
}

}

std::vector<ImageSymbol> DiscoverFunctions(const ElfImage& image, std::vector<ImageSymbol> functions, const TranslationProgress& progress) {
    std::sort(functions.begin(), functions.end(), [](const ImageSymbol& left, const ImageSymbol& right) { return left.address < right.address; });
    const auto covered = [&](std::uint64_t address) {
        auto next = std::upper_bound(functions.begin(), functions.end(), address, [](std::uint64_t value, const ImageSymbol& symbol) { return value < symbol.address; });
        if (next == functions.begin()) return false;
        --next;
        return address >= next->address && address - next->address < std::max<std::uint64_t>(next->size, 1);
    };
    const auto segmentEnd = [&](std::uint64_t address) {
        for (const auto& segment : image.Segments()) {
            if (segment.executable && address >= segment.address && address - segment.address < segment.size) return segment.address + segment.size;
        }
        return std::uint64_t{0};
    };
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    std::vector<ImageSymbol> pending = functions;
    std::size_t scannedFunctions = 0;
    std::uint64_t scannedInstructions = 0;
    while (!pending.empty()) {
        std::vector<std::uint64_t> found;
        for (const auto& function : pending) {
            ++scannedFunctions;
            const auto bytes = image.Bytes(function.address, function.size);
            ZydisDecodedInstruction instruction;
            ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
            for (std::uint64_t offset = 0; offset < bytes.size();) {
                if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, bytes.data() + offset, bytes.size() - offset, &instruction, operands))) break;
                const std::uint64_t address = function.address + offset;
                offset += instruction.length;
                ++scannedInstructions;
                if (progress && scannedInstructions % 65536 == 0)
                    progress(std::format("function discovery scanned {} instructions across {} functions", scannedInstructions, scannedFunctions));
                const bool transfer = instruction.meta.category == ZYDIS_CATEGORY_CALL || instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR ||
                                      instruction.meta.category == ZYDIS_CATEGORY_COND_BR;
                if (!transfer || operands[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) continue;
                std::uint64_t target = 0;
                if (ZYAN_FAILED(ZydisCalcAbsoluteAddress(&instruction, &operands[0], address, &target))) continue;
                if (segmentEnd(target) == 0 || covered(target)) continue;
                const auto head = image.Bytes(target, std::min<std::uint64_t>(ZYDIS_MAX_INSTRUCTION_LENGTH, segmentEnd(target) - target));
                ZydisDecodedInstruction first;
                ZydisDecodedOperand firstOperands[ZYDIS_MAX_OPERAND_COUNT];
                const bool stub = ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, head.data(), head.size(), &first, firstOperands)) &&
                                  first.mnemonic == ZYDIS_MNEMONIC_JMP && firstOperands[0].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                                  firstOperands[0].mem.base == ZYDIS_REGISTER_RIP;
                if (!stub) found.push_back(target);
            }
            if (progress && scannedFunctions % 1024 == 0)
                progress(std::format("function discovery scanned {} functions and {} instructions", scannedFunctions, scannedInstructions));
        }
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        std::vector<ImageSymbol> additions;
        additions.reserve(found.size());
        for (const std::uint64_t start : found) {
            if (covered(start)) continue;
            if (!additions.empty() && start >= additions.back().address && start - additions.back().address < std::max<std::uint64_t>(additions.back().size, 1))
                continue;
            const auto next = std::upper_bound(functions.begin(), functions.end(), start, [](std::uint64_t value, const ImageSymbol& symbol) { return value < symbol.address; });
            const std::uint64_t end = next == functions.end() ? segmentEnd(start) : std::min(next->address, segmentEnd(start));
            char name[32];
            std::snprintf(name, sizeof(name), "sub_%llx", static_cast<unsigned long long>(start));
            additions.push_back({name, start, end - start});
        }
        pending = additions;
        std::vector<ImageSymbol> merged;
        merged.reserve(functions.size() + additions.size());
        std::merge(std::make_move_iterator(functions.begin()), std::make_move_iterator(functions.end()),
                   std::make_move_iterator(additions.begin()), std::make_move_iterator(additions.end()), std::back_inserter(merged),
                   [](const ImageSymbol& left, const ImageSymbol& right) { return left.address < right.address; });
        functions = std::move(merged);
    }
    return functions;
}

std::vector<ImageSymbol> DiscoverEntries(const ElfImage& image, const std::vector<ImageSymbol>& functions,
                                         const std::vector<std::uint64_t>& pointers, const TranslationProgress& progress) {
    const EntryScanner scanner(image);
    const auto starts = FunctionStarts(functions);
    const auto known = [&](std::uint64_t address) { return std::binary_search(starts.begin(), starts.end(), address); };
    std::set<std::uint64_t> seen;
    std::vector<ImageSymbol> entries;
    std::vector<ImageSymbol> pending;
    const auto add = [&](std::uint64_t address) {
        if (!image.IsExecutable(address) || known(address) || seen.contains(address)) return;
        seen.insert(address);
        std::uint64_t limit = 0;
        for (const auto& segment : image.Segments())
            if (segment.executable && address >= segment.address && address - segment.address < segment.size) limit = segment.address + segment.size;
        const auto next = std::upper_bound(starts.begin(), starts.end(), address);
        if (next != starts.end()) limit = std::min(limit, *next);
        pending.push_back({std::format("sub_{:x}", address), address, scanner.Extent(address, limit)});
    };
    const auto addTransfer = [&](std::uint64_t address) {
        if (image.IsExecutable(address) && !known(address) && !seen.contains(address) && scanner.LooksLikeCode(address) && !scanner.IsImportStub(address))
            add(address);
    };
    const auto addPointer = [&](std::uint64_t address) {
        if (image.IsExecutable(address) && !known(address) && !seen.contains(address) && FunctionCovering(image.Functions(), address) == nullptr &&
            scanner.LooksLikeCode(address))
            add(address);
    };
    for (const std::uint64_t pointer : pointers) addPointer(pointer);
    std::size_t scanned = 0;
    for (const auto& function : functions) {
        scanner.Scan(function, addTransfer, addPointer);
        if (progress && ++scanned % 16384 == 0) progress(std::format("entry discovery scanned {}/{} functions", scanned, functions.size()));
    }
    while (!pending.empty()) {
        const auto batch = std::move(pending);
        pending.clear();
        for (const auto& entry : batch) scanner.Scan(entry, addTransfer, addPointer);
        entries.insert(entries.end(), batch.begin(), batch.end());
    }
    std::sort(entries.begin(), entries.end(), [](const ImageSymbol& left, const ImageSymbol& right) { return left.address < right.address; });
    return entries;
}

SplitTranslation TranslateSplit(const ElfImage& image, const std::vector<ImageSymbol>& functions, std::size_t parts, const JumpImports& jumps) {
    if (parts == 0) throw std::runtime_error("a split translation needs at least one part");
    SplitTranslation output;
    const auto starts = FunctionStarts(functions);
    std::vector<std::string> definitions;
    definitions.reserve(functions.size());
    std::size_t total = 0;
    for (const auto& function : functions) {
        std::ostringstream definition;
        FunctionEmitter emitter(image, starts, function, output.report, jumps, definition);
        emitter.Emit("");
        definitions.push_back(definition.str());
        total += definitions.back().size();
        output.report.largestFunctionSourceBytes = std::max(output.report.largestFunctionSourceBytes, definitions.back().size());
        ++output.report.functions;
    }

    std::ostringstream header;
    header << "#pragma once\n\n#include \"rx/Vector.hpp\"\n#include \"rx/Jumps.hpp\"\n\n";
    header << "extern \"C\" std::uint64_t rx_module_base;\n\n";
    header << "#pragma GCC visibility push(hidden)\n";
    header << "namespace rx_guest {\n\n";
    for (const auto& function : functions) header << "void " << FunctionName(function.address) << "(rx::GuestContext* ctx);\n";
    header << "\n}\n";
    header << "#pragma GCC visibility pop\n";
    output.files.push_back({"Module.hpp", header.str()});

    std::ostringstream module;
    module << "#include \"Module.hpp\"\n\n";
    module << "extern \"C\" std::uint64_t rx_module_base = 0;\n\n";
    WriteLookupSource(module, functions, "rx_guest::");
    output.files.push_back({"Module.cpp", module.str()});

    std::vector<std::ostringstream> sources(parts);
    for (auto& source : sources) source << "#include \"Module.hpp\"\n\nnamespace rx_guest {\n\n";
    std::size_t part = 0;
    std::size_t inPart = 0;
    std::size_t remaining = total;
    std::size_t budget = total / parts;
    for (auto& definition : definitions) {
        if (inPart != 0 && inPart + definition.size() / 2 > budget && part + 1 < parts) {
            ++part;
            inPart = 0;
            budget = remaining / (parts - part);
        }
        sources[part] << definition;
        inPart += definition.size();
        remaining -= definition.size();
        std::string().swap(definition);
    }
    for (std::size_t index = 0; index < parts; ++index) {
        sources[index] << "}\n";
        output.files.push_back({PartName(index), sources[index].str()});
    }
    for (const auto& file : output.files) {
        output.report.generatedSourceBytes += file.source.size();
        output.report.largestCompilationUnitBytes = std::max(output.report.largestCompilationUnitBytes, file.source.size());
    }
    return output;
}

namespace {

class CountingBuffer final : public std::streambuf {
public:
    std::size_t Count() const { return count_; }

protected:
    std::streamsize xsputn(const char*, std::streamsize count) override {
        if (count < 0 || static_cast<std::uintmax_t>(count) > std::numeric_limits<std::size_t>::max() - count_)
            throw std::length_error("generated translation source exceeds addressable size");
        count_ += static_cast<std::size_t>(count);
        return count;
    }

    int_type overflow(int_type character) override {
        if (traits_type::eq_int_type(character, traits_type::eof())) return traits_type::not_eof(character);
        if (count_ == std::numeric_limits<std::size_t>::max()) throw std::length_error("generated translation source exceeds addressable size");
        ++count_;
        return character;
    }

private:
    std::size_t count_ = 0;
};

void CheckStream(const std::ofstream& stream, const std::filesystem::path& path) {
    if (!stream) throw std::runtime_error("cannot write translated source " + path.filename().string());
}

std::size_t FileSize(const std::filesystem::path& path) {
    const auto fileBytes = rx::CheckedSizeToUint64(std::filesystem::file_size(path), "generated translation file size");
    if (fileBytes > std::numeric_limits<std::size_t>::max()) throw std::length_error("generated translation file exceeds addressable size");
    return static_cast<std::size_t>(fileBytes);
}

void AddSourceBytes(std::size_t bytes, std::size_t& total) {
    if (bytes > std::numeric_limits<std::size_t>::max() - total) throw std::length_error("generated translation source exceeds addressable size");
    total += bytes;
}

}

TranslationReport TranslateSplitToDirectory(const ElfImage& image, const std::vector<ImageSymbol>& functions, std::size_t parts,
                                            const JumpImports& jumps, const std::filesystem::path& directory,
                                            const TranslationProgress& progress, std::size_t targetPartBytes, const TranslationTarget& target) {
    if (parts == 0) throw std::runtime_error("a split translation needs at least one part");
    const auto starts = FunctionStarts(functions);
    const bool localDeclarations = targetPartBytes && functions.size() >= 4096;
    std::vector<std::size_t> functionSizes;
    std::vector<std::size_t> sourceSizes;
    sourceSizes.reserve(functions.size());
    functionSizes.reserve(functions.size());
    TranslationReport report;
    std::size_t total = 0;
    const auto checkpoint = [&](std::string_view operation, std::size_t done) {
        if (progress && (done == functions.size() || done % 1024 == 0)) {
            progress(std::string(operation) + " " + std::to_string(done) + "/" + std::to_string(functions.size()));
        }
    };
    for (std::size_t index = 0; index < functions.size(); ++index) {
        CountingBuffer buffer;
        std::ostream output(&buffer);
        FunctionEmitter emitter(image, starts, functions[index], report, jumps, output, target, &progress);
        const auto before = report.instructions;
        emitter.Emit("", localDeclarations);
        const auto bytes = buffer.Count();
        const auto cost = FunctionBudget(bytes, report.instructions - before, emitter.Labels(), targetPartBytes);
        AddSourceBytes(cost, total);
        functionSizes.push_back(cost);
        sourceSizes.push_back(bytes);
        report.largestFunctionSourceBytes = std::max(report.largestFunctionSourceBytes, bytes);
        ++report.functions;
        checkpoint("sized functions", index + 1);
    }
    parts = TranslationPartCount(functionSizes, targetPartBytes, parts);
    std::filesystem::create_directories(directory);
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto name = entry.path().filename().string();
        if (name == "Module.hpp" || name == "Module.cpp" || IsNumberedSource(name, "Part") || IsNumberedSource(name, "Entries"))
            std::filesystem::remove(entry.path());
    }
    std::size_t moduleBytes = 0;
    {
        const auto path = directory / "Module.hpp";
        std::ofstream header(path, std::ios::binary | std::ios::trunc);
        if (!header) throw std::runtime_error("cannot create translated source Module.hpp");
        header << "#pragma once\n\n#include \"rx/Vector.hpp\"\n#include \"rx/Jumps.hpp\"\n\n";
        header << "extern \"C\" std::uint64_t rx_module_base;\n\n";
        header << "#pragma GCC visibility push(hidden)\n";
        header << "namespace rx_guest {\n\n";
        for (const auto& function : functions) header << "void " << FunctionName(function.address) << "(rx::GuestContext* ctx);\n";
        header << "\n}\n";
        header << "#pragma GCC visibility pop\n";
        header.flush();
        CheckStream(header, path);
        header.close();
        CheckStream(header, path);
        const auto bytes = FileSize(path);
        AddSourceBytes(bytes, moduleBytes);
        report.largestCompilationUnitBytes = std::max(report.largestCompilationUnitBytes, bytes);
    }
    {
        const auto path = directory / "Module.cpp";
        std::ofstream module(path, std::ios::binary | std::ios::trunc);
        if (!module) throw std::runtime_error("cannot create translated source Module.cpp");
        module << "#include \"Module.hpp\"\n\n";
        module << "extern \"C\" std::uint64_t rx_module_base = 0;\n\n";
        WriteLookupSource(module, functions, "rx_guest::");
        module.flush();
        CheckStream(module, path);
        module.close();
        CheckStream(module, path);
        const auto bytes = FileSize(path);
        AddSourceBytes(bytes, moduleBytes);
        report.largestCompilationUnitBytes = std::max(report.largestCompilationUnitBytes, bytes);
    }
    std::size_t part = 0;
    std::size_t inPart = 0;
    std::size_t remaining = total;
    std::size_t budget = targetPartBytes ? targetPartBytes : total / parts;
    std::ofstream source;
    std::filesystem::path currentPath;
    const auto openPart = [&](std::size_t index, std::ofstream& output, std::filesystem::path& path) {
        path = directory / PartName(index);
        output.open(path, std::ios::binary | std::ios::trunc);
        if (!output) throw std::runtime_error("cannot create translated source " + path.filename().string());
        if (localDeclarations)
            output << "#include \"rx/Vector.hpp\"\n#include \"rx/Jumps.hpp\"\n#pragma GCC visibility push(hidden)\nnamespace rx_guest {\n\n";
        else
            output << "#include \"Module.hpp\"\n\nnamespace rx_guest {\n\n";
    };
    const auto closePart = [&] {
        source << "}\n";
        if (localDeclarations) source << "#pragma GCC visibility pop\n";
        source.flush();
        CheckStream(source, currentPath);
        source.close();
        CheckStream(source, currentPath);
    };
    openPart(part, source, currentPath);
    TranslationReport emittedReport;
    for (std::size_t index = 0; index < functions.size(); ++index) {
        const auto bytes = functionSizes[index];
        if (bytes > std::numeric_limits<std::size_t>::max() - inPart) throw std::length_error("translation part size overflows");
        if (StartTranslationPart(inPart, bytes, budget, part, parts)) {
            closePart();
            const auto currentBytes = FileSize(currentPath);
            report.largestCompilationUnitBytes = std::max(report.largestCompilationUnitBytes, currentBytes);
            ++part;
            inPart = 0;
            budget = targetPartBytes ? targetPartBytes : remaining / (parts - part);
            openPart(part, source, currentPath);
        }
        FunctionEmitter emitter(image, starts, functions[index], emittedReport, jumps, source, target, &progress);
        const auto before = emittedReport.instructions;
        emitter.Emit("", localDeclarations);
        auto& complexity = report.partComplexity[PartName(part)];
        complexity.instructions += emittedReport.instructions - before;
        complexity.labels += emitter.Labels();
        complexity.largestFunction = std::max(complexity.largestFunction, sourceSizes[index]);
        ++emittedReport.functions;
        CheckStream(source, currentPath);
        inPart += bytes;
        remaining -= bytes;
        checkpoint("emitted functions", index + 1);
    }
    closePart();
    auto currentBytes = FileSize(currentPath);
    report.largestCompilationUnitBytes = std::max(report.largestCompilationUnitBytes, currentBytes);
    while (++part < parts) {
        openPart(part, source, currentPath);
        closePart();
        currentBytes = FileSize(currentPath);
        report.largestCompilationUnitBytes = std::max(report.largestCompilationUnitBytes, currentBytes);
    }
    if (report.functions != emittedReport.functions || report.instructions != emittedReport.instructions ||
        report.unsupportedInstructions != emittedReport.unsupportedInstructions || report.traps != emittedReport.traps ||
        report.unsupported != emittedReport.unsupported || report.movedAreaEnds != emittedReport.movedAreaEnds)
        throw std::runtime_error("translation sizing and source emission passes produced different analysis results");
    report.generatedSourceBytes = moduleBytes;
    for (std::size_t index = 0; index < parts; ++index) {
        AddSourceBytes(FileSize(directory / PartName(index)), report.generatedSourceBytes);
    }
    return report;
}

TranslationReport TranslateEntriesToDirectory(const ElfImage& image, const std::vector<ImageSymbol>& functions,
                                              const std::vector<ImageSymbol>& entries, const JumpImports& jumps,
                                              const std::filesystem::path& directory, std::size_t targetFileBytes, const TranslationTarget& target) {
    TranslationReport report;
    const auto starts = FunctionStarts(functions);
    std::size_t next = 0;
    for (std::size_t index = 0; next < entries.size(); ++index) {
        const auto name = EntryFileName(index);
        const auto path = directory / name;
        std::ofstream source(path, std::ios::binary | std::ios::trunc);
        if (!source) throw std::runtime_error("cannot create translated source " + name);
        source << "#include \"rx/Vector.hpp\"\n#include \"rx/Jumps.hpp\"\n#pragma GCC visibility push(hidden)\nnamespace rx_guest {\n\n";
        std::vector<ImageSymbol> written;
        std::size_t fileBytes = 0;
        auto& complexity = report.partComplexity[name];
        while (next < entries.size() && (written.empty() || targetFileBytes == 0 || fileBytes < targetFileBytes)) {
            std::ostringstream definition;
            FunctionEmitter emitter(image, starts, entries[next], report, jumps, definition, target);
            const auto before = report.instructions;
            emitter.Emit("", true);
            const auto text = definition.str();
            source << text;
            AddSourceBytes(text.size(), fileBytes);
            complexity.instructions += report.instructions - before;
            complexity.labels += emitter.Labels();
            complexity.largestFunction = std::max(complexity.largestFunction, text.size());
            report.largestFunctionSourceBytes = std::max(report.largestFunctionSourceBytes, text.size());
            written.push_back(entries[next]);
            ++report.functions;
            ++next;
        }
        source << "}\n#pragma GCC visibility pop\n\n";
        WriteLookupSource(source, written, "rx_guest::", EntryLookup);
        source.flush();
        CheckStream(source, path);
        source.close();
        CheckStream(source, path);
        const auto bytes = FileSize(path);
        AddSourceBytes(bytes, report.generatedSourceBytes);
        report.largestCompilationUnitBytes = std::max(report.largestCompilationUnitBytes, bytes);
    }
    return report;
}

TranslationOutput Translate(const ElfImage& image, const std::vector<ImageSymbol>& functions, const JumpImports& jumps,
                            const std::vector<ImageSymbol>& entries, const TranslationTarget& target) {
    TranslationOutput output;
    const auto starts = FunctionStarts(functions);
    std::ostringstream source;
    source << "#include \"rx/Vector.hpp\"\n#include \"rx/Jumps.hpp\"\n\n";
    source << "extern \"C\" std::uint64_t rx_module_base = 0;\n\n";
    for (const auto& function : functions) source << "static void " << FunctionName(function.address) << "(rx::GuestContext* ctx);\n";
    source << "\n";
    for (const auto& function : functions) {
        FunctionEmitter emitter(image, starts, function, output.report, jumps, source, target);
        emitter.Emit();
        ++output.report.functions;
    }
    WriteLookupSource(source, functions, "");
    if (!entries.empty()) {
        source << "\n";
        for (const auto& entry : entries) {
            FunctionEmitter emitter(image, starts, entry, output.report, jumps, source, target);
            emitter.Emit();
            ++output.report.functions;
        }
        WriteLookupSource(source, entries, "", EntryLookup);
    }
    output.source = source.str();
    return output;
}

}
