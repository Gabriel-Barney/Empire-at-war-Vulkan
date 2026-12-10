#!/usr/bin/env python3
"""GUI runner and live viewer for the Thrawn's Revenge / mod galactic benchmark.

Launches alamo_game in visible benchmark mode (with optional --frame-overlay) so you
can watch the run live, streams progress, displays 99th% / median / worst FPS cards,
sub-phase breakdowns, and compares historical runs side-by-side.

Launch:
    .\\toolchain\\venv\\Scripts\\python.exe tools\\benchmark\\bench_gui.py
"""
from __future__ import annotations

import json
import os
import queue
import re
import subprocess
import sys
import threading
import time
import tkinter as tk
from pathlib import Path
from tkinter import messagebox, scrolledtext, ttk

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "benchmark" / "mod_galactic_bench.py"
PYTHON = Path(sys.executable)


def fps_of(ms: float) -> float:
    return 1000.0 / ms if ms > 0.0 else 0.0


def find_foc_dir() -> str:
    env = os.environ.get("ALAMO_FOC_DATA")
    if env:
        return env
    local_cmd = ROOT / "dev.local.cmd"
    if local_cmd.is_file():
        text = local_cmd.read_text(encoding="utf-8", errors="replace")
        m = re.search(r'ALAMO_FOC_DATA=([^"\r\n]+)', text)
        if m:
            return m.group(1).strip()
    return ""


