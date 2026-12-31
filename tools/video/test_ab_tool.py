"""Exercise ab_tool through its public CLI, without game data or a GPU."""
import json
import math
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


def fast_fixture(path, w, h, default_rgba=(0, 0, 0, 255), patches=()):
    """Fast PNG generator for larger test images (spanning parallel strips and tiles)."""
    header = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    row = bytes([0]) + bytes(default_rgba) * w
    raw = bytearray(row * h)
    stride = 1 + w * 4
    for x, y, rgba in patches:
        off = y * stride + 1 + x * 4
        raw[off:off + 4] = bytes(rgba)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
                     + png_chunk(b"IDAT", zlib.compress(bytes(raw), 1)) + png_chunk(b"IEND", b""))


def dimensions(path):
    return struct.unpack_from(">II", path.read_bytes(), 16)


def png_ihdr(path):
    raw = path.read_bytes()
    assert raw[:8] == b"\x89PNG\r\n\x1a\n"
    assert raw[12:16] == b"IHDR"
    return struct.unpack_from(">IIBBBBB", raw, 16)


class NativeDiff(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = Path(root.name)
        self.left = self.root / "référence.png"
        self.right = self.root / "port.png"
        self.out = self.root / "results"

    def tool(self, *args, input_text=None, success=True):
        result = subprocess.run([TOOL, *args], cwd=self.root, input=input_text,
                                capture_output=True, encoding="utf-8", check=False)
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

    def test_capture_writes_compressed_rgb_pngs_across_burst_and_dedup(self):
        burst_out = self.root / "burst"
        result = subprocess.run(
            [TOOL, "capture", "--rect", "0,0,16,12", "--out", burst_out, "--count", "10",
             "--every", "0.01", "--preview-width", "8", "--watch-roi", "0,0,8,6", "--change-threshold", "0"],
            cwd=self.root, capture_output=True, encoding="utf-8", check=False)
        if result.returncode != 0 and "desktop duplication and GDI capture failed" in result.stderr:
            self.skipTest("desktop capture unavailable in this session")
        self.assertEqual(result.returncode, 0, result.stderr)
        records = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual(len(records), 10)
        for record in records:
            self.assertEqual((record["schema"], record["version"]), ("alamo.ab_capture", 1))
            self.assertEqual(record["rect"], [0, 0, 16, 12])
            self.assertIn(record["backend"], ("dxgi", "gdi", "printwindow"))
            self.assertIn("roi_mae", record)
            self.assertIn("roi_changed", record)
            shot = burst_out / record["path"]
            preview = burst_out / record["preview"]
            # Compressed 24-bit RGB PNG (color type 2) for both capture and preview.
            self.assertEqual(png_ihdr(shot), (16, 12, 8, 2, 0, 0, 0))
            self.assertEqual(png_ihdr(preview), (8, 6, 8, 2, 0, 0, 0))
        # Confirm the first and last burst outputs decode cleanly through ab_tool diff.
        first, last = burst_out / records[0]["path"], burst_out / records[-1]["path"]
        self_diff = json.loads(self.tool("diff", first, first).stdout)
        self.assertEqual(self_diff["full"]["max_delta"], 0)
        self.assertEqual(json.loads(self.tool("diff", last, last).stdout)["full"]["max_delta"], 0)

        dedup_out = self.root / "dedup"
        dedup_res = self.tool("capture", "--rect", "0,0,16,12", "--out", dedup_out,
                              "--count", "5", "--every", "0.01", "--dedup")
        dedup_records = [json.loads(line) for line in dedup_res.stdout.splitlines()]
        self.assertGreaterEqual(len(dedup_records), 1)
        self.assertLessEqual(len(dedup_records), 5)
        for record in dedup_records:
            self.assertEqual(png_ihdr(dedup_out / record["path"]), (16, 12, 8, 2, 0, 0, 0))
        for prev, curr in zip(dedup_records, dedup_records[1:]):
            pair = json.loads(self.tool("diff", dedup_out / prev["path"], dedup_out / curr["path"]).stdout)
            self.assertGreater(pair["full"]["max_delta"], 0)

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

    def test_heatmap_downscales_by_default_and_honors_full_heatmap(self):
        fixture(self.left, 60, 30, {})
        fixture(self.right, 60, 30, {(10, 5): (40, 0, 0, 255), (12, 6): (0, 50, 0, 255)})
        scaled = self.diff("--preview-width", "24")
        self.assertEqual(dimensions(self.out / scaled["heatmap"]), (24, 12))
        self.assertEqual(dimensions(self.out / scaled["overview"]), (24, 6))
        self.assertEqual(dimensions(self.out / scaled["composite"]), (24, 4))
        # Native crops always keep 1:1 source pixels even when heatmap.png is downscaled.
        self.assertEqual(scaled["crops"], [dict(x=10, y=5, width=3, height=2, file="crop-1.png")])
        self.assertEqual(dimensions(self.out / "crop-1.png"), (9, 2))

        full_out = self.root / "full_heat"
        full = json.loads(self.tool("diff", self.left, self.right, "--out", full_out,
                                    "--preview-width", "24", "--full-heatmap").stdout)
        self.assertEqual(dimensions(full_out / full["heatmap"]), (60, 30))
        self.assertEqual(dimensions(full_out / full["overview"]), (24, 6))
        self.assertEqual(dimensions(full_out / full["composite"]), (24, 4))
        self.assertEqual(full["full"], scaled["full"])
        self.assertEqual(full["crops"], scaled["crops"])

    def test_identical_frame_fast_path(self):
        # Alpha differs between inputs, but displayed RGB is identical.
        fixture(self.left, 48, 24, {(10, 5): (12, 34, 56, 0)})
        fixture(self.right, 48, 24, {(10, 5): (12, 34, 56, 255)})
        result = self.diff("--preview-width", "24", "--roi", "hud:8,4,16,8", "--probe", "p:10,5")
        zero_roi = dict(mae=0, rmse=0, max_delta=0, pct_above=0, ssim=1)
        zero_full = zero_roi | dict(worst_tile_mae=0, worst_tile_pct_above=0,
                                    p95_delta=0, p99_delta=0, bias_rgb=[0, 0, 0], bias_luma=0)
        self.assertEqual(result["full"], zero_full)
        self.assertEqual(result["rois"]["hud"], zero_roi)
        self.assertEqual(result["crops"], [])
        self.assertEqual(result["probes"], [
            dict(label="p", x=10, y=5, retail=[12, 34, 56], port=[12, 34, 56], delta=[0, 0, 0])
        ])
        self.assertEqual(dimensions(self.out / result["heatmap"]), (24, 12))
        self.assertEqual(dimensions(self.out / result["overview"]), (24, 6))
        self.assertEqual(dimensions(self.out / result["composite"]), (24, 4))
        # Heatmap for identical frames must be solid black.
        black = self.root / "black.png"
        fixture(black, 24, 12, {})
        heat_check = json.loads(self.tool("diff", black, self.out / result["heatmap"],
                                          "--out", self.root / "heat_check").stdout)
        self.assertEqual(heat_check["full"]["max_delta"], 0)

        full_out = self.root / "ident_full"
        full = json.loads(self.tool("diff", self.left, self.right, "--out", full_out,
                                    "--preview-width", "24", "--full-heatmap").stdout)
        self.assertEqual(dimensions(full_out / full["heatmap"]), (48, 24))
        self.assertEqual(full["full"], zero_full)

    def test_parallel_fused_metrics_and_tile_tie_breaking_parity(self):
        # 517x261 (> 65536 px) triggers strip parallelism, exercises partial edge 8x8 windows,
        # and spans 3x2 192x192 tiles including equal-score tie breaking across rows/columns.
        w, h = 517, 261
        left_patches = [(5, 5, (10, 20, 30, 255)), (516, 260, (100, 100, 100, 255))]
        right_patches = [
            # Tile (0,0): score = 40 + 40 = 80, box (5,5)-(9,7)
            (5, 5, (50, 20, 30, 255)),
            (8, 6, (0, 40, 0, 255)),
            # Tile (1,0): score = 80 (ties tile (0,0), must sort AFTER (0,0) in scan order)
            (200, 10, (80, 0, 0, 255)),
            # Tile (0,1): score = 95 (highest score, spans strip boundary y=192..205)
            (20, 192, (0, 0, 45, 255)),
            (22, 205, (50, 0, 0, 255)),
            # Edge window pixel in tile (2,1): score = 60
            (516, 260, (160, 100, 100, 255)),
        ]
        fast_fixture(self.left, w, h, (0, 0, 0, 255), left_patches)
        fast_fixture(self.right, w, h, (0, 0, 0, 255), right_patches)

        # Reference single-threaded 8x8 windowed luma SSIM and RGB metrics on affected windows.
        left_map = {(x, y): rgba[:3] for x, y, rgba in left_patches}
        right_map = {(x, y): rgba[:3] for x, y, rgba in right_patches}
        c1, c2 = 2.55 * 2.55, 7.65 * 7.65

        def ref_metrics(bx, by, bw, bh, threshold):
            absolute = squared = changed = peak = 0
            ssim_sum = 0.0
            for wy in range(by, by + bh, 8):
                for wx in range(bx, bx + bw, 8):
                    h_end, w_end = min(by + bh, wy + 8), min(bx + bw, wx + 8)
                    a = b = aa = bb = ab = 0.0
                    n = (h_end - wy) * (w_end - wx)
                    dirty = False
                    for y in range(wy, h_end):
                        for x in range(wx, w_end):
                            if (x, y) in left_map or (x, y) in right_map:
                                dirty = True
                                break
                        if dirty:
                            break
                    if not dirty:
                        ssim_sum += n
                        continue
                    for y in range(wy, h_end):
                        for x in range(wx, w_end):
                            pa = left_map.get((x, y), (0, 0, 0))
                            pb = right_map.get((x, y), (0, 0, 0))
                            ds = [abs(pa[c] - pb[c]) for c in range(3)]
                            delta = max(ds)
                            absolute += sum(ds)
                            squared += sum(d * d for d in ds)
                            peak = max(peak, delta)
                            if delta > threshold:
                                changed += 1
                            la = 0.299 * pa[0] + 0.587 * pa[1] + 0.114 * pa[2]
                            lb = 0.299 * pb[0] + 0.587 * pb[1] + 0.114 * pb[2]
                            a += la
                            b += lb
                            aa += la * la
                            bb += lb * lb
                            ab += la * lb
                    xm, ym = a / n, b / n
                    var = (aa / n - xm * xm) + (bb / n - ym * ym)
                    cov = ab / n - xm * ym
                    ssim_sum += (((2 * xm * ym + c1) / (xm * xm + ym * ym + c1))
                                 * ((2 * cov + c2) / (var + c2))) * n
            pixels = bw * bh
            return dict(mae=absolute / (pixels * 3), rmse=math.sqrt(squared / (pixels * 3)),
                        max_delta=peak, pct_above=100.0 * changed / pixels, ssim=ssim_sum / pixels)

        result = self.diff("--threshold", "10", "--top", "4", "--roi", "band:0,0,517,220")
        expected_full = ref_metrics(0, 0, w, h, 10)
        expected_roi = ref_metrics(0, 0, 517, 220, 10)
        for key in ("mae", "rmse", "pct_above", "ssim"):
            self.assertAlmostEqual(result["full"][key], expected_full[key], places=12)
            self.assertAlmostEqual(result["rois"]["band"][key], expected_roi[key], places=12)
        self.assertEqual(result["full"]["max_delta"], expected_full["max_delta"])
        self.assertEqual(result["rois"]["band"]["max_delta"], expected_roi["max_delta"])
        # Edge tile (2,1) has dims (517-384)x(261-192) = 133x69 = 9177 px, single changed pixel with delta=60.
        # Compare against tile (0,1) = 192x69 = 13248 px with 45+50=95 abs sum.
        edge_tile_mae = 60.0 / (133 * 69 * 3)
        tile_01_mae = 95.0 / (192 * 69 * 3)
        self.assertAlmostEqual(result["full"]["worst_tile_mae"], max(edge_tile_mae, tile_01_mae), places=12)
        self.assertAlmostEqual(result["full"]["worst_tile_pct_above"], 200.0 / (192 * 69), places=12)
        self.assertEqual(result["full"]["p95_delta"], 0)
        self.assertEqual(result["full"]["p99_delta"], 0)
        # Signed bias: port - retail across all pixels.
        total_px = w * h
        coords = left_map.keys() | right_map.keys()
        dr = sum(right_map.get(c, (0, 0, 0))[0] - left_map.get(c, (0, 0, 0))[0] for c in coords)
        dg = sum(right_map.get(c, (0, 0, 0))[1] - left_map.get(c, (0, 0, 0))[1] for c in coords)
        db = sum(right_map.get(c, (0, 0, 0))[2] - left_map.get(c, (0, 0, 0))[2] for c in coords)
        self.assertAlmostEqual(result["full"]["bias_rgb"][0], dr / total_px, places=12)
        self.assertAlmostEqual(result["full"]["bias_rgb"][1], dg / total_px, places=12)
        self.assertAlmostEqual(result["full"]["bias_rgb"][2], db / total_px, places=12)
        self.assertAlmostEqual(result["full"]["bias_luma"],
                               (0.299 * dr + 0.587 * dg + 0.114 * db) / total_px, places=12)
        self.assertEqual(result["crops"], [
            dict(x=20, y=192, width=3, height=14, file="crop-1.png"),
            dict(x=5, y=5, width=4, height=2, file="crop-2.png"),
            dict(x=200, y=10, width=1, height=1, file="crop-3.png"),
            dict(x=516, y=260, width=1, height=1, file="crop-4.png"),
        ])

    def test_diff_batch_shared_cache_and_per_pair_errors(self):
        retail = self.root / "référence.png"
        inline = self.root / "inline.png"
        dedicated = self.root / "dedicated.png"
        wide = self.root / "wide.png"
        fixture(retail, 32, 16, {})
        fixture(inline, 32, 16, {(4, 4): (40, 0, 0, 255)})
        fixture(dedicated, 32, 16, {(4, 4): (40, 0, 0, 255)})
        fixture(wide, 64, 16, {})

        jobs = [
            dict(left=str(retail), right=str(inline), out=str(self.root / "b1"),
                 threshold=10, top=2, preview_width=16, rois=["hud:0,0,8,8"], probes=["p:4,4"]),
            dict(left=str(retail), right=str(wide), out=str(self.root / "b2")),
            dict(left=str(retail), right=str(dedicated), out=str(self.root / "b3"),
                 threshold=10, top=2, preview_width=16, full_heatmap=True),
            dict(left=str(self.root / "missing.png"), right=str(inline), out=str(self.root / "b4")),
            dict(left=str(inline), right=str(dedicated), out=str(self.root / "b5"),
                 threshold=10, preview_width=16),
        ]
        jsonl = "\n".join(json.dumps(job) for job in jobs) + "\n"
        res = self.tool("diff-batch", input_text=jsonl)
        records = [json.loads(line) for line in res.stdout.splitlines()]
        self.assertEqual(len(records), 5)

        # Job 0 matches single diff and downscales heatmap to preview_width=16.
        single = json.loads(self.tool("diff", retail, inline, "--out", self.root / "single",
                                      "--threshold", "10", "--top", "2", "--preview-width", "16",
                                      "--roi", "hud:0,0,8,8", "--probe", "p:4,4").stdout)
        self.assertEqual(records[0], single)
        self.assertEqual(dimensions(self.root / "b1" / "heatmap.png"), (16, 8))

        # Job 1 reports dimension mismatch without aborting the batch.
        self.assertIn("error", records[1])
        self.assertIn("32x16", records[1]["error"])

        # Job 2 honors full_heatmap=True and shares cached retail decode.
        self.assertEqual(records[2]["full"], single["full"])
        self.assertEqual(dimensions(self.root / "b3" / "heatmap.png"), (32, 16))

        # Job 3 reports unreadable file without aborting job 4.
        self.assertIn("error", records[3])
        self.assertIn("cannot read", records[3]["error"])

        # Job 4 hits identical-frame fast path on cached inline & dedicated images.
        self.assertEqual(records[4]["full"], dict(
            mae=0, rmse=0, max_delta=0, pct_above=0, ssim=1,
            worst_tile_mae=0, worst_tile_pct_above=0,
            p95_delta=0, p99_delta=0, bias_rgb=[0, 0, 0], bias_luma=0,
        ))
        self.assertEqual(records[4]["crops"], [])
        self.assertEqual(dimensions(self.root / "b5" / "overview.png"), (16, 4))

        # Also test --manifest with a JSON array file (including producer->consumer ordering
        # and early validation of bad job options before disk I/O).
        manifest_file = self.root / "manifest.json"
        prod_out = self.root / "prod"
        manifest_file.write_text(json.dumps([
            dict(left=str(retail), right=str(inline), out=str(prod_out), full_heatmap=True),
            dict(left=str(retail), right=str(prod_out / "heatmap.png"), out=str(self.root / "cons")),
            dict(left="référence.png", right=str(dedicated).upper(), out=str(self.root / "case_eq")),
            dict(left=str(self.root / "no_such_a.png"), right=str(self.root / "no_such_b.png"),
                 out=str(self.root / "bad_opt"), threshold=300),
        ]), encoding="utf-8")
        res_file = self.tool("diff-batch", "--manifest", manifest_file)
        file_records = [json.loads(line) for line in res_file.stdout.splitlines()]
        self.assertEqual(len(file_records), 4)
        self.assertGreater(file_records[1]["full"]["max_delta"], 40)
        self.assertEqual(file_records[2]["full"], single["full"])
        self.assertIn("threshold", file_records[3]["error"])

        # A 1-line JSONL object with an unknown "jobs" key yields a per-job error, not a manifest error.
        single_bad = self.tool("diff-batch", input_text=json.dumps(
            dict(left=str(inline), right=str(dedicated), jobs=1)) + "\n")
        self.assertIn("unknown diff-batch field", json.loads(single_bad.stdout)["error"])

        # Malformed manifest syntax fails cleanly with non-zero exit code.
        self.tool("diff-batch", input_text="{not json", success=False)
        self.tool("diff-batch", "--manifest", self.root / "nope.json", success=False)

    def test_localized_tile_metrics_percentiles_and_signed_bias(self):
        # 10x10 = 100 pixels for exact percentile and signed bias verification.
        left_px = {(x, y): (100, 100, 100, 255) for y in range(10) for x in range(10)}
        right_px = dict(left_px)
        # 4 pixels with delta=20 (positive R), 1 pixel with delta=50 (negative G), 1 pixel with delta=100 (positive B).
        # 94 pixels identical -> cumulative(0)=94, cumulative(20)=98 (>=95), cumulative(50)=99 (>=99), cumulative(100)=100.
        for x in range(4):
            right_px[(x, 0)] = (120, 100, 100, 255)
        right_px[(4, 0)] = (100, 50, 100, 255)
        right_px[(5, 0)] = (100, 100, 200, 255)
        fixture(self.left, 10, 10, left_px)
        fixture(self.right, 10, 10, right_px)
        full = self.diff("--threshold", "30")["full"]
        self.assertEqual(full["p95_delta"], 20)
        self.assertEqual(full["p99_delta"], 50)
        self.assertAlmostEqual(full["bias_rgb"][0], 80 / 100, places=12)
        self.assertAlmostEqual(full["bias_rgb"][1], -50 / 100, places=12)
        self.assertAlmostEqual(full["bias_rgb"][2], 100 / 100, places=12)
        self.assertAlmostEqual(full["bias_luma"], (0.299 * 80 - 0.587 * 50 + 0.114 * 100) / 100, places=12)
        # Single 10x10 tile: worst_tile_mae equals full mae, worst_tile_pct_above equals full pct_above (2%).
        self.assertAlmostEqual(full["worst_tile_mae"], full["mae"], places=12)
        self.assertAlmostEqual(full["worst_tile_pct_above"], 2.0, places=12)

        # Edge tile smaller than 192x192 with sub-threshold diff still sets worst_tile_mae cleanly.
        left_edge = self.root / "edge_l.png"
        right_edge = self.root / "edge_r.png"
        fast_fixture(left_edge, 200, 10, (0, 0, 0, 255))
        # Edge tile (1,0) is 8x10 = 80 px; change all 8 pixels of row 0 by RGB (6, 6, 6) (delta=6 <= threshold=10).
        patches = [(x, 0, (6, 6, 6, 255)) for x in range(192, 200)]
        fast_fixture(right_edge, 200, 10, (0, 0, 0, 255), patches)
        edge = json.loads(self.tool("diff", left_edge, right_edge, "--out", self.root / "edge_out",
                                    "--threshold", "10").stdout)["full"]
        self.assertAlmostEqual(edge["worst_tile_mae"], (8 * 18) / (80 * 3), places=12)
        self.assertEqual(edge["worst_tile_pct_above"], 0)

    def test_ignore_roi_cli_and_batch(self):
        # 200x16 spans two tiles: (0,0) = 192x16, (1,0) = 8x16.
        left_patches = []
        right_patches = [
            # Diff inside ignored region (0..4, 0..4) in tile (0,0)
            (1, 1, (90, 0, 0, 255)),
            (2, 2, (0, 80, 0, 255)),
            # Unmasked diff in edge tile (1,0)
            (194, 4, (30, 0, 0, 255)),
        ]
        fast_fixture(self.left, 200, 16, (0, 0, 0, 255), left_patches)
        fast_fixture(self.right, 200, 16, (0, 0, 0, 255), right_patches)

        # Masking the left patch removes it from full metrics, bias, heatmap, and crops,
        # while explicit --roi still measures the masked pixels.
        res = self.diff("--ignore-roi", "clock:0,0,4,4", "--ignore-roi", "overlap:2,2,4,4",
                        "--roi", "clock_check:0,0,4,4", "--threshold", "10")
        # Union of [0..4)x[0..4) (16 px) and [2..6)x[2..6) (16 px) has overlap [2..4)x[2..4) (4 px) -> 28 ignored px.
        included = 200 * 16 - 28
        self.assertAlmostEqual(res["full"]["mae"], 30.0 / (included * 3), places=12)
        self.assertEqual(res["full"]["max_delta"], 30)
        self.assertAlmostEqual(res["full"]["bias_rgb"][0], 30.0 / included, places=12)
        self.assertEqual(res["full"]["bias_rgb"][1], 0)
        # Edge tile (1,0) has 8*16=128 px, 1 changed pixel with abs=30.
        self.assertAlmostEqual(res["full"]["worst_tile_mae"], 30.0 / (128 * 3), places=12)
        self.assertAlmostEqual(res["full"]["worst_tile_pct_above"], 100.0 / 128, places=12)
        self.assertEqual(res["crops"], [dict(x=194, y=4, width=1, height=1, file="crop-1.png")])
        # Explicit ROI is NOT masked by --ignore-roi.
        self.assertAlmostEqual(res["rois"]["clock_check"]["mae"], (90 + 80) / (16 * 3), places=12)

        # Masking ALL differing pixels yields exact zero metrics, SSIM=1, and no crops.
        all_masked = json.loads(self.tool(
            "diff", self.left, self.right, "--out", self.root / "masked_zero",
            "--ignore-roi", "a:0,0,4,4", "--ignore-roi", "b:192,0,8,16",
        ).stdout)
        self.assertEqual(all_masked["full"], dict(
            mae=0, rmse=0, max_delta=0, pct_above=0, ssim=1,
            worst_tile_mae=0, worst_tile_pct_above=0,
            p95_delta=0, p99_delta=0, bias_rgb=[0, 0, 0], bias_luma=0,
        ))
        self.assertEqual(all_masked["crops"], [])

        # Batch mode accepts ignore_rois and reports 100%-excluded and out-of-bounds cleanly per job.
        batch_in = "\n".join(json.dumps(j) for j in [
            dict(left=str(self.left), right=str(self.right), out=str(self.root / "ig_ok"),
                 ignore_rois=["clock:0,0,4,4", "overlap:2,2,4,4"], rois=["clock_check:0,0,4,4"]),
            dict(left=str(self.left), right=str(self.right), out=str(self.root / "ig_all"),
                 ignore_rois=["whole:0,0,200,16"]),
            dict(left=str(self.left), right=str(self.right), out=str(self.root / "ig_oob"),
                 ignore_rois=["oob:195,0,10,16"]),
        ]) + "\n"
        records = [json.loads(line) for line in self.tool("diff-batch", input_text=batch_in).stdout.splitlines()]
        self.assertEqual(records[0]["full"], res["full"])
        self.assertEqual(records[0]["crops"], res["crops"])
        self.assertIn("exclude all pixels", records[1]["error"])
        self.assertIn("out-of-bounds", records[2]["error"])

        # CLI rejects 100% excluded, duplicate, and out-of-bounds ignore ROIs.
        for bad in [["--ignore-roi", "whole:0,0,200,16"],
                    ["--ignore-roi", "dup:0,0,2,2", "--ignore-roi", "dup:4,4,2,2"],
                    ["--ignore-roi", "oob:0,0,201,1"]]:
            with self.subTest(bad=bad):
                self.tool("diff", self.left, self.right, "--out", self.root / "bad_ig", *bad, success=False)


if __name__ == "__main__":
    TOOL = Path(sys.argv.pop(1)).resolve()
    unittest.main()
