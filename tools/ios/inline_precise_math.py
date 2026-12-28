#!/usr/bin/env python3
import sys
from pathlib import Path

from localize_mesh_outputs import apply

TRANSLATOR = "spirv_msl.cpp"
TRANSLATOR_HEADER = "spirv_msl.hpp"
SHADER_MODULE = "MoltenVK/MoltenVK/GPUObjects/MVKShaderModule.mm"

HELPERS = (
    "T spvFAdd(T l, T r)",
    "T spvFSub(T l, T r)",
    "T spvFMul(T l, T r)",
    "vec<T, Cols> spvFMulVectorMatrix(vec<T, Rows> v, matrix<T, Cols, Rows> m)",
    "vec<T, Rows> spvFMulMatrixVector(matrix<T, Cols, Rows> m, vec<T, Cols> v)",
    "matrix<T, RCols, LRows> spvFMulMatrixMatrix(matrix<T, LCols, LRows> l, matrix<T, RCols, RRows> r)",
)

HELPER_CODE = """void CompilerMSL::emit_precise_helper_begin(const char *signature)
{
	const bool scoped = msl_options.supports_msl_version(3, 2);
	statement(scoped ? "" : "static inline __attribute__((always_inline)) ", signature);
	begin_scope();
	if (scoped)
	{
		statement("#pragma metal fp math_mode(safe)");
		statement("#pragma metal fp contract(off)");
	}
	else
		statement("#pragma clang fp contract(off)");
}

"""

STORED_CODE = """static void mvkInlinePreciseMath(string& msl, bool scoped) {
	const string slow = "[[clang::optnone]] ";
	const string attributes = scoped ? "" : "static inline __attribute__((always_inline)) ";
	const string pragmas = scoped ? "\\n    #pragma metal fp math_mode(safe)\\n    #pragma metal fp contract(off)" : "\\n    #pragma clang fp contract(off)";
	for (const char* helper : {"T spvFAdd(T l, T r)\\n{", "T spvFSub(T l, T r)\\n{", "T spvFMul(T l, T r)\\n{"}) {
		const size_t at = msl.find(slow + helper);
		if (at == string::npos) { continue; }
		msl.insert(at + slow.size() + strlen(helper), pragmas);
		msl.replace(at, slow.size(), attributes);
	}
	const string product = "return fma(l, r, T(0));";
	const size_t at = msl.find(product);
	if (at != string::npos) { msl.replace(at, product.size(), "return fma(l, r, T(-0.0));"); }
}

"""

TRANSLATOR_EDITS = {
    TRANSLATOR: tuple(
        (f"""			statement("[[clang::optnone]] {helper}");
			begin_scope();
""", f"""			emit_precise_helper_begin("{helper}");
""")
        for helper in HELPERS
    ) + (
        ("return fma(l, r, T(0));", "return fma(l, r, T(-0.0));"),
        ("vec<T, Cols> res = vec<T, Cols>(0);", "vec<T, Cols> res = vec<T, Cols>(T(-0.0));"),
        ("vec<T, Rows> res = vec<T, Rows>(0);", "vec<T, Rows> res = vec<T, Rows>(T(-0.0));"),
        ("""void CompilerMSL::emit_custom_functions()
{
""", HELPER_CODE + """void CompilerMSL::emit_custom_functions()
{
"""),
    ),
    TRANSLATOR_HEADER: (
        ("""	void emit_custom_functions();
""", """	void emit_custom_functions();
	void emit_precise_helper_begin(const char *signature);
"""),
    ),
}

MOLTENVK_EDITS = {
    SHADER_MODULE: (
        ("""// Decompresses the cached MSL into the string.
""", STORED_CODE + """// Decompresses the cached MSL into the string.
"""),
        ("""	_compressedMSL.decompress(msl);
""", """	_compressedMSL.decompress(msl);
	mvkInlinePreciseMath(msl, getMetalFeatures().mslVersion >= SPIRV_CROSS_NAMESPACE::CompilerMSL::Options::make_msl_version(3, 2));
"""),
    ),
}


def main(arguments):
    if len(arguments) != 2:
        print("usage: inline_precise_math.py <SPIRV-Cross directory> <MoltenVK directory>", file=sys.stderr)
        return 2
    try:
        changed = {}
        for root, edits in zip(map(Path, arguments), (TRANSLATOR_EDITS, MOLTENVK_EDITS)):
            for name, pairs in edits.items():
                changed[root / name] = apply((root / name).read_text(encoding="utf-8"), pairs, name)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    for path, text in changed.items():
        path.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
