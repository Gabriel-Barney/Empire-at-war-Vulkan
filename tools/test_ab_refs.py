"""Synthetic parity profiles, provenance and reference-store tests for ab selftest."""
from contextlib import redirect_stdout
from typing import NamedTuple
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import ab_refs
from ab_win32 import png


class Monitor(NamedTuple):
    width: int = 1920
    height: int = 1080
    dpi: int = 120


class ReferenceTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root / "Data").mkdir()
        self.session = self.root / "session"
        self.session.mkdir()
        self.store = self.root / "refs"
        env = patch.dict(os.environ, LOCALAPPDATA=str(self.root), ALAMO_AB_REF_DIR=str(self.store))
        env.start()
        self.addCleanup(env.stop)

    def test_isolated_profile_uses_engine_keys_and_neutral_gamma(self):
        saved = self.root / "alamo" / "video_options.txt"
        saved.parent.mkdir()
        personal = "width=1280\nwindowed=1\naa_mode=taa\ngamma=75\nambient_occlusion=1\n"
        saved.write_text(personal)
        path = ab_refs.video_profile(self.session, Monitor(), False, None)
        self.assertEqual(path.parent, self.session)
        self.assertEqual(set(path.read_text().splitlines()), {
            "width=1920", "height=1080", "window_mode=borderless", "render_scale=100", "ui_scale=100",
            "gamma=50", "upscaler=off", "aa_mode=off", "ambient_occlusion=0", "widescreen=1",
            "shader_detail=100", "shadow_detail=100",
        })
        inherited = ab_refs.video_profile(self.session, Monitor(), True, 150).read_text()
        self.assertIn("aa_mode=taa", inherited)
        self.assertIn("ui_scale=150", inherited)
        self.assertIn("width=1920", inherited)
        self.assertNotIn("windowed=", inherited)
        self.assertEqual(saved.read_text(), personal)

    def test_audit_compares_retail_levels_to_port_sliders(self):
        video = {"width": "1920", "height": "1080", "widescreen": "on",
                 "shader_detail": "50", "shadow_detail": "100"}
        registry = {"ScreenWidth": 1920, "ScreenHeight": 1080, "WidescreenMonitor": 1,
                    "ShaderDetail": 2, "ShadowDetail": 3}
        self.assertEqual(ab_refs.mismatches(registry, video), [])
        registry.update(WindowWidth=1280, WindowHeight=720, WidescreenMonitor=0, ShadowDetail=2, ShaderDetail=3)
        diffs = "\n".join(ab_refs.mismatches(registry, video))
        for field in ["WindowWidth", "WindowHeight", "WidescreenMonitor", "ShadowDetail", "ShaderDetail"]:
            self.assertIn(field, diffs)

    def launch(self, game="retail", mods=None):
        exe = self.root / "game.exe"
        exe.touch()
        profile = ab_refs.video_profile(self.session, Monitor(), False, None) if game == "port" else None
        catalog = {"mods": [{"root": str(self.root / "Mods/Unit"), "version": "3.1"}]}
        with (patch.object(ab_refs, "retail_settings", return_value={"ScreenWidth": 1280}),
              patch("subprocess.run", return_value=subprocess.CompletedProcess([], 0, json.dumps(catalog))),
              patch("subprocess.check_output", side_effect=["a" * 40, " M file"])):
            return ab_refs.write_session(self.session, game, exe, self.root, mods or [], Monitor(),
                                         "inline", 42, profile, pid=123, owned=True)

    def test_manifest_links_a_capture_to_the_launch_and_mod_content(self):
        mod = self.root / "Mods" / "Unit"
        data = mod / "Data"
        data.mkdir(parents=True)
        (mod / "modinfo.json").write_text('{"version":"3.1",}')
        asset = data / "content.meg"
        asset.write_bytes(b"alpha")
        with patch("sys.stderr", new_callable=io.StringIO) as warnings:
            run = self.launch("port", ["MODPATH=Mods/Unit"])
        self.assertIn("ScreenWidth retail=1280 port=1920", warnings.getvalue())
        self.assertEqual(run, json.loads((self.session / "session.json").read_text()))
        self.assertEqual(run["mod_stack"][0]["version"], "3.1")
        self.assertEqual(run["retail_settings"]["ScreenWidth"], 1280)
        self.assertEqual(run["video_options"]["aa_mode"], "off")
        self.assertEqual(run["monitor"]["dpi"], 120)
        self.assertEqual((run["pid"], run["seed"], run["sim_thread"]), (123, 42, "inline"))
        self.assertIsInstance(run["exe_mtime_ns"], int)
        self.assertEqual(run["git_sha"], "a" * 40)
        self.assertTrue(run["dirty"])
        ab_refs.record_snap(self.session, self.session / "menu.png", "time", "menu", (0, 0, 1920, 1080))
        snap = json.loads((self.session / "snaps.jsonl").read_text())
        self.assertEqual((snap["version"], snap["session_id"], snap["path"]), (2, run["session_id"], "menu.png"))
        asset.write_bytes(b"beta")
        with patch("sys.stderr"):
            changed = self.launch("port", ["MODPATH=Mods/Unit"])
        self.assertNotEqual(changed["mod_fingerprint"], run["mod_fingerprint"])

    def capture(self):
        with patch("sys.stderr"):
            run = self.launch()
        image = self.session / "shots" / "menu.png"
        image.parent.mkdir()
        image.write_bytes(png((0, 0, 1920, 1080), bytes(1920 * 1080 * 4)))
        ab_refs.record_snap(self.session, image, "2026-12-01T00:00:00Z", "menu", (0, 0, 1920, 1080))
        return run

    def command(self, action, folder=None, scenario=None):
        output = io.StringIO()
        with redirect_stdout(output):
            ab_refs.refs(action, folder, scenario)
        return output.getvalue()

    def test_promotion_survives_worktree_removal_and_never_overwrites(self):
        run = self.capture()
        (self.session / "unrelated.txt").touch()
        self.command("promote", self.session, "menu")
        with self.assertRaisesRegex(ValueError, "already exists"):
            self.command("promote", self.session, "menu")
        self.session.rename(self.root / "old")
        listing = self.command("list")
        for part in ["vanilla", "1920x1080", "menu"]:
            self.assertIn(part, listing)
        detail = self.command("show", scenario="menu")
        self.assertIn(run["mod_fingerprint"], detail)
        promoted = next(self.store.rglob("session.json")).parent
        self.assertIn(str(promoted), detail)
        self.assertTrue((promoted / "shots/menu.png").exists())
        self.assertFalse((promoted / "unrelated.txt").exists())
        self.assertTrue((promoted / "snaps.jsonl").exists())
        with self.assertRaisesRegex(ValueError, "not found"):
            self.command("show", scenario="other")

    def test_only_verified_retail_captures_can_be_promoted(self):
        run = self.capture()
        for invalid in [{"game": "port"}, {"attached": True}, {"mod_fingerprint": None}]:
            (self.session / "session.json").write_text(json.dumps(run | invalid))
            with self.assertRaisesRegex(ValueError, "retail"):
                self.command("promote", self.session, "menu")
        self.assertEqual(self.command("list"), "")

    def test_promotion_keeps_preview_and_settings_beside_capture(self):
        self.capture()
        shots = self.session / "shots"
        manifest = self.session / "snaps.jsonl"
        manifest.write_text(json.dumps(json.loads(manifest.read_text()) | {"preview": "shots/small.png"}))
        (shots / "small.png").write_bytes(png((0, 0, 4, 2), bytes(32)))
        (shots / "menu.meta.json").write_text('{"weather":"rain"}')
        self.command("promote", self.session, "test")
        target, = self.store.glob("*/shots")
        self.assertTrue((target / "small.png").is_file())
        self.assertEqual(json.loads((target / "menu.meta.json").read_text()), {"weather": "rain"})

    def test_bad_snap_cannot_publish_partial_set_or_copy_outside_the_session(self):
        self.capture()
        outside = self.root / "outside.png"
        outside.write_bytes(b"private")
        ab_refs.record_snap(self.session, outside, "late", "outside", (0, 0, 1920, 1080))
        with self.assertRaisesRegex(ValueError, "inside"):
            self.command("promote", self.session, "menu")
        self.assertEqual(list(self.store.iterdir()), [])
        (self.session / "snaps.jsonl").write_text("")
        with self.assertRaisesRegex(ValueError, "empty"):
            self.command("promote", self.session, "menu")

    def test_edited_vanilla_data_produces_a_distinct_reference(self):
        archive = self.root / "Data" / "Config.meg"
        archive.write_bytes(b"first")
        first = self.capture()
        self.command("promote", self.session, "menu")
        archive.write_bytes(b"later")
        with patch("sys.stderr"):
            second = self.launch()
        self.assertNotEqual(first["mod_fingerprint"], second["mod_fingerprint"])
        self.command("promote", self.session, "menu")
        self.assertEqual(len(self.command("list").splitlines()), 2)

    def test_malformed_source_or_wrong_size_is_refused(self):
        self.capture()
        image = self.session / "shots" / "menu.png"
        image.write_bytes(image.read_bytes()[:-12])
        with self.assertRaisesRegex(ValueError, "PNG"):
            self.command("promote", self.session, "menu")
        (self.session / "session.json").write_text("[]")
        with self.assertRaisesRegex(ValueError, "manifest"):
            self.command("promote", self.session, "menu")

    def test_attached_session_does_not_claim_known_video_or_vanilla(self):
        with patch.object(ab_refs, "retail_settings", return_value={"ScreenWidth": 1920}):
            run = ab_refs.write_session(self.session, "port", Path(__file__), self.root,
                                        [], Monitor(), None, None, None, attached=True)
        self.assertIsNone(run["mod_fingerprint"])
        self.assertIsNone(run["mod_key"])
        self.assertIsNone(run["video_options"])

    def test_fingerprint_ignores_mtime_and_detects_size_or_meg_header_changes(self):
        data = self.root / "Data"
        xml = data / "unit.xml"
        meg = data / "archive.meg"
        xml.write_bytes(b"<a/>")
        meg.write_bytes(b"MEG1" + b"\0" * 16)
        before = ab_refs._fingerprint(data)

        for path in (xml, meg):
            st = path.stat()
            os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns + 3_600_000_000_000))
        self.assertEqual(ab_refs._fingerprint(data), before)

        xml.write_bytes(b"<ab/>")
        self.assertNotEqual(ab_refs._fingerprint(data), before)

        xml.write_bytes(b"<a/>")
        self.assertEqual(ab_refs._fingerprint(data), before)

        meg.write_bytes(b"MEG2" + b"\0" * 16)
        self.assertNotEqual(ab_refs._fingerprint(data), before)

    def test_mod_stack_caches_catalog_lookup_while_recomputing_fingerprint(self):
        mod = self.root / "Mods" / "Unit"
        data = mod / "Data"
        data.mkdir(parents=True)
        asset = data / "unit.xml"
        asset.write_bytes(b"<v1/>")
        catalog = {"mods": [{"root": str(mod), "version": "3.1", "arg": "MODPATH=Mods/Unit"}]}
        with (patch.dict(ab_refs._CATALOG_CACHE, {}, clear=True),
              patch("subprocess.run", return_value=subprocess.CompletedProcess([], 0, json.dumps(catalog))) as run_mock):
            first = ab_refs.mod_stack(self.root, ["MODPATH=Mods/Unit"])
            asset.write_bytes(b"<v2-longer/>")
            second = ab_refs.mod_stack(self.root, ["MODPATH=Mods/Unit"])
        self.assertEqual(run_mock.call_count, 1)
        self.assertEqual(first[0]["version"], "3.1")
        self.assertNotEqual(first[0]["fingerprint"], second[0]["fingerprint"])
