import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ios"))
import size_tessellation_buffers


class SizeTessellationBuffersTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = pathlib.Path(self.temporary.name)
        for name, edits in size_tessellation_buffers.EDITS.items():
            self.write(name, "\n".join(before for before, _ in edits))
        self.write(size_tessellation_buffers.DRAW, "\n".join(f"getTempMTLBuffer(count * {before};" for before, _, places in size_tessellation_buffers.STRIDES for _ in range(places)))

    def tearDown(self):
        self.temporary.cleanup()

    def write(self, name, text):
        path = self.directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def run_tool(self, *arguments):
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            return size_tessellation_buffers.main([str(argument) for argument in arguments]), errors.getvalue()

    def read(self, name):
        return (self.directory / name).read_text(encoding="utf-8")

    def test_every_draw_uses_the_size_of_its_outputs(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        for name, edits in size_tessellation_buffers.EDITS.items():
            for _, after in edits:
                self.assertEqual(self.read(name).count(after), 1)
        draws = self.read(size_tessellation_buffers.DRAW)
        self.assertNotIn("dvcLimits", draws)
        self.assertEqual(draws.count("pipeline->getTess"), 12)

    def test_the_size_never_exceeds_the_limit(self):
        code = size_tessellation_buffers.STRIDE_CODE
        self.assertIn("return std::min(", code)
        self.assertEqual(code.count("return mostBytes;"), 2)

    def test_refuses_another_version_and_leaves_it_alone(self):
        name = size_tessellation_buffers.DRAW
        self.write(name, self.read(name).replace("maxVertexOutputComponents", "maxOutputs", 1))
        before = {path: self.read(path) for path in (*size_tessellation_buffers.EDITS, name)}
        code, errors = self.run_tool(self.directory)
        self.assertEqual(code, 1)
        self.assertIn("expected 4 places to change, found 3", errors)
        self.assertEqual({path: self.read(path) for path in before}, before)

    def test_needs_one_directory(self):
        self.assertEqual(self.run_tool()[0], 2)


if __name__ == "__main__":
    unittest.main()
