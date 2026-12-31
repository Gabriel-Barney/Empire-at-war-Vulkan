"""Exercise ab_tool through its public CLI, without game data or a GPU."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


def png_chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def fixture(path, w, h, pixels):
    header = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        for x in range(w):
            rows.extend(pixels.get((x, y), (0, 0, 0, 255)))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
                     + png_chunk(b"IDAT", zlib.compress(rows)) + png_chunk(b"IEND", b""))


def dimensions(path):
    return struct.unpack_from(">II", path.read_bytes(), 16)


class NativeDiff(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = Path(root.name)
        self.left = self.root / "référence.png"
        self.right = self.root / "port.png"
        self.out = self.root / "results"

    def tool(self, *args, success=True):
        result = subprocess.run([TOOL, *args], cwd=self.root, capture_output=True, encoding="utf-8", check=False)
        self.assertEqual(result.returncode == 0, success, result.stderr)
        return result

    def diff(self, *args):
        return json.loads(self.tool("diff", self.left, self.right, "--out", self.out, *args).stdout)

    def test_visuals(self):
        fixture(self.left, 24, 12, {})
        fixture(self.right, 24, 12, {(0, 0): (6, 0, 0, 255)})
        result = self.diff("--preview-width", "24")
        self.assertEqual((result["schema"], result["version"]), ("alamo.ab_diff", 1))
        self.assertEqual(dimensions(self.out / result["overview"]), (24, 6))
        self.assertEqual(dimensions(self.out / result["composite"]), (24, 4))
        self.assertEqual(dimensions(self.out / result["heatmap"]), (24, 12))
        # Check an amplified heatmap pixel by decoding the output with the CLI.
        heat = self.tool("diff", self.left, self.out / result["heatmap"])
        self.assertGreater(json.loads(heat.stdout)["full"]["max_delta"], 6)

    def test_probes_and_roi(self):
        fixture(self.left, 4, 3, {(2, 1): (40, 30, 20, 255)})
        fixture(self.right, 4, 3, {(2, 1): (10, 30, 50, 255)})
        result = self.diff("--probe", "center:0.5,0.5", "--probe", "px:2,1",
                           "--probe", "edge:1.0,1", "--roi", "ui:2,1,1,1", "--threshold", "30")
        self.assertEqual(result["rois"]["ui"]["mae"], 20)
        self.assertEqual(result["rois"]["ui"]["pct_above"], 0)
        center, px, edge = result["probes"]
        self.assertEqual(center, dict(label="center", x=2, y=1, retail=[40, 30, 20],
                                      port=[10, 30, 50], delta=[-30, 0, 30]))
        self.assertEqual(px, center | dict(label="px"))
        self.assertEqual((edge["x"], edge["y"]), (3, 2))
        for flag, bad in [("--probe", "a:nan,0.5"), ("--probe", "a:4,0"),
                          ("--roi", "bad:3,0,2,1"), ("--roi", "bad:0,0,0,1")]:
            with self.subTest(bad=bad):
                self.tool("diff", self.left, self.right, flag, bad, success=False)

    def test_top_native_boxes(self):
        fixture(self.left, 400, 8, {})
        fixture(self.right, 400, 8, {(1, 2): (20, 0, 0, 255), (2, 3): (0, 0, 20, 255),
                                    (202, 0): (0, 16, 0, 255), (399, 7): (0, 35, 0, 255)})
        result = self.diff("--top", "2")
        self.assertEqual(result["crops"], [
            dict(x=1, y=2, width=2, height=2, file="crop-1.png"),
            dict(x=399, y=7, width=1, height=1, file="crop-2.png"),
        ])
        self.assertEqual(dimensions(self.out / "crop-1.png"), (6, 2))
        crop = self.out / "crop-2.png"
        self.assertEqual(dimensions(crop), (3, 1))
        probe = self.tool("diff", crop, crop, "--probe", "port:1,0")
        self.assertEqual(json.loads(probe.stdout)["probes"][0]["port"], [0, 35, 0])
        self.assertEqual(self.diff("--threshold", "35")["crops"], [])

    def test_sheet(self):
        fixture(self.left, 2560, 2, {})
        fixture(self.right, 1, 2, {(0, 1): (91, 0, 0, 255)})
        image = self.root / "sheet.png"
        self.tool("sheet", image, self.left, self.right)
        self.assertEqual(dimensions(image), (1280, 3))
        probe = self.tool("diff", image, image, "--probe", "last:0,2")
        self.assertEqual(json.loads(probe.stdout)["probes"][0]["port"], [91, 0, 0])

    def test_does_not_overwrite_source_png(self):
        source = self.root / "overview.png"
        fixture(source, 4, 3, {})
        before = source.read_bytes()
        self.tool("diff", source, source, success=False)
        self.assertEqual(source.read_bytes(), before)
        self.tool("sheet", source, source, success=False)
        self.assertEqual(source.read_bytes(), before)

    def test_capture_rejects_invalid_arguments_before_sampling(self):
        for options in [("--guard",), ("--count", "0"), ("--watch-roi", "0,0,3,2")]:
            with self.subTest(options=options):
                result = self.tool("capture", "--rect", "0,0,2,2", "--out", self.out, *options, success=False)
                self.assertEqual(result.returncode, 2)
                self.assertIn(options[0], result.stderr)
                self.assertFalse(self.out.exists())

    def test_metrics(self):
        fixture(self.left, 2, 1, {(0, 0): (0, 0, 0, 0)})
        fixture(self.right, 2, 1, {(1, 0): (10, 10, 10, 255)})
        full = self.diff("--threshold", "9")["full"]
        self.assertEqual(full["mae"], 5)
        self.assertAlmostEqual(full["rmse"], 7.0710678118654755)
        self.assertEqual(full["max_delta"], 10)
        self.assertEqual(full["pct_above"], 50)
        # Retail is constant black. Port has luma mean 5 and population variance 25.
        self.assertAlmostEqual(full["ssim"], (6.5025 / 31.5025) * (58.5225 / 83.5225))


if __name__ == "__main__":
    TOOL = Path(sys.argv.pop(1)).resolve()
    unittest.main()
