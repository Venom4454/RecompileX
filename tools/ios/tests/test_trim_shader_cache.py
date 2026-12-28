import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ios"))
import trim_shader_cache


class TrimShaderCacheTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = pathlib.Path(self.temporary.name)
        for name, edits in trim_shader_cache.EDITS.items():
            path = self.directory / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("\n".join(before for before, _ in edits), encoding="utf-8")

    def tearDown(self):
        self.temporary.cleanup()

    def run_tool(self, *arguments):
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            return trim_shader_cache.main([str(argument) for argument in arguments]), errors.getvalue()

    def read(self):
        return {name: (self.directory / name).read_text(encoding="utf-8") for name in trim_shader_cache.EDITS}

    def test_makes_every_change_once(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        for name, text in self.read().items():
            for _, after in trim_shader_cache.EDITS[name]:
                self.assertEqual(text.count(after), 1)

    def test_refuses_another_version_and_leaves_it_alone(self):
        path = self.directory / "MoltenVK/MoltenVK/GPUObjects/MVKPipeline.mm"
        path.write_text(path.read_text(encoding="utf-8").replace("compressedMSL", "storedMSL"), encoding="utf-8")
        before = self.read()
        code, errors = self.run_tool(self.directory)
        self.assertEqual(code, 1)
        self.assertIn("MVKPipeline.mm: expected one place to change, found 0", errors)
        self.assertEqual(self.read(), before)

    def test_stored_text_is_compressed_and_compiled_when_used(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        texts = self.read()
        reading = texts["MoltenVK/MoltenVK/GPUObjects/MVKPipeline.mm"]
        self.assertLess(reading.index("_uncompressedSize == 0"), reading.index("compressedMSL.compress("))
        library = texts["MoltenVK/MoltenVK/GPUObjects/MVKShaderModule.mm"]
        self.assertLess(library.index("compileStoredLibrary();"), library.index("if ( !_mtlLibrary )"))
        self.assertEqual(library.count("_isStoredLibrary = other._isStoredLibrary;"), 2)

    def test_needs_one_directory(self):
        self.assertEqual(self.run_tool()[0], 2)
        self.assertEqual(self.run_tool(self.directory / "absent")[0], 1)

    def test_the_library_build_uses_it_and_rebuilds_when_it_changes(self):
        script = (ROOT / "tools/ios/build-moltenvk.sh").read_text(encoding="utf-8")
        self.assertIn('"$loop_values" "$shader_cache" "$pass_order" "$tessellation" "$precise_math"; }', script)
        place = script.index('python3 "$shader_cache" "$work/MoltenVK"')
        self.assertLess(place, script.index("./fetchDependencies"))
        self.assertGreater(place, script.index('checkout "$work/MoltenVK"'))


if __name__ == "__main__":
    unittest.main()
