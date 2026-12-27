import base64
import pathlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import picture_report


def pack(data, texel_bytes):
    packed = bytearray()
    zeros = 0
    texels = len(data) // texel_bytes
    differences = [(data[texel * texel_bytes + plane] - (data[(texel - 1) * texel_bytes + plane] if texel else 0)) & 255 for plane in range(texel_bytes) for texel in range(texels)]
    for difference in differences + [None]:
        if difference == 0:
            zeros += 1
            continue
        while zeros:
            packed += bytes((0, min(zeros, 256) - 1))
            zeros -= min(zeros, 256)
        if difference is not None:
            packed.append(difference)
    return base64.b64encode(bytes(packed)).decode()


class PictureReport(unittest.TestCase):
    def test_unpack(self):
        for texel_bytes in (1, 2, 4, 8):
            data = bytes((index * index // 7) & 255 if index > 900 else 0 for index in range(1600))
            self.assertEqual(picture_report.unpack(pack(data, texel_bytes), len(data) // texel_bytes, texel_bytes), data)

    def test_wrong_size(self):
        with self.assertRaises(ValueError):
            picture_report.unpack(pack(bytes(16), 4), 5, 4)

    def test_values(self):
        self.assertEqual(picture_report.packed_float(struct.pack("<I", 0x3C0 | 0x3C0 << 11 | 0x1E0 << 22)), [1.0, 1.0, 1.0])
        self.assertEqual(picture_report.READERS[64](struct.pack("<I", 1023)), [1.0, 0.0, 0.0])
        rgb, lowest, highest = picture_report.pixels(struct.pack("<4f", 0.0, 1.0, float("nan"), 0.5), 4, 100)
        self.assertEqual((rgb, lowest, highest), (bytes((0, 0, 0, 255, 255, 255, 0, 0, 0, 128, 128, 128)), 0.0, 1.0))

    def test_report(self):
        data = bytes(range(6)) * 4
        text = pack(data, 4)
        log = ["noise", "[picture] report begins", "[picture] draw 0 path=1", "[picture] image 0x1f00 6x4 format=37 texel=4 step=2",
               f"[picture] shader part of image 0x1f00 0 {text[:5]}", f"[picture] shader part of image 0x1f00 5 {text[5:]}",
               "[picture] depth 0x2f00 6x4 format=126 texel=4 step=2 left out", "[picture] report ends: 1 draws", "[picture] report begins"]
        found = list(picture_report.reports(log))
        self.assertEqual(len(found), 1)
        with tempfile.TemporaryDirectory() as folder:
            picture_report.write(found[0], pathlib.Path(folder))
            names = sorted(path.name for path in pathlib.Path(folder).iterdir())
            self.assertEqual(names, ["000-image-1f00-6x4-format37.png", "000-image-1f00-6x4-format37.raw", "frame.txt"])
            self.assertEqual((pathlib.Path(folder) / names[1]).read_bytes(), data)
            self.assertIn("draw 0 path=1", (pathlib.Path(folder) / "frame.txt").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
