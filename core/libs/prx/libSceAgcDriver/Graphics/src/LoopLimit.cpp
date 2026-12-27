#include "prx/libSceAgcDriver/Graphics/include/LoopLimit.hpp"
#include "BdaAbi.hpp"
#include "prx/libSceAgcDriver/Graphics/include/SpirvLoops.hpp"
#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <spirv/unified1/spirv.hpp>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace AgcDriver::Graphics {

namespace {

namespace Abi = ShaderRecompiler::BdaAbi;

constexpr std::size_t HeaderWords = 5;
constexpr std::size_t BoundWord = 3;
constexpr std::uint32_t MostRounds = 0x7fffffffu;
constexpr std::uint32_t RoundsAfterEnd = 64;

void emit(std::vector<std::uint32_t>& words, spv::Op opcode, std::initializer_list<std::uint32_t> operands) {
    words.push_back(static_cast<std::uint32_t>((operands.size() + 1u) << 16u) | static_cast<std::uint32_t>(opcode));
    words.insert(words.end(), operands);
}

struct Types {
    std::uint32_t nothing = 0;
    std::uint32_t word = 0;
    std::uint32_t boolean = 0;
    std::uint32_t pointer = 0;
    std::uint32_t report = 0;
};

std::size_t firstBlock(const std::vector<SpirvInstruction>& instructions) {
    std::uint32_t entry = 0;
    bool inside = false;
    for (std::size_t index = 0; index < instructions.size(); ++index) {
        const auto& [at, opcode, words] = instructions[index];
        if (opcode == spv::OpEntryPoint && entry == 0u && words.size() > 2u) entry = words[2];
        else if (opcode == spv::OpFunction && words.size() > 2u) inside = words[2] == entry;
        else if (opcode == spv::OpLabel && inside) return index;
    }
    return instructions.size();
}

Types typesOf(const std::vector<SpirvInstruction>& instructions, std::uint32_t faultVariable) {
    Types types;
    std::uint32_t storage = 0;
    std::unordered_map<std::uint32_t, std::uint32_t> pointees;
    for (const auto& [at, opcode, words] : instructions) {
        if (opcode == spv::OpTypeVoid) types.nothing = words[1];
        else if (opcode == spv::OpTypeInt && words.size() == 4u && words[2] == 32u && words[3] == 0u) types.word = words[1];
        else if (opcode == spv::OpTypeBool) types.boolean = words[1];
        else if (opcode == spv::OpTypeFunction && words.size() == 4u && types.word != 0u && words[2] == types.nothing && words[3] == types.word) types.report = words[1];
        else if (opcode == spv::OpTypePointer && words.size() == 4u) pointees.insert({words[1], words[3]});
        else if (opcode == spv::OpVariable && words.size() > 3u && words[2] == faultVariable) storage = words[3];
        if (opcode == spv::OpFunction) break;
    }
    for (const auto& [at, opcode, words] : instructions) {
        if (opcode == spv::OpTypePointer && words.size() == 4u && words[2] == storage && words[3] == types.word) types.pointer = words[1];
        if (opcode == spv::OpFunction) break;
    }
    return types;
}

std::unordered_set<std::uint32_t> faultMasks(const std::vector<SpirvInstruction>& instructions, std::uint32_t boolean) {
    std::unordered_set<std::uint32_t> named;
    std::unordered_set<std::uint32_t> pointers;
    std::unordered_set<std::uint32_t> masks;
    std::unordered_map<std::uint32_t, std::uint32_t> keeps;
    for (const auto& [at, opcode, words] : instructions) {
        if (opcode == spv::OpName && words.size() > 1u) named.insert(words[1]);
        else if (opcode == spv::OpTypePointer && words.size() == 4u && words[2] == spv::StorageClassPrivate && words[3] == boolean) pointers.insert(words[1]);
        else if (opcode == spv::OpVariable && words.size() == 5u && pointers.contains(words[1]) && !named.contains(words[2])) masks.insert(words[2]);
        else if (opcode == spv::OpLoad && words.size() > 3u && masks.contains(words[3])) keeps.insert({words[2], words[3]});
        else if (opcode == spv::OpLogicalOr && words.size() == 5u) {
            for (const auto operand : {words[3], words[4]}) {
                if (const auto kept = keeps.find(operand); kept != keeps.end()) keeps.insert({words[2], kept->second});
            }
        }
    }
    for (const auto& [at, opcode, words] : instructions) {
        if (opcode != spv::OpStore || words.size() < 3u) continue;
        const auto kept = keeps.find(words[2]);
        if (kept == keeps.end() || kept->second != words[1]) masks.erase(words[1]);
    }
    return masks;
}

}

