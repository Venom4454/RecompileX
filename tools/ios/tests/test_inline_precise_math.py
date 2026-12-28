import contextlib
import io
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ios"))
import inline_precise_math

STORED = """template<typename T>
[[clang::optnone]] T spvFMul(T l, T r)
{
    return fma(l, r, T(0));
}

template<typename T>
[[clang::optnone]] T spvFAdd(T l, T r)
{
    return fma(T(1), l, r);
}

kernel void main0() { float a = spvFMul(1.0, spvFAdd(2.0, 3.0)); }
"""

SCOPED = """template<typename T>
T spvFMul(T l, T r)
{
    #pragma metal fp math_mode(safe)
    #pragma metal fp contract(off)
    return fma(l, r, T(-0.0));
}

template<typename T>
T spvFAdd(T l, T r)
{
    #pragma metal fp math_mode(safe)
    #pragma metal fp contract(off)
    return fma(T(1), l, r);
}

kernel void main0() { float a = spvFMul(1.0, spvFAdd(2.0, 3.0)); }
"""


class InlinePreciseMathTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.translator = pathlib.Path(self.temporary.name) / "SPIRV-Cross"
        self.moltenvk = pathlib.Path(self.temporary.name) / "MoltenVK"
        for root, edits in ((self.translator, inline_precise_math.TRANSLATOR_EDITS), (self.moltenvk, inline_precise_math.MOLTENVK_EDITS)):
            for name, pairs in edits.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("\n".join(before for before, _ in pairs), encoding="utf-8")

    def tearDown(self):
        self.temporary.cleanup()

    def run_tool(self, *arguments):
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            return inline_precise_math.main([str(argument) for argument in arguments]), errors.getvalue()

    def test_no_precise_helper_keeps_the_compiler_from_inlining(self):
        self.assertEqual(self.run_tool(self.translator, self.moltenvk), (0, ""))
        text = (self.translator / inline_precise_math.TRANSLATOR).read_text(encoding="utf-8")
        self.assertNotIn("optnone", text)
        self.assertEqual(text.count("emit_precise_helper_begin(\""), len(inline_precise_math.HELPERS))
        self.assertIn("fp contract(off)", text)

    def test_refuses_another_version_and_leaves_both_alone(self):
        path = self.translator / inline_precise_math.TRANSLATOR
        path.write_text(path.read_text(encoding="utf-8").replace("T spvFSub(T l, T r)", "T spvFSub(T a, T b)"), encoding="utf-8")
        before = path.read_text(encoding="utf-8")
        module = self.moltenvk / inline_precise_math.SHADER_MODULE
        stored = module.read_text(encoding="utf-8")
        code, errors = self.run_tool(self.translator, self.moltenvk)
        self.assertEqual(code, 1)
        self.assertIn("expected one place to change, found 0", errors)
        self.assertEqual(path.read_text(encoding="utf-8"), before)
        self.assertEqual(module.read_text(encoding="utf-8"), stored)

    def test_stored_shaders_get_the_same_helpers(self):
        compiler = shutil.which("clang++") or shutil.which("g++")
        if compiler is None:
            self.skipTest("no C++ compiler")
        source = pathlib.Path(self.temporary.name) / "stored.cpp"
        program = source.with_suffix("")
        source.write_text("#include <cstring>\n#include <iostream>\n#include <iterator>\n#include <string>\nusing namespace std;\n" + inline_precise_math.STORED_CODE + "int main(int count, char**) { string text((istreambuf_iterator<char>(cin)), {}); mvkInlinePreciseMath(text, count == 1); cout << text; }\n", encoding="utf-8")
        subprocess.run([compiler, "-std=c++17", str(source), "-o", str(program)], check=True)
        def rewrite(text, *arguments):
            return subprocess.run([str(program), *arguments], input=text, capture_output=True, text=True, check=True).stdout
        self.assertEqual(rewrite(STORED), SCOPED)
        self.assertEqual(rewrite(SCOPED), SCOPED)
        older = rewrite(STORED, "older")
        self.assertEqual(older.count("static inline __attribute__((always_inline)) T spvF"), 2)
        self.assertEqual(older.count("#pragma clang fp contract(off)"), 2)
        self.assertNotIn("optnone", older)

    def test_the_library_build_uses_it_and_rebuilds_when_it_changes(self):
        script = (ROOT / "tools/ios/build-moltenvk.sh").read_text(encoding="utf-8")
        self.assertIn('python3 "$precise_math" "$work/SPIRV-Cross" "$work/MoltenVK"', script)
        self.assertIn('"$tessellation" "$precise_math"; }', script)

    def test_needs_two_directories(self):
        self.assertEqual(self.run_tool(self.translator)[0], 2)


if __name__ == "__main__":
    unittest.main()
