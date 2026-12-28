import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ios"))
import order_passes


class OrderPassesTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = pathlib.Path(self.temporary.name)
        for name, edits in order_passes.EDITS.items():
            path = self.directory / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("\n".join(before for before, _ in edits), encoding="utf-8")

    def tearDown(self):
        self.temporary.cleanup()

    def run_tool(self, *arguments):
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            return order_passes.main([str(argument) for argument in arguments]), errors.getvalue()

    def read(self):
        return {name: (self.directory / name).read_text(encoding="utf-8") for name in order_passes.EDITS}

    def test_makes_every_change_once(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        for name, text in self.read().items():
            for _, after in order_passes.EDITS[name]:
                self.assertEqual(text.count(after), 1)

    def test_refuses_another_version_and_leaves_it_alone(self):
        path = self.directory / order_passes.QUEUE
        path.write_text(path.read_text(encoding="utf-8").replace("[mtlCmdBuff commit];", "[mtlCmdBuff enqueue];"), encoding="utf-8")
        before = self.read()
        code, errors = self.run_tool(self.directory)
        self.assertEqual(code, 1)
        self.assertIn("MVKQueue.mm: expected one place to change, found 0", errors)
        self.assertEqual(self.read(), before)

    def test_every_kind_of_pass_uses_the_shared_buffer(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        texts = self.read()
        encoder = texts[order_passes.ENCODER_SOURCE]
        self.assertIn("[_mtlComputeEncoder useResource: order", encoder)
        self.assertIn("[_mtlBlitEncoder fillBuffer: _device->getOrderMTLBuffer()", encoder)
        self.assertIn("[encoder fillBuffer: order", encoder)
        device = texts[order_passes.DEVICE_SOURCE]
        self.assertIn("resources.add(_orderMTLBuffer, stage, true);", device)
        self.assertIn('getenv("RX_LIST_GPU_BUFFERS")', device)
        self.assertNotIn("[mtlCmdBuff commit]", texts[order_passes.QUEUE])

    def test_a_kept_pass_applies_its_barriers_when_it_ends(self):
        self.assertEqual(self.run_tool(self.directory), (0, ""))
        encoder = self.read()[order_passes.ENCODER_SOURCE]
        ended = encoder.index("endMetalEncoding(_mtlBlitEncoder);")
        applied = encoder.index("for (auto& barrier : _deferredBarriers) { setBarrier(barrier.first, barrier.second); }")
        self.assertLess(ended, applied)
        self.assertLess(applied, encoder.index("_deferredBarriers.clear();"))

    def test_needs_one_directory(self):
        self.assertEqual(self.run_tool()[0], 2)
        self.assertEqual(self.run_tool(self.directory / "absent")[0], 1)

    def test_the_library_build_uses_it_and_rebuilds_when_it_changes(self):
        script = (ROOT / "tools/ios/build-moltenvk.sh").read_text(encoding="utf-8")
        self.assertIn('"$loop_values" "$shader_cache" "$pass_order" "$tessellation" "$precise_math"; }', script)
        place = script.index('python3 "$pass_order" "$work/MoltenVK"')
        self.assertLess(place, script.index("./fetchDependencies"))
        self.assertGreater(place, script.index('checkout "$work/MoltenVK"'))


if __name__ == "__main__":
    unittest.main()