std::uint32_t LoopLimit() {
    static const std::uint32_t limit = [] {
#ifdef __APPLE__
        constexpr unsigned long Default = 8192;
#else
        constexpr unsigned long Default = 0;
#endif
        const char* text = std::getenv("APS5_LOOP_LIMIT");
        return static_cast<std::uint32_t>(std::min(text != nullptr && *text != '\0' ? std::strtoul(text, nullptr, 10) : Default, 0x7fffffffUL));
    }();
    return limit;
}

std::uint32_t SharedLoopRounds(std::size_t words) {
    return static_cast<std::uint32_t>(std::clamp<std::size_t>(MostSharedLoopRounds * SharedLoopWords / std::max<std::size_t>(words, 1u), LeastSharedLoopRounds, MostSharedLoopRounds));
}

std::optional<LimitedModule> LimitLoops(std::span<const std::uint32_t> spirv, std::uint32_t limit, std::uint64_t name) {
    if (limit == 0u) return std::nullopt;
    const SpirvLoops analysis(spirv);
    if (!analysis.Valid()) return std::nullopt;
    const auto& instructions = analysis.Instructions();
    std::unordered_set<std::uint32_t> headers;
    for (const auto& loop : analysis.EntryLoops()) headers.insert(loop.header);
    auto types = typesOf(instructions, analysis.FaultVariable());
    if (types.nothing == 0u || types.word == 0u || types.boolean == 0u) return std::nullopt;
    const bool reports = analysis.FaultVariable() != 0u && types.pointer != 0u;
    std::vector<const SpirvLoop*> limited;
    std::vector<const SpirvLoop*> shared;
    for (const auto& loop : analysis.EntryLoops()) {
        if (loop.repeats == 0u || loop.exits.empty() || headers.contains(loop.merge)) continue;
        const auto effects = analysis.InLoop(loop);
        if (effects.waits || effects.atomics) shared.push_back(&loop);
        else if (reports && analysis.FollowsMemory(loop)) limited.push_back(&loop);
    }
    const auto alone = static_cast<std::uint32_t>(limited.size());
    limited.insert(limited.end(), shared.begin(), shared.end());
    if (limited.empty()) return std::nullopt;

    std::uint32_t bound = spirv[BoundWord];
    const auto next = [&] { return bound++; };
    std::vector<std::uint32_t> declarations;
    std::map<std::uint32_t, std::uint32_t> constants;
    const auto constant = [&](std::uint32_t value) {
        const auto [found, inserted] = constants.insert({value, bound});
        if (inserted) emit(declarations, spv::OpConstant, {types.word, next(), value});
        return found->second;
    };
    const auto zero = constant(0u);
    const auto one = constant(1u);
    const auto most = constant(limit);
    const auto mostShared = constant(static_cast<std::uint32_t>(std::min<std::uint64_t>(std::uint64_t{limit} * SharedLoopRounds(shared.empty() ? 0u : spirv.size()), MostRounds)));
    if (reports && types.report == 0u) {
        types.report = next();
        emit(declarations, spv::OpTypeFunction, {types.report, types.nothing, types.word});
    }

    const auto report = reports ? next() : 0u;
    std::map<std::size_t, std::vector<std::uint32_t>> inserted;
    std::unordered_map<std::uint32_t, std::uint32_t> renamed;
    std::unordered_map<std::size_t, std::uint32_t> conditions;
    const auto start = firstBlock(instructions);
    const auto masks = shared.empty() ? std::unordered_set<std::uint32_t>() : faultMasks(instructions, types.boolean);
    std::uint32_t total = 0;
    if (!shared.empty() && start < instructions.size()) {
        const auto pointer = next();
        total = next();
        emit(declarations, spv::OpTypePointer, {pointer, static_cast<std::uint32_t>(spv::StorageClassFunction), types.word});
        emit(inserted[start + 1u], spv::OpVariable, {pointer, total, static_cast<std::uint32_t>(spv::StorageClassFunction), zero});
        if (reports) {
            auto afterVariables = start + 1u;
            while (afterVariables < instructions.size() && instructions[afterVariables].opcode == spv::OpVariable) ++afterVariables;
            const auto rounds = static_cast<std::uint32_t>(std::min<std::uint64_t>(std::uint64_t{limit} * SharedLoopRounds(spirv.size()), MostRounds));
            const auto endedPointer = next(), endedBefore = next(), ended = next(), first = next();
            auto& starting = inserted[afterVariables];
            emit(starting, spv::OpAccessChain, {types.pointer, endedPointer, analysis.FaultVariable(), zero, constant(offsetof(Abi::Fault, reserved) / 4u)});
            emit(starting, spv::OpLoad, {types.word, endedBefore, endedPointer});
            emit(starting, spv::OpINotEqual, {types.boolean, ended, endedBefore, zero});
            emit(starting, spv::OpSelect, {types.word, first, ended, constant(rounds - rounds / RoundsAfterEnd), zero});
            emit(starting, spv::OpStore, {total, first});
        }
    }
    for (std::size_t ordinal = 0; ordinal < limited.size(); ++ordinal) {
        const auto& loop = *limited[ordinal];
        const auto rounds = next(), round = next(), over = next(), within = next();
        const bool summed = ordinal >= alone && total != 0u;
        if (!summed) {
            std::vector<std::uint32_t> counter{0u, types.word, rounds};
            for (const auto before : analysis.Before(loop.header)) {
                counter.push_back(before == loop.repeats ? round : zero);
                counter.push_back(before);
            }
            counter[0] = static_cast<std::uint32_t>(counter.size() << 16u) | static_cast<std::uint32_t>(spv::OpPhi);
            auto& phi = inserted[loop.headerLabel + 1u];
            phi.insert(phi.begin(), counter.begin(), counter.end());
        }
        auto afterPhis = loop.headerLabel + 1u;
        while (instructions[afterPhis].opcode == spv::OpPhi) ++afterPhis;
        auto& counting = inserted[afterPhis];
        if (summed) emit(counting, spv::OpLoad, {types.word, rounds, total});
        emit(counting, spv::OpIAdd, {types.word, round, rounds, one});
        if (summed) emit(counting, spv::OpStore, {total, round});
        emit(counting, spv::OpUGreaterThanEqual, {types.boolean, over, round, ordinal < alone ? most : mostShared});
        emit(counting, spv::OpLogicalNot, {types.boolean, within, over});
        for (const auto exit : loop.exits) {
            const auto previous = instructions[exit - 1u].opcode;
            auto& leaving = inserted[previous == spv::OpSelectionMerge || previous == spv::OpLoopMerge ? exit - 1u : exit];
            const auto condition = next();
            const auto words = instructions[exit].words;
            if (words[2] == loop.merge) emit(leaving, spv::OpLogicalOr, {types.boolean, condition, words[1], over});
            else emit(leaving, spv::OpLogicalAnd, {types.boolean, condition, words[1], within});
            conditions.insert({exit, condition});
        }
        if (!reports) continue;
        auto atMerge = loop.mergeLabel + 1u;
        while (atMerge < instructions.size() && instructions[atMerge].opcode == spv::OpPhi) ++atMerge;
        const auto reporting = next(), rest = next();
        auto& left = inserted[atMerge];
        emit(left, spv::OpSelectionMerge, {rest, spv::SelectionControlMaskNone});
        emit(left, spv::OpBranchConditional, {over, reporting, rest});
        emit(left, spv::OpLabel, {reporting});
        emit(left, spv::OpFunctionCall, {types.nothing, next(), report, constant(static_cast<std::uint32_t>(ordinal))});
        emit(left, spv::OpBranch, {rest});
        emit(left, spv::OpLabel, {rest});
        renamed.insert({loop.merge, rest});
    }

    std::vector<std::uint32_t> function;
    if (reports) {
        const auto ordinal = next(), entry = next(), claimPointer = next(), previous = next(), claimed = next(), won = next(), followed = next(), rounds = next();
        emit(function, spv::OpFunction, {types.nothing, report, spv::FunctionControlDontInlineMask, types.report});
        emit(function, spv::OpFunctionParameter, {types.word, ordinal});
        emit(function, spv::OpLabel, {entry});
        emit(function, spv::OpAccessChain, {types.pointer, claimPointer, analysis.FaultVariable(), zero, constant(offsetof(Abi::Fault, claim) / 4u)});
        emit(function, spv::OpAtomicOr, {types.word, previous, claimPointer, constant(spv::ScopeDevice), zero, constant(Abi::FaultClaimed | Abi::FaultClaimOtherFaults)});
        emit(function, spv::OpBitwiseAnd, {types.word, claimed, previous, constant(Abi::FaultClaimed)});
        emit(function, spv::OpIEqual, {types.boolean, won, claimed, zero});
        emit(function, spv::OpULessThan, {types.boolean, followed, ordinal, constant(alone)});
        emit(function, spv::OpSelect, {types.word, rounds, followed, most, mostShared});
        const auto store = [&](std::size_t offset, std::uint32_t value) {
            const auto index = next(), pointer = next();
            emit(function, spv::OpSelect, {types.word, index, won, constant(static_cast<std::uint32_t>(offset / 4u)), constant(offsetof(Abi::Fault, discard) / 4u)});
            emit(function, spv::OpAccessChain, {types.pointer, pointer, analysis.FaultVariable(), zero, index});
            emit(function, spv::OpStore, {pointer, value});
        };
        store(offsetof(Abi::Fault, reason), constant(static_cast<std::uint32_t>(Abi::FaultReason::LoopLimit)));
        store(offsetof(Abi::Fault, address), constant(static_cast<std::uint32_t>(name)));
        store(offsetof(Abi::Fault, address) + 4u, constant(static_cast<std::uint32_t>(name >> 32u)));
        store(offsetof(Abi::Fault, bytes), rounds);
        store(offsetof(Abi::Fault, instruction), ordinal);
        store(offsetof(Abi::Fault, state), constant(static_cast<std::uint32_t>(Abi::FaultState::Ready)));
        const auto endedIndex = next(), endedPointer = next();
        emit(function, spv::OpSelect, {types.word, endedIndex, followed, constant(offsetof(Abi::Fault, discard) / 4u), constant(offsetof(Abi::Fault, reserved) / 4u)});
        emit(function, spv::OpAccessChain, {types.pointer, endedPointer, analysis.FaultVariable(), zero, endedIndex});
        emit(function, spv::OpStore, {endedPointer, one});
        emit(function, spv::OpReturn, {});
        emit(function, spv::OpFunctionEnd, {});
    }

    LimitedModule result;
    result.loops = limited.size();
    result.sharedLoops = shared.size();
    auto& words = result.words;
    words.reserve(spirv.size() + declarations.size() + function.size() + 128u * limited.size());
    words.insert(words.end(), spirv.begin(), spirv.begin() + HeaderWords);
    const auto append = [&](std::span<const std::uint32_t> source) {
        const auto start = words.size();
        words.insert(words.end(), source.begin(), source.end());
        for (auto cursor = start; cursor < words.size() && (words[cursor] >> 16u) != 0u; cursor += words[cursor] >> 16u) {
            if ((words[cursor] & 0xffffu) != static_cast<std::uint32_t>(spv::OpPhi)) continue;
            for (auto parent = cursor + 4u; parent < cursor + (words[cursor] >> 16u); parent += 2u) {
                if (const auto moved = renamed.find(words[parent]); moved != renamed.end()) words[parent] = moved->second;
            }
        }
    };
    bool declared = false;
    for (std::size_t index = 0; index < instructions.size(); ++index) {
        const auto& [at, opcode, original] = instructions[index];
        if (opcode == spv::OpFunction && !declared) {
            append(declarations);
            declared = true;
        }
        if (const auto extra = inserted.find(index); extra != inserted.end()) append(extra->second);
        if (opcode == spv::OpStore && original.size() > 1u && masks.contains(original[1])) {
            ++result.keptWrites;
            continue;
        }
        const auto start = words.size();
        append(original);
        if (const auto condition = conditions.find(index); condition != conditions.end()) words[start + 1u] = condition->second;
    }
    append(function);
    words[BoundWord] = bound;
    return result;
}

}
