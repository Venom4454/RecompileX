#!/usr/bin/env python3
import sys
from pathlib import Path

from localize_mesh_outputs import apply

CONTINUATION = """void Compiler::analyze_loop_continuation(const SPIRFunction &entry, const CFG &cfg)
{
	unordered_set<uint32_t> reachable;
	SmallVector<uint32_t> pending;
	pending.push_back(entry.entry_block);
	while (!pending.empty())
	{
		const uint32_t id = pending.back();
		pending.pop_back();
		if (!reachable.insert(id).second)
			continue;
		auto &block = get<SPIRBlock>(id);
		if (block.terminator == SPIRBlock::Direct)
			pending.push_back(block.next_block);
		else if (block.terminator == SPIRBlock::Select)
		{
			pending.push_back(block.true_block);
			pending.push_back(block.false_block);
		}
		else if (block.terminator == SPIRBlock::MultiSelect)
		{
			for (auto &target : get_case_list(block))
				pending.push_back(target.block);
			if (block.default_block)
				pending.push_back(block.default_block);
		}
	}

	unordered_map<uint32_t, uint32_t> defining_block;
	for (auto &id : entry.blocks)
	{
		if (reachable.count(id) == 0)
			dead_blocks.insert(id);
		for (auto &op : get<SPIRBlock>(id).ops)
		{
			uint32_t type = 0;
			uint32_t result = 0;
			if (instruction_to_result_type(type, result, static_cast<Op>(op.op), stream(op), op.length))
				defining_block[result] = id;
		}
	}

	for (auto &id : entry.blocks)
	{
		auto &header = get<SPIRBlock>(id);
		if (header.merge != SPIRBlock::MergeLoop || header.continue_block == header.self || !cfg.is_reachable(id))
			continue;

		unordered_set<uint32_t> continuing;
		auto *block = &get<SPIRBlock>(header.continue_block);
		while (block->self != header.self && block->terminator == SPIRBlock::Direct &&
		       block->merge == SPIRBlock::MergeNone && continuing.insert(block->self).second)
			block = &get<SPIRBlock>(block->next_block);
		if (block->self != header.self)
			continue;

		bool complex = continuing.size() > 1;
		for (auto &member : continuing)
		{
			for (auto &op : get<SPIRBlock>(member).ops)
			{
				auto *args = stream(op);
				for (uint32_t i = 0; i < op.length && !complex; i++)
				{
					auto itr = defining_block.find(args[i]);
					complex = itr != end(defining_block) && itr->second != uint32_t(header.self) &&
					          continuing.count(itr->second) == 0 && hoisted_temporaries.count(args[i]) == 0 &&
					          cfg.is_reachable(itr->second) &&
					          cfg.find_common_dominator(header.self, itr->second) == uint32_t(header.self);
				}
			}
		}
		if (complex)
			get<SPIRBlock>(header.continue_block).complex_continue = true;
	}
}

"""

EDITS = {
    "spirv_cross.hpp": (
        ("""	const CFG &get_cfg_for_current_function() const;
""", """	const CFG &get_cfg_for_current_function() const;
	std::unordered_set<uint32_t> dead_blocks;
	void analyze_loop_continuation(const SPIRFunction &entry, const CFG &cfg);
"""),
    ),
    "spirv_cross.cpp": (
        ("""void Compiler::analyze_variable_scope(SPIRFunction &entry, AnalyzeVariableScopeAccessHandler &handler)
""", CONTINUATION + """void Compiler::analyze_variable_scope(SPIRFunction &entry, AnalyzeVariableScopeAccessHandler &handler)
"""),
        ("""						assert(loop_header_block.merge == SPIRBlock::MergeLoop);
						loop_header_block.complex_continue = true;
""", """						if (loop_header_block.merge == SPIRBlock::MergeLoop)
							loop_header_block.complex_continue = true;
"""),
        ("""	unordered_set<uint32_t> seen_blocks;

	// Now, try to analyze whether or not these variables are actually loop variables.
""", """	analyze_loop_continuation(entry, cfg);

	unordered_set<uint32_t> seen_blocks;

	// Now, try to analyze whether or not these variables are actually loop variables.
"""),
    ),
    "spirv_glsl.hpp": (
        ("""		uint32_t force_recompile_max_debug_iterations = 3;
""", """		uint32_t force_recompile_max_debug_iterations = 32;
"""),
    ),
    "spirv_glsl.cpp": (
        ("""	if (to_block.complex_continue)
	{
		// Just emit the whole block chain as is.
""", """	if (to_block.complex_continue && dead_blocks.count(from) != 0)
		statement("continue;");
	else if (to_block.complex_continue)
	{
		// Just emit the whole block chain as is.
"""),
    ),
}


def main(arguments):
    if len(arguments) != 1:
        print("usage: keep_loop_values.py <SPIRV-Cross directory>", file=sys.stderr)
        return 2
    root = Path(arguments[0])
    try:
        changed = {root / name: apply((root / name).read_text(encoding="utf-8"), edits, name) for name, edits in EDITS.items()}
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    for path, text in changed.items():
        path.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