class BenchGui(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("Empire at War Vulkan — Benchmark Runner (Galactic & Tactical)")
        self.geometry("1120x780")
        self.minsize(960, 680)
        self.configure(bg="#181a20")

        self.proc: subprocess.Popen[str] | None = None
        self.log_queue: queue.Queue[tuple[str, str]] = queue.Queue()
        self.history_paths: dict[str, Path] = {}
        self.baseline_p99_fps: float | None = None

        self._configure_style()
        self._build_ui()
        self._refresh_history()
        self.after(100, self._poll_queue)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    def _configure_style(self) -> None:
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        bg = "#181a20"
        panel = "#222630"
        fg = "#e6e9f0"
        muted = "#9aa3b2"
        accent = "#3b82f6"
        style.configure(".", background=bg, foreground=fg, font=("Segoe UI", 9))
        style.configure("TFrame", background=bg)
        style.configure("Card.TFrame", background=panel, relief="flat")
        style.configure("TLabel", background=bg, foreground=fg)
        style.configure("Card.TLabel", background=panel, foreground=fg)
        style.configure("Muted.TLabel", background=panel, foreground=muted, font=("Segoe UI", 8))
        style.configure("Kpi.TLabel", background=panel, foreground="#60a5fa", font=("Segoe UI Semibold", 18))
        style.configure("KpiGood.TLabel", background=panel, foreground="#4ade80", font=("Segoe UI Semibold", 18))
        style.configure("KpiWarn.TLabel", background=panel, foreground="#fbbf24", font=("Segoe UI Semibold", 18))
        style.configure("TLabelframe", background=bg, foreground=muted)
        style.configure("TLabelframe.Label", background=bg, foreground=muted, font=("Segoe UI Semibold", 9))
        style.configure("TCheckbutton", background=bg, foreground=fg)
        style.configure("TButton", background="#2d3342", foreground=fg, padding=(10, 5))
        style.map("TButton", background=[("active", "#3b4358"), ("disabled", "#1e222b")])
        style.configure("Accent.TButton", background=accent, foreground="#ffffff", padding=(12, 6), font=("Segoe UI Semibold", 9))
        style.map("Accent.TButton", background=[("active", "#2563eb"), ("disabled", "#1e293b")])
        style.configure("TEntry", fieldbackground="#14161c", foreground=fg, insertcolor=fg)
        style.configure("TCombobox", fieldbackground="#14161c", foreground=fg)
        style.configure("Treeview", background="#14161c", fieldbackground="#14161c", foreground=fg, rowheight=24)
        style.configure("Treeview.Heading", background="#222630", foreground=fg, font=("Segoe UI Semibold", 9))
        style.map("Treeview", background=[("selected", "#2d3b55")])

    def _build_ui(self) -> None:
        # Top config bar
        cfg = ttk.LabelFrame(self, text="Benchmark Configuration", padding=10)
        cfg.pack(fill="x", padx=12, pady=(10, 6))

        self.presets: dict[str, dict[str, object]] = {
            "Galactic GC — Known Galaxy Large (1 min)": {
                "kind": "galactic",
                "name": "tr_known_large",
                "target": "KnownLarge_Era_1_Empire",
                "mod": "STEAMMOD=1125571106",
                "ticks": "1800",
                "save_after": "600",
                "scale": "16",
                "human": "Empire",
                "ai": "Rebel",
                "auto_resolve": True,
            },
            "Tactical Space — Heavy Fleet Clash x16 (1 min)": {
                "kind": "tactical",
                "name": "tr_space_heavy",
                "target": "_MP_SPACE_CORE",
                "mod": "STEAMMOD=1125571106",
                "ticks": "1800",
                "save_after": "1200",
                "scale": "16",
                "human": "Empire",
                "ai": "Rebel",
                "auto_resolve": False,
            },
        }
        self.var_style = tk.StringVar(value="Galactic GC — Known Galaxy Large (1 min)")
        self.var_kind = tk.StringVar(value="galactic")
        self.var_name = tk.StringVar(value="tr_known_large")
        self.var_campaign = tk.StringVar(value="KnownLarge_Era_1_Empire")
        self.var_mod = tk.StringVar(value="STEAMMOD=1125571106")
        self.var_preset = tk.StringVar(value="bm-high")
        self.var_mode = tk.StringVar(value="realtime")
        self.var_ticks = tk.StringVar(value="1800")
        self.var_save_after = tk.StringVar(value="600")
        self.var_scale = tk.StringVar(value="16")
        self.var_human = tk.StringVar(value="Empire")
        self.var_ai = tk.StringVar(value="Rebel")
        self.var_runs = tk.StringVar(value="1")
        self.var_tag = tk.StringVar(value="gui_run")
        self.var_visible = tk.BooleanVar(value=True)
        self.var_overlay = tk.BooleanVar(value=True)
        self.var_no_val = tk.BooleanVar(value=True)
        self.var_profile = tk.BooleanVar(value=True)
        self.var_auto_resolve = tk.BooleanVar(value=True)

        row0 = ttk.Frame(cfg)
        row0.pack(fill="x", pady=(0, 6))
        ttk.Label(row0, text="Benchmark:").pack(side="left", padx=(0, 6))
        cb_style = ttk.Combobox(row0, textvariable=self.var_style, values=list(self.presets.keys()), width=46, state="readonly")
        cb_style.pack(side="left", padx=(0, 14))
        cb_style.bind("<<ComboboxSelected>>", self._on_style_change)
        self._labeled_entry(row0, "Scale (tactical):", self.var_scale, 4)
        self._labeled_entry(row0, "Human:", self.var_human, 10)
        self._labeled_entry(row0, "AI:", self.var_ai, 10)

        row1 = ttk.Frame(cfg)
        row1.pack(fill="x", pady=2)
        self._labeled_entry(row1, "Scenario:", self.var_name, 16)
        self._labeled_entry(row1, "Campaign / Map:", self.var_campaign, 26)
        self._labeled_entry(row1, "Mod Arg:", self.var_mod, 22)
        self._labeled_entry(row1, "Run Tag:", self.var_tag, 16)

        row2 = ttk.Frame(cfg)
        row2.pack(fill="x", pady=(6, 2))
        ttk.Label(row2, text="Preset:").pack(side="left", padx=(0, 4))
        ttk.Combobox(row2, textvariable=self.var_preset, values=["bm-low", "bm-medium", "bm-high", "bm-ultra", "bm-smoke"], width=11, state="readonly").pack(side="left", padx=(0, 12))
        ttk.Label(row2, text="Mode:").pack(side="left", padx=(0, 4))
        ttk.Combobox(row2, textvariable=self.var_mode, values=["realtime", "fixed"], width=9, state="readonly").pack(side="left", padx=(0, 12))
        self._labeled_entry(row2, "Ticks:", self.var_ticks, 7)
        self._labeled_entry(row2, "Save After:", self.var_save_after, 7)
        self._labeled_entry(row2, "Runs:", self.var_runs, 4)

        row3 = ttk.Frame(cfg)
        row3.pack(fill="x", pady=(6, 0))
        ttk.Checkbutton(row3, text="Show live game window", variable=self.var_visible).pack(side="left", padx=(0, 14))
        ttk.Checkbutton(row3, text="In-game frame overlay (F11)", variable=self.var_overlay).pack(side="left", padx=(0, 14))
        ttk.Checkbutton(row3, text="Validation layers OFF (real player FPS)", variable=self.var_no_val).pack(side="left", padx=(0, 14))
        ttk.Checkbutton(row3, text="Collect tick & phase profile", variable=self.var_profile).pack(side="left", padx=(0, 14))
        ttk.Checkbutton(row3, text="Auto-resolve battles (galactic)", variable=self.var_auto_resolve).pack(side="left", padx=(0, 14))

        # Action buttons
        actions = ttk.Frame(self)
        actions.pack(fill="x", padx=12, pady=4)
        self.btn_run = ttk.Button(actions, text="▶  Run Visual Benchmark", style="Accent.TButton", command=self._start_visual_run)
        self.btn_run.pack(side="left", padx=(0, 8))
        self.btn_make = ttk.Button(actions, text="Build / Rebuild Scenario", command=self._start_make)
        self.btn_make.pack(side="left", padx=(0, 8))
        self.btn_headless = ttk.Button(actions, text="Run Headless Sim Profile", command=self._start_headless)
        self.btn_headless.pack(side="left", padx=(0, 8))
        self.btn_stop = ttk.Button(actions, text="■  Stop", command=self._stop_proc, state="disabled")
        self.btn_stop.pack(side="left", padx=(0, 8))
        ttk.Button(actions, text="Refresh History", command=self._refresh_history).pack(side="right")

        self.var_status = tk.StringVar(value="Ready.")
        ttk.Label(actions, textvariable=self.var_status).pack(side="right", padx=14)

        # KPI Cards
        cards = ttk.Frame(self)
        cards.pack(fill="x", padx=12, pady=6)
        self.kpi_p99_fps = self._kpi_card(cards, "99th% FPS", "--", "frame p99: -- ms")
        self.kpi_med_fps = self._kpi_card(cards, "Median FPS", "--", "frame p50: -- ms")
        self.kpi_render = self._kpi_card(cards, "CPU Render p99", "--", "median: -- ms")
        self.kpi_sim = self._kpi_card(cards, "CPU Sim p99", "--", "median: -- ms")
        self.kpi_gpu = self._kpi_card(cards, "GPU Frame p99", "--", "median: -- ms")

        # Bottom split: History table + Detail / Log tabs
        paned = ttk.PanedWindow(self, orient="vertical")
        paned.pack(fill="both", expand=True, padx=12, pady=(4, 12))

        hist_frame = ttk.LabelFrame(paned, text="Saved Runs (click a row to inspect profile)", padding=6)
        cols = ("tag", "screen", "res", "p99_fps", "med_fps", "frame_p99", "render_p99", "sim_p99", "gpu_p99", "frames")
        self.tree = ttk.Treeview(hist_frame, columns=cols, show="headings", height=7)
        headers = [
            ("tag", "Run", 200),
            ("screen", "Screen", 80),
            ("res", "Res", 90),
            ("p99_fps", "99th% FPS", 90),
            ("med_fps", "Med FPS", 80),
            ("frame_p99", "Frame p99", 90),
            ("render_p99", "Render p99", 95),
            ("sim_p99", "Sim p99", 90),
            ("gpu_p99", "GPU p99", 80),
            ("frames", "Frames", 70),
        ]
        for cid, label, width in headers:
            self.tree.heading(cid, text=label)
            self.tree.column(cid, width=width, anchor="e" if cid not in ("tag", "screen") else "w")
        sb = ttk.Scrollbar(hist_frame, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=sb.set)
        self.tree.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")
        self.tree.bind("<<TreeviewSelect>>", self._on_select_run)
        paned.add(hist_frame, weight=1)

        nb = ttk.Notebook(paned)
        self.txt_log = scrolledtext.ScrolledText(nb, bg="#111318", fg="#d8dee9", insertbackground="#ffffff", font=("Consolas", 9), wrap="word")
        self.txt_prof = scrolledtext.ScrolledText(nb, bg="#111318", fg="#d8dee9", insertbackground="#ffffff", font=("Consolas", 9), wrap="none")
        nb.add(self.txt_log, text="Live Output")
        nb.add(self.txt_prof, text="Phase & Tick Profile")
        paned.add(nb, weight=2)

    def _labeled_entry(self, parent: ttk.Frame, label: str, var: tk.StringVar, width: int) -> None:
        ttk.Label(parent, text=label).pack(side="left", padx=(0, 4))
        ttk.Entry(parent, textvariable=var, width=width).pack(side="left", padx=(0, 12))

    def _kpi_card(self, parent: ttk.Frame, title: str, value: str, sub: str) -> tuple[ttk.Label, ttk.Label]:
        f = ttk.Frame(parent, style="Card.TFrame", padding=(12, 8))
        f.pack(side="left", fill="both", expand=True, padx=4)
        ttk.Label(f, text=title, style="Muted.TLabel").pack(anchor="w")
        val = ttk.Label(f, text=value, style="Kpi.TLabel")
        val.pack(anchor="w", pady=(2, 0))
        sub_lbl = ttk.Label(f, text=sub, style="Muted.TLabel")
        sub_lbl.pack(anchor="w")
        return val, sub_lbl

    def _on_style_change(self, _event: object) -> None:
        p = self.presets.get(self.var_style.get())
        if not p:
            return
        self.var_kind.set(str(p["kind"]))
        self.var_name.set(str(p["name"]))
        self.var_campaign.set(str(p["target"]))
        self.var_mod.set(str(p["mod"]))
        self.var_ticks.set(str(p["ticks"]))
        self.var_save_after.set(str(p["save_after"]))
        self.var_scale.set(str(p["scale"]))
        self.var_human.set(str(p["human"]))
        self.var_ai.set(str(p["ai"]))
        self.var_auto_resolve.set(bool(p["auto_resolve"]))
        self._refresh_history(select_latest=True)

    def _results_dir(self) -> Path:
        return ROOT / "build" / "bench" / self.var_name.get().strip() / "results"

    def _scenario_path(self) -> Path:
        name = self.var_name.get().strip()
        return ROOT / "build" / "bench" / name / f"{name}.abench"

    def _set_running(self, running: bool, status: str) -> None:
        state = "disabled" if running else "normal"
        self.btn_run.configure(state=state)
        self.btn_make.configure(state=state)
        self.btn_headless.configure(state=state)
        self.btn_stop.configure(state="normal" if running else "disabled")
        self.var_status.set(status)

    def _launch_cmd(self, cmd: list[str], env: dict[str, str], label: str) -> None:
        if self.proc is not None:
            return
        self.txt_log.delete("1.0", "end")
        self._append_log(f"[{label}] " + " ".join(f'"{c}"' if " " in c else c for c in cmd) + "\n\n")
        self._set_running(True, f"Running: {label}...")

        def worker() -> None:
            try:
                self.proc = subprocess.Popen(
                    cmd,
                    cwd=str(ROOT),
                    env=env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    bufsize=1,
                )
                assert self.proc.stdout is not None
                for line in self.proc.stdout:
                    self.log_queue.put(("log", line))
                rc = self.proc.wait()
                self.log_queue.put(("done", f"{label} finished (exit {rc})"))
            except Exception as exc:
                self.log_queue.put(("log", f"\nERROR: {exc}\n"))
                self.log_queue.put(("done", f"{label} failed"))
            finally:
                self.proc = None

        threading.Thread(target=worker, daemon=True).start()

    def _make_env(self) -> dict[str, str]:
        env = os.environ.copy()
        if self.var_no_val.get():
            env["VK_LAYER_PATH"] = "off"
        return env

    def _start_visual_run(self) -> None:
        scenario = self._scenario_path()
        if not scenario.is_file():
            messagebox.showinfo("Scenario missing", f"Scenario not found:\n{scenario}\n\nClick 'Build / Rebuild Scenario' first.")
            return
        foc = find_foc_dir()
        if not foc:
            messagebox.showerror("Game path missing", "ALAMO_FOC_DATA is not set and dev.local.cmd was not found.")
            return
        game_exe = ROOT / "build" / "bin" / "alamo_game.exe"
        if not game_exe.is_file():
            messagebox.showerror("Executable missing", f"{game_exe} not found. Run dev.cmd build alamo_game.")
            return

        res_dir = self._results_dir()
        res_dir.mkdir(parents=True, exist_ok=True)
        stamp = time.strftime("%H%M%S")
        tag = f"{self.var_tag.get().strip() or 'gui'}_{stamp}"
        rep_path = res_dir / f"{tag}_r1.json"
        prof_path = res_dir / f"{tag}_r1.profile.txt"

        cmd = [
            str(game_exe),
            "--game", foc,
        ]
        mod = self.var_mod.get().strip()
        if mod:
            cmd.append(mod)
        cmd += [
            "--bench-scenario", str(scenario),
            "--benchmark", self.var_mode.get(),
            "--bench-preset", self.var_preset.get(),
            "--bench-ticks", self.var_ticks.get().strip() or "1800",
            "--bench-report", str(rep_path),
            "--bench-no-verify",
        ]
        if self.var_auto_resolve.get():
            cmd.append("--bench-auto-resolve")
        if not self.var_visible.get():
            cmd.append("--hidden")
        if self.var_overlay.get():
            cmd.append("--frame-overlay")
        if self.var_profile.get():
            cmd += ["--profile", "--profile-out", str(prof_path)]

        self._launch_cmd(cmd, self._make_env(), f"Visual Benchmark ({tag})")

    def _start_make(self) -> None:
        cmd = [
            str(PYTHON),
            str(SCRIPT),
            "make",
            "--name", self.var_name.get().strip() or "tr_known_large",
            "--save-after", self.var_save_after.get().strip() or "600",
            "--ticks", self.var_ticks.get().strip() or "1800",
            "--preset", self.var_preset.get(),
            "--mode", self.var_mode.get(),
            "--overwrite-recipe",
        ]
        if self.var_kind.get() == "tactical":
            cmd += [
                "--map", self.var_campaign.get().strip() or "_MP_SPACE_CORE",
                "--human", self.var_human.get().strip() or "Empire",
                "--ai", self.var_ai.get().strip() or "Rebel",
                "--scale", self.var_scale.get().strip() or "16",
            ]
        else:
            cmd += ["--campaign", self.var_campaign.get().strip() or "KnownLarge_Era_1_Empire"]
            if self.var_auto_resolve.get():
                cmd.append("--auto-resolve")
        mod = self.var_mod.get().strip()
        if mod:
            cmd += ["--mod-arg", mod]
        else:
            cmd.append("--no-default-mod")
        if not self.var_visible.get():
            cmd.append("--hidden")
        self._launch_cmd(cmd, self._make_env(), "Build Scenario")

    def _start_headless(self) -> None:
        cmd = [
            str(PYTHON),
            str(SCRIPT),
            "run",
            "--headless",
            "--name", self.var_name.get().strip() or "tr_known_large",
            "--ticks", self.var_ticks.get().strip() or "1800",
            "--runs", self.var_runs.get().strip() or "1",
            "--tag", self.var_tag.get().strip() or "gui_headless",
        ]
        mod = self.var_mod.get().strip()
        if mod:
            cmd += ["--mod-arg", mod]
        else:
            cmd.append("--no-default-mod")
        self._launch_cmd(cmd, self._make_env(), "Headless Sim Profile")

    def _stop_proc(self) -> None:
        if self.proc is not None:
            try:
                self.proc.terminate()
            except OSError:
                pass
            self._append_log("\n[Stopped by user]\n")

    def _append_log(self, text: str) -> None:
        self.txt_log.insert("end", text)
        self.txt_log.see("end")

    def _poll_queue(self) -> None:
        try:
            while True:
                kind, payload = self.log_queue.get_nowait()
                if kind == "log":
                    self._append_log(payload)
                elif kind == "done":
                    self._set_running(False, payload)
                    self._refresh_history(select_latest=True)
        except queue.Empty:
            pass
        self.after(100, self._poll_queue)

    def _refresh_history(self, select_latest: bool = False) -> None:
        for item in self.tree.get_children():
            self.tree.delete(item)
        self.history_paths.clear()
        res_dir = self._results_dir()
        if not res_dir.is_dir():
            return
        files = sorted(res_dir.glob("*.json"), key=lambda p: p.stat().st_mtime, reverse=True)
        first_id = None
        for p in files:
            try:
                d = json.loads(p.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            if "alamo_game_benchmark" not in d:
                continue
            fm = d.get("frame_ms", {})
            rm = d.get("render_ms", {})
            sm = d.get("sim_ms", {})
            gpu_frame = d.get("gpu_ms", {}).get("frame", {}) if isinstance(d.get("gpu_ms"), dict) else {}
            iid = self.tree.insert(
                "",
                "end",
                values=(
                    p.stem,
                    d.get("screen", "?"),
                    f"{d.get('width', 0)}x{d.get('height', 0)}",
                    f"{fps_of(fm.get('p99', 0)):.1f}",
                    f"{fps_of(fm.get('median', 0)):.1f}",
                    f"{fm.get('p99', 0):.2f} ms",
                    f"{rm.get('p99', 0):.2f} ms",
                    f"{sm.get('p99', 0):.2f} ms",
                    f"{gpu_frame.get('p99', 0):.2f} ms",
                    d.get("frames", 0),
                ),
            )
            self.history_paths[iid] = p
            if first_id is None:
                first_id = iid
        if first_id is not None and (select_latest or not self.tree.selection()):
            self.tree.selection_set(first_id)
            self._show_run(self.history_paths[first_id])

    def _on_select_run(self, _event: object) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        p = self.history_paths.get(sel[0])
        if p:
            self._show_run(p)

    def _show_run(self, path: Path) -> None:
        try:
            d = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return
        fm = d.get("frame_ms", {})
        rm = d.get("render_ms", {})
        sm = d.get("sim_ms", {})
        gf = d.get("gpu_ms", {}).get("frame", {}) if isinstance(d.get("gpu_ms"), dict) else {}

        p99_fps = fps_of(fm.get("p99", 0))
        self.kpi_p99_fps[0].configure(
            text=f"{p99_fps:.1f} FPS",
            style="KpiGood.TLabel" if p99_fps >= 60.0 else "KpiWarn.TLabel" if p99_fps >= 30.0 else "Kpi.TLabel",
        )
        self.kpi_p99_fps[1].configure(text=f"frame p99: {fm.get('p99', 0):.2f} ms  (worst {fm.get('worst', 0):.1f} ms)")
        self.kpi_med_fps[0].configure(text=f"{fps_of(fm.get('median', 0)):.1f} FPS")
        self.kpi_med_fps[1].configure(text=f"frame p50: {fm.get('median', 0):.2f} ms")
        self.kpi_render[0].configure(text=f"{rm.get('p99', 0):.2f} ms")
        self.kpi_render[1].configure(text=f"median: {rm.get('median', 0):.2f} ms")
        self.kpi_sim[0].configure(text=f"{sm.get('p99', 0):.2f} ms")
        self.kpi_sim[1].configure(text=f"median: {sm.get('median', 0):.2f} ms")
        self.kpi_gpu[0].configure(text=f"{gf.get('p99', 0):.2f} ms")
        self.kpi_gpu[1].configure(text=f"median: {gf.get('median', 0):.2f} ms")

        prof = path.with_suffix(".profile.txt")
        self.txt_prof.delete("1.0", "end")
        if prof.is_file():
            self.txt_prof.insert("end", prof.read_text(encoding="utf-8", errors="replace"))
        else:
            self.txt_prof.insert("end", f"No profile file found next to {path.name}.\nEnable 'Collect tick & phase profile' when running.")

    def _on_close(self) -> None:
        self._stop_proc()
        self.destroy()


if __name__ == "__main__":
    BenchGui().mainloop()
