import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ios"))
import keep_loop_values


class KeepLoopValuesTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = pathlib.Path(self.temporary.name)
        for name, edits in keep_loop_values.EDITS.items():
            (self.directory / name).write_text("\n".join(before for before, _ in edits), encoding="utf-8")

    def tearDown(self):
        self.temporary.cleanup()

    def run_tool(self, *arguments):
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            return keep_loop_values.main([str(argument) for argument in arguments]), errors.getvalue()

    def read(self):
        return {name: (self.directory / name).read_text(encoding="utf-8") for name in keep_loop_values.EDITS}

    def test_makes_every_change_once(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        for name, text in self.read().items():
            for _, after in keep_loop_values.EDITS[name]:
                self.assertEqual(text.count(after), 1)

    def test_refuses_another_version_and_leaves_it_alone(self):
        path = self.directory / "spirv_glsl.cpp"
        path.write_text(path.read_text(encoding="utf-8").replace("complex_continue", "whole_continue"), encoding="utf-8")
        before = self.read()
        code, errors = self.run_tool(self.directory)
        self.assertEqual(code, 1)
        self.assertIn("spirv_glsl.cpp: expected one place to change, found 0", errors)
        self.assertEqual(self.read(), before)

    def test_refuses_a_second_run(self):
        self.assertEqual(self.run_tool(self.directory)[0], 0)
        self.assertEqual(self.run_tool(self.directory)[0], 1)

    def test_needs_one_directory(self):
        self.assertEqual(self.run_tool()[0], 2)
        self.assertEqual(self.run_tool(self.directory / "absent")[0], 1)

    def test_the_library_build_uses_it_and_rebuilds_when_it_changes(self):
        script = (ROOT / "tools/ios/build-moltenvk.sh").read_text(encoding="utf-8")
        self.assertIn('cat "$0" "$mesh_outputs" "$loop_values" ', script)
        place = script.index('python3 "$loop_values" "$work/SPIRV-Cross"')
        self.assertLess(place, script.index("./fetchDependencies"))
        self.assertGreater(place, script.index('python3 "$mesh_outputs" "$work/SPIRV-Cross"'))
        self.assertLess(script.index('"$work/cross-correction.patch"'), place)


if __name__ == "__main__":
    unittest.main()
