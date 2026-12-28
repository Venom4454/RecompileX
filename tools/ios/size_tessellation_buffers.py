#!/usr/bin/env python3
import sys
from pathlib import Path

from localize_mesh_outputs import apply

PIPELINE = "MoltenVK/MoltenVK/GPUObjects/MVKPipeline.h"
PIPELINE_SOURCE = "MoltenVK/MoltenVK/GPUObjects/MVKPipeline.mm"
DRAW = "MoltenVK/MoltenVK/Commands/MVKCmdDraw.mm"

STRIDE_CODE = """static size_t mvkOutputSlots(const SPIRV_CROSS_NAMESPACE::Compiler& compiler, const SPIRV_CROSS_NAMESPACE::SPIRType& type, bool perVertex) {
	const size_t unknownLength = 32;
	size_t elements = type.columns;
	for (size_t dimension = 0; dimension + (perVertex ? 1 : 0) < type.array.size(); dimension++) {
		elements *= type.array_size_literal[dimension] && type.array[dimension] != 0 ? type.array[dimension] : unknownLength;
	}
	if (type.basetype != SPIRV_CROSS_NAMESPACE::SPIRType::Struct) { return elements; }
	size_t members = 0;
	for (auto& member : type.member_types) { members += mvkOutputSlots(compiler, compiler.get_type(member), false); }
	return elements * members;
}

static size_t mvkTessOutputStride(const std::vector<uint32_t>& spirv, spv::ExecutionModel model, const std::string& entryName, bool patch, size_t extraSlots, uint32_t mostComponents) {
	const size_t slotSize = 4 * sizeof(float), mostBytes = mostComponents * sizeof(float);
	MVKSmallVector<mvk::SPIRVShaderInterfaceVariable, 32> outputs;
	std::string errorLog;
	if (!getShaderOutputs(spirv, model, entryName, outputs, errorLog)) { return mostBytes; }
	size_t locations = 0, variables = 0, slots = extraSlots + 1;
	for (auto& output : outputs) {
		if (output.perPatch == patch && output.builtin != spv::BuiltInMax) { slots++; }
	}
	try {
		SPIRV_CROSS_NAMESPACE::Parser parser(spirv);
		parser.parse();
		SPIRV_CROSS_NAMESPACE::CompilerReflection reflect(parser.get_parsed_ir());
		if (!entryName.empty()) { reflect.set_entry_point(entryName, model); }
		for (auto& output : reflect.get_shader_resources().stage_outputs) {
			auto& block = reflect.get_type(output.base_type_id);
			bool isPatch = reflect.has_decoration(output.id, spv::DecorationPatch) || (reflect.has_decoration(block.self, spv::DecorationBlock) && reflect.has_member_decoration(block.self, 0, spv::DecorationPatch));
			if (isPatch != patch) { continue; }
			size_t held = mvkOutputSlots(reflect, reflect.get_type(output.type_id), model == spv::ExecutionModelTessellationControl && !patch);
			size_t first = reflect.get_decoration(output.id, spv::DecorationLocation);
			for (uint32_t member = 0; member < block.member_types.size(); member++) {
				first = std::max<size_t>(first, reflect.get_member_decoration(block.self, member, spv::DecorationLocation));
			}
			variables += held;
			locations = std::max(locations, first + held);
		}
	} catch (SPIRV_CROSS_NAMESPACE::CompilerError&) {
		return mostBytes;
	}
	return std::min((std::max(locations, variables) + slots) * slotSize, mostBytes);
}

"""

EDITS = {
    PIPELINE: (
        ("""	uint32_t getOutputControlPointCount() { return _outputControlPointCount; }
""", """	uint32_t getOutputControlPointCount() { return _outputControlPointCount; }

	NSUInteger getTessVertexOutputStride() const { return _tessVertexOutputStride; }
	NSUInteger getTessControlOutputStride() const { return _tessControlOutputStride; }
	NSUInteger getTessControlPatchOutputStride() const { return _tessControlPatchOutputStride; }
"""),
        ("""	uint32_t _outputControlPointCount;
""", """	uint32_t _outputControlPointCount;
	NSUInteger _tessVertexOutputStride = 0;
	NSUInteger _tessControlOutputStride = 0;
	NSUInteger _tessControlPatchOutputStride = 0;
"""),
    ),
    PIPELINE_SOURCE: (
        ("""// Returns a retained MTLComputePipelineDescriptor for the tess. control stage of a tessellated draw""", STRIDE_CODE + """// Returns a retained MTLComputePipelineDescriptor for the tess. control stage of a tessellated draw"""),
        ("""	// Add shader stages.
	if (!addTessCtlShaderToPipeline(""", """	auto& limits = getDeviceProperties().limits;
	_tessVertexOutputStride = mvkTessOutputStride(_vertexModule->getSPIRV(), spv::ExecutionModelVertex, pVertexSS->pName, false, 0, limits.maxVertexOutputComponents);
	_tessControlOutputStride = mvkTessOutputStride(_tessCtlModule->getSPIRV(), spv::ExecutionModelTessellationControl, pTessCtlSS->pName, false, teInputs.size(), limits.maxTessellationControlPerVertexOutputComponents);
	_tessControlPatchOutputStride = mvkTessOutputStride(_tessCtlModule->getSPIRV(), spv::ExecutionModelTessellationControl, pTessCtlSS->pName, true, 0, limits.maxTessellationControlPerPatchOutputComponents);

	// Add shader stages.
	if (!addTessCtlShaderToPipeline("""),
    ),
}

STRIDES = (
    ("4 * dvcLimits.maxVertexOutputComponents, true)", "pipeline->getTessVertexOutputStride(), true)", 4),
    ("4 * dvcLimits.maxTessellationControlPerVertexOutputComponents, true)", "pipeline->getTessControlOutputStride(), true)", 4),
    ("4 * dvcLimits.maxTessellationControlPerPatchOutputComponents, true)", "pipeline->getTessControlPatchOutputStride(), true)", 4),
)


def size_draws(text):
    for before, after, places in STRIDES:
        found = text.count(before)
        if found != places:
            raise ValueError(f"{DRAW}: expected {places} places to change, found {found}: {before}")
        text = text.replace(before, after)
    return text


def main(arguments):
    if len(arguments) != 1:
        print("usage: size_tessellation_buffers.py <MoltenVK directory>", file=sys.stderr)
        return 2
    root = Path(arguments[0])
    try:
        changed = {root / name: apply((root / name).read_text(encoding="utf-8"), edits, name) for name, edits in EDITS.items()}
        changed[root / DRAW] = size_draws((root / DRAW).read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    for path, text in changed.items():
        path.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
