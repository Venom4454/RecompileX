#include "prx/libSceAgcDriver/Graphics/include/LaneConditions.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <spirv/unified1/spirv.hpp>
#include <vector>

using AgcDriver::Graphics::SelectsLaneResults;
using AgcDriver::Graphics::ShaderModuleGeneration;

namespace {

using Instruction = std::vector<std::uint32_t>;

std::vector<std::uint32_t> Module(std::initializer_list<Instruction> instructions, std::uint32_t bound = 100) {
    std::vector<std::uint32_t> words{spv::MagicNumber, spv::Version, 0, bound, 0};
    for (const auto& instruction : instructions) {
        words.push_back(static_cast<std::uint32_t>(instruction.size()) << spv::WordCountShift | instruction[0]);
        words.insert(words.end(), instruction.begin() + 1, instruction.end());
    }
    return words;
}

void Expect(bool condition, const char* message) {
    if (condition) return;
    std::printf("FAIL: %s\n", message);
    std::exit(1);
}

const Instruction Swap{spv::OpGroupNonUniformQuadSwap, 1, 10, 2, 3, 4};
const Instruction Slope{spv::OpDPdx, 1, 10, 3};

}

int main() {
    Expect(SelectsLaneResults(Module({Swap, {spv::OpSelect, 1, 20, 5, 10, 6}})), "a selected value of another lane was missed");
    Expect(SelectsLaneResults(Module({Slope, {spv::OpSelect, 1, 20, 5, 6, 10}})), "a selected derivative was missed");
    Expect(SelectsLaneResults(Module({Swap, {spv::OpFAdd, 1, 11, 10, 6}, {spv::OpFOrdLessThan, 7, 12, 11, 6}, {spv::OpLogicalAnd, 7, 20, 5, 12}})), "a value computed from another lane was missed");
    Expect(SelectsLaneResults(Module({Swap, {spv::OpFOrdLessThan, 7, 12, 10, 6}, {spv::OpLogicalNot, 7, 13, 12}, {spv::OpLogicalOr, 7, 20, 5, 13}})), "the second side of an or was missed");
    Expect(!SelectsLaneResults(Module({Swap, {spv::OpFOrdLessThan, 7, 12, 10, 6}, {spv::OpSelect, 1, 20, 12, 5, 6}, {spv::OpLogicalAnd, 7, 21, 12, 8}})), "a condition that always runs was taken");
    Expect(!SelectsLaneResults(Module({Swap, {spv::OpStore, 9, 10}, {spv::OpLoad, 1, 11, 9}, {spv::OpSelect, 1, 20, 5, 11, 6}})), "a stored value was taken");
    Expect(!SelectsLaneResults(Module({{spv::OpFAdd, 1, 10, 5, 6}, {spv::OpSelect, 1, 20, 5, 10, 6}})), "a program without lane operations was taken");
    Expect(!SelectsLaneResults(Module({Swap, {spv::OpSelect, 1, 200, 5, 300, 6}}, 11)), "an id beyond the bound was taken");
    auto cut = Module({Swap, {spv::OpSelect, 1, 20, 5, 10, 6}});
    cut.pop_back();
    Expect(!SelectsLaneResults(cut), "a program that is cut off was taken");
    Expect(!SelectsLaneResults({}), "an empty program was taken");
    Expect(!SelectsLaneResults(std::vector<std::uint32_t>(64, 0)), "words that are no program were taken");
    const auto chosen = Module({Swap, {spv::OpSelect, 1, 20, 5, 10, 6}});
#ifdef __APPLE__
    Expect(ShaderModuleGeneration(chosen) != 0, "an affected program keeps its old place");
#else
    Expect(ShaderModuleGeneration(chosen) == 0, "a program moves although no converter is involved");
#endif
    Expect(ShaderModuleGeneration(Module({Swap})) == 0, "an unaffected program moves");
    return 0;
}
