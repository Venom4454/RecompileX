import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ios"))
import localize_mesh_outputs


class LocalizeMeshOutputsTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = pathlib.Path(self.temporary.name)
        self.header = self.directory / "spirv_msl.hpp"
        self.source = self.directory / "spirv_msl.cpp"
        self.header.write_text("\n".join(before for before, _ in localize_mesh_outputs.HEADER_EDITS), encoding="utf-8")
        self.source.write_text("\n".join(before for before, _ in localize_mesh_outputs.SOURCE_EDITS), encoding="utf-8")

    def tearDown(self):
        self.temporary.cleanup()

    def run_tool(self, *arguments):
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            return localize_mesh_outputs.main([str(argument) for argument in arguments]), errors.getvalue()

    def test_makes_every_change_once(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        for path, edits in ((self.header, localize_mesh_outputs.HEADER_EDITS), (self.source, localize_mesh_outputs.SOURCE_EDITS)):
            text = path.read_text(encoding="utf-8")
            for _, after in edits:
                self.assertIn(after, text)

    def test_refuses_another_version_and_leaves_it_alone(self):
        header = self.header.read_text(encoding="utf-8")
        source = self.source.read_text(encoding="utf-8").replace("spvMesh.set_vertex(spvVI, spvV);", "spvMesh.set_vertex(index, spvV);")
        self.source.write_text(source, encoding="utf-8")
        code, errors = self.run_tool(self.directory)
        self.assertEqual(code, 1)
        self.assertIn("spirv_msl.cpp: expected one place to change, found 0", errors)
        self.assertEqual(self.header.read_text(encoding="utf-8"), header)
        self.assertEqual(self.source.read_text(encoding="utf-8"), source)

    def test_refuses_a_second_run(self):
        self.assertEqual(self.run_tool(self.directory)[0], 0)
        self.assertEqual(self.run_tool(self.directory)[0], 1)

    def test_needs_one_directory(self):
        self.assertEqual(self.run_tool()[0], 2)
        self.assertEqual(self.run_tool(self.directory / "absent")[0], 1)

    def test_the_library_build_uses_it_and_rebuilds_when_it_changes(self):
        script = (ROOT / "tools/ios/build-moltenvk.sh").read_text(encoding="utf-8")
        self.assertIn('cat "$0" "$mesh_outputs" "$loop_values"', script)
        marker = 'gl_LocalInvocationIndex + (gl_LocalInvocationIndex & '
        self.assertIn(f'"{marker}"; do', script)
        self.assertIn(f'"{marker}"', localize_mesh_outputs.SCANNER)
        self.assertLess(script.index('python3 "$mesh_outputs" "$work/SPIRV-Cross"'), script.index("./fetchDependencies"))
        self.assertGreater(script.index('python3 "$mesh_outputs" "$work/SPIRV-Cross"'), script.index("cross-fixes.patch\"\n"))


if __name__ == "__main__":
    unittest.main()
