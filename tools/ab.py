"""Launch and capture separate retail and port sessions on Windows."""
import os
import sys

if __name__ == "__main__":
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

GAMES = {"retail": "starwarsg.exe", "port": "alamo_game.exe"}
LEGACY_ACTIONS = {"-list": "list-monitors", "-status": "status", "-stop": "stop", "-snap": "snap"}
RUNS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "ab")
ACTIVE = os.path.join(RUNS, "active.json")


def selftest():
    import unittest
    tests = unittest.defaultTestLoader.discover(os.path.dirname(__file__), "test_ab*.py")
    return int(not unittest.TextTestRunner().run(tests).wasSuccessful())


def parse(argv):
    from types import SimpleNamespace

    command, *args = argv
    game = None
    if command != "ab":
        game = command.removesuffix("-tr")
        action = "start"
        for i, arg in enumerate(args):
            if arg.lower() in LEGACY_ACTIONS:
                action = LEGACY_ACTIONS[arg.lower()]
                del args[i]
                break
        args = [action, *([game] if action == "start" else []), *args]

    # Avoid loading argparse and its help formatter on the three polling paths.
    if len(args) == 1 and args[0] in ("status", "list-monitors", "stop"):
        return SimpleNamespace(action=args[0], game=game, force=False)
    import argparse
    import math

    cli = argparse.ArgumentParser(prog="dev.cmd ab", description=__doc__, allow_abbrev=False)
    cli.set_defaults(game=game)
    actions = cli.add_subparsers(dest="action", required=True)
    actions.add_parser("list-monitors")
    actions.add_parser("status")
    actions.add_parser("selftest")
    stop = actions.add_parser("stop")
    stop.add_argument("--force", action="store_true", help="terminate an owned game if close times out")
    start = actions.add_parser("start", allow_abbrev=False)
    start.add_argument("game", choices=GAMES)
    start.add_argument("--mod", "-ModId", action="append", help="vanilla, corpus alias, Workshop ID or folder (repeatable)")
    start.add_argument("--foc-dir", "-FocDir", default=os.getenv("ALAMO_FOC_DATA"))
    start.add_argument("--monitor", "-Monitor", type=int, default=1)
    start.add_argument("--timeout-sec", "-TimeoutSec", type=int, default=180)
    start.add_argument("--settle-sec", "-SettleSec", type=int, default=15)
    start.add_argument("--wait", "-Wait", action="store_true")
    mode = start.add_mutually_exclusive_group()
    mode.add_argument("--restart", "-Restart", action="store_true")
    mode.add_argument("--attach", "-Attach", action="store_true")
    port = start.add_argument_group("port")
    port.add_argument("--preset", choices=("fast", "package", "debug"), default="fast")
    port.add_argument("--build", action="store_true")
    port.add_argument("--port-exe", "-PortExe")
    port.add_argument("--audio", "-PortAudio", choices=("off", "null", "device"))
    port.add_argument("--sim-thread", choices=("inline", "dedicated"))
    port.add_argument("--seed", type=int)
    port.add_argument("--env", help="development build environment name or index")
    port.add_argument("--ab-control-port", type=int, help="enable loopback GPU snaps (0 chooses a free port)")
    port.add_argument("--with-intro", action="store_true")
    port.add_argument("--hidden", action="store_true")
    port.add_argument("--ui-scale", "-UiScale", type=int)
    video = port.add_mutually_exclusive_group()
    video.add_argument("--parity-profile", action="store_true", help="use retail defaults (default)")
    video.add_argument("--inherit-video-options", action="store_true")
    start.add_argument("-ExtraArgs", "--extra-args", nargs=argparse.REMAINDER, default=[])
    snap = actions.add_parser("snap")
    snap.add_argument("--label", "-SnapLabel", default="")
    snap.add_argument("--dir", "-SnapDir")
    snap.add_argument("--every", "-SnapEvery", type=float, default=0)
    snap.add_argument("--count", "-SnapCount", type=int, default=0)
    snap.add_argument("--dedup", action="store_true")
    snap.add_argument("--keep-cursor", action="store_true")
    snap.add_argument("--bring-to-front", action="store_true")
    snap.add_argument("--native", action="store_true", help="require ab_tool (build if stale) instead of GPU or Python fallback")
    snap.add_argument("--preview-width", type=int)
    snap.add_argument("--watch-roi", help="x,y,width,height relative to the game window")
    snap.add_argument("--change-threshold", type=float, help="mark region changes above this mean RGB error")
    import ab_compare
    import ab_video
    import ab_verify
    ab_compare.add_parser(actions)
    ab_video.add_parser(actions)
    ab_verify.add_parser(actions)
    refs = actions.add_parser("refs").add_subparsers(dest="operation", required=True)
    refs.add_parser("list")
    refs.add_parser("show").add_argument("scenario_id")
    promote = refs.add_parser("promote")
    promote.add_argument("session_dir")
    promote.add_argument("scenario_id")
    a = cli.parse_args(args)
    if a.action == "snap" and (a.count < 0 or a.every < 0 or not math.isfinite(a.every)):
        cli.error("provide a non-negative interval and count")
    if a.action == "start":
        if a.ab_control_port is not None and not 0 <= a.ab_control_port <= 65535:
            cli.error("--ab-control-port must be in 0..65535")
        if (a.ab_control_port is not None or a.env is not None) and (a.game != "port" or a.attach or a.preset == "package"):
            cli.error("--ab-control-port and --env require a new development port session")
        if a.timeout_sec <= 0 or a.settle_sec < 0 or a.monitor <= 0:
            cli.error("provide a positive monitor and timeout, and a non-negative settle cap")
        if a.ui_scale is not None and not 100 <= a.ui_scale <= 500:
            cli.error("UI scale must be between 100 and 500")
        if a.seed is not None and not 0 <= a.seed < 2**32:
            cli.error("seed must fit an unsigned 32-bit integer")
        if a.port_exe and os.path.basename(a.port_exe).lower() != GAMES["port"]:
            cli.error("--port-exe must point to alamo_game.exe so all worktrees can detect it")
        reserved = {"steammod", "modpath", "fallbackpath", "screenwidth", "screenheight",
                    "--game", "--video-options", "--width", "--height", "--sim-thread", "--seed", "--ab-control-port", "--env"}
        if a.ab_control_port is not None:
            reserved.add("--png-dir")
        for arg in a.extra_args:
            if arg.partition("=")[0].lower() in reserved:
                cli.error(f"Use the A/B launch options for {arg}, so the session manifest matches the game")
        if "--hidden" in a.extra_args:
            a.extra_args.remove("--hidden")
            a.hidden = True
        if a.hidden and (a.game != "port" or a.attach or a.restart):
            cli.error("only a new port session can run hidden")
        if a.game == "retail" and (a.port_exe or a.audio or a.sim_thread or a.seed is not None or a.build
                                  or a.ui_scale or a.with_intro or a.inherit_video_options or a.preset != "fast"):
            cli.error("port options require start port")
    return a


def mods(values):
    import json
    from pathlib import Path

    corpus = Path(__file__).with_name("modcorpus") / "corpus.json"
    entries = json.loads(corpus.read_text(encoding="utf-8"))["mods"]
    aliases = {m["parity_scenario"].removesuffix("_space"): key
               for key, m in entries.items() if "parity_scenario" in m}
    stack = []
    for value in values or ["tr"]:
        key = value.lower()
        if key in ("none", "vanilla"):
            if len(values) > 1:
                raise ValueError("vanilla cannot be combined with other mods")
            return []
        if key.startswith("modpath=") and value[8:]:
            stack.append("MODPATH=" + value[8:])
        elif value and key not in aliases and not key.isdigit() and Path(value).is_dir():
            stack.append("MODPATH=" + str(Path(value).absolute()))
        else:
            item = aliases.get(key, key.removeprefix("steammod="))
            if not item.isascii() or not item.isdecimal():
                raise ValueError(f"Unknown mod {value!r}. Use a Workshop ID, alias or MODPATH=folder.")
            stack.append("STEAMMOD=" + item)
    return stack


def launch_args(a, foc, stack, monitor, profile):
    if a.game == "retail":
        return [*stack, "WINDOWED", f"SCREENWIDTH={monitor.width}", f"SCREENHEIGHT={monitor.height}", *a.extra_args]
    args = ["--game", str(foc), *stack, "--video-options", str(profile)]
    if not a.with_intro:
        args.append("--no-intro")
    if a.hidden:
        args.append("--hidden")
        if a.ab_control_port is not None:
            args.extend(["--width", str(monitor.width), "--height", str(monitor.height)])
    if a.ab_control_port is not None or a.env is not None:
        args.append("--developer")
    if a.ab_control_port is not None:
        args.extend(["--ab-control-port", str(a.ab_control_port), "--png-dir", str(profile.parent / "shots")])
    for flag, value in (("--audio", a.audio), ("--sim-thread", a.sim_thread), ("--seed", a.seed), ("--env", a.env)):
        if value is not None:
            args.extend([flag, str(value)])
    return args + a.extra_args


def live(desktop, session):
    return bool(session) and desktop.identity(session["pid"]) == (session["exe"], session["created"])


def main_window(desktop, pid, include_minimized=False):
    def area(window):
        x, y, right, bottom = window.rect
        return (right - x) * (bottom - y)

    return max((w for w in desktop.windows(include_minimized) if w.pid == pid and not w.owner),
               key=area, default=None)


def _wait_exit(desktop, session, timeout, poll):
    wait_exit = getattr(desktop, "wait_exit", None)
    if callable(wait_exit):
        return bool(wait_exit(session["pid"], (session["exe"], session["created"]), timeout))
    import time

    deadline = time.monotonic() + timeout
    while live(desktop, session):
        if time.monotonic() >= deadline:
            return False
        time.sleep(poll)
    return True


def stop(desktop, session, force):
    if not session or not session["owned"] or not live(desktop, session):
        raise ValueError("No matching owned session. Close a game started elsewhere manually.")
    pid = session["pid"]
    expected = (session["exe"], session["created"])
    window = main_window(desktop, pid, True)
    if window:
        desktop.close(window.hwnd, pid)
        if _wait_exit(desktop, session, 15, 0.1):
            return
    if live(desktop, session):
        if not force:
            raise ValueError(f"Close PID {pid} manually or use dev.cmd ab stop --force (unsaved progress will be lost).")
        desktop.terminate(pid, expected)
        if not _wait_exit(desktop, session, 5, 0.05):
            raise ValueError(f"PID {pid} did not terminate")


def relaunched(desktop, exe, marker):
    """Never adopt an unrelated game that appeared while the Steam stub was exiting."""
    for pid, name in desktop.processes().items():
        if name == GAMES["retail"]:
            identity = desktop.identity(pid)
            if identity and os.path.normcase(identity[0]) == os.path.normcase(str(exe)):
                if marker in (desktop.command_args(pid) or []):
                    return pid, identity
            raise ValueError(f"Cannot confirm Steam relaunch of PID {pid}. Use --attach.")
    return None


class _LogTail:
    """Incrementally scan an append-only log file without re-reading from offset 0."""

    def __init__(self, path, needle=b"saves: "):
        self._path = path
        self._needle = needle
        self._stream = None
        self._tail = b""
        self._found = False

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        if self._stream is not None:
            self._stream.close()
            self._stream = None

    def found(self):
        if self._found:
            return True
        if self._stream is None:
            try:
                self._stream = self._path.open("rb")
            except FileNotFoundError:
                return False
        keep = len(self._needle) - 1
        while chunk := self._stream.read(65536):
            window = self._tail + chunk
            if self._needle in window:
                self._found = True
                return True
            self._tail = window[-keep:] if keep else b""
        return False


def port_ready(desktop, window, log, *, check_pixels=True):
    if log is not None:
        if isinstance(log, _LogTail):
            if log.found():
                return True
        else:
            with _LogTail(log) as tail:
                if tail.found():
                    return True
    if not check_pixels or desktop.foreground() != window.hwnd:
        return False
    pixels = desktop.capture(window.rect)
    return any(pixels[channel::256].strip(b"\0") for channel in range(3))


def settle(desktop, session, monitor, timeout, cap, log=None, marker=None):
    from contextlib import nullcontext
    from pathlib import Path
    import time

    deadline = time.monotonic() + timeout
    appeared = until = previous = None
    with (_LogTail(log) if log is not None else nullcontext()) as log_tail:
        while time.monotonic() < deadline:
            if not live(desktop, session):
                if not marker:
                    raise ValueError(f"{session['game']} exited during startup")
                replacement = relaunched(desktop, Path(session["exe"]), marker)
                if not replacement:
                    time.sleep(0.25)
                    continue
                pid, (exe, created) = replacement
                session.update(pid=pid, exe=exe, created=created)
                appeared = until = previous = None
            window = main_window(desktop, session["pid"], True)
            if window:
                moved = desktop.place(window.hwnd, monitor)
                if until is None:
                    appeared = time.monotonic()
                    until = appeared + cap
                    desktop.focus(window.hwnd)
                if not moved and previous == window.hwnd:
                    check_pixels = log_tail is None or (time.monotonic() - appeared) >= min(cap * 0.5, 5.0)
                    if session["game"] == "retail" or port_ready(desktop, window, log_tail, check_pixels=check_pixels):
                        return window.hwnd
                if time.monotonic() >= until:
                    print("Settle limit reached. Check the game before capturing.", file=sys.stderr)
                    return window.hwnd
                previous = None if moved else window.hwnd
            else:
                previous = None
            time.sleep(0.25)
    raise ValueError(f"Timed out waiting for {session['game']} window")


def active(desktop, game):
    try:
        with open(ACTIVE, encoding="utf-8") as stream:
            import json
            session = json.load(stream)
    except FileNotFoundError:
        return None
    if (game is None or session["game"] == game) and live(desktop, session):
        return session
    return None


def status(desktop, game, session):
    import json

    processes = desktop.processes()
    result = []
    for target in [game] if game else GAMES:
        pids = [pid for pid, name in processes.items() if name == GAMES[target]]
        current = session if session and session["game"] == target else None
        if current and current["pid"] not in pids:
            pids.append(current["pid"])
        result.append(dict(game=target, processes=pids, windows=[pid for pid in pids if main_window(desktop, pid)],
                           launchedPid=current["pid"] if current and current["owned"] else None,
                           session=current["dir"] if current else None))
    print(json.dumps(result[0] if game else result))


def build_dir(preset="fast"):
    import json
    from pathlib import Path

    root = Path(__file__).resolve().parents[1]
    presets = json.loads((root / "CMakePresets.json").read_text(encoding="utf-8")).get("configurePresets", [])
    by_name = {entry["name"]: entry for entry in presets}

    def binary_dir(node):
        if not node:
            return None
        if "binaryDir" in node:
            return node["binaryDir"]
        parents = node.get("inherits", [])
        for parent in ([parents] if isinstance(parents, str) else parents):
            found = binary_dir(by_name.get(parent))
            if found:
                return found
        return None

    entry = by_name.get(preset)
    found = None if not entry or entry.get("hidden") else binary_dir(entry)
    if not found:
        raise ValueError(f"Unknown CMake preset: {preset}")
    return Path(os.path.normpath(found.replace("${sourceDir}", str(root))))


def video_tool(name, *, build=True):
    from pathlib import Path

    if name == "ab_tool" and os.getenv("ALAMO_AB_TOOL"):
        return Path(os.environ["ALAMO_AB_TOOL"])
    root = Path(__file__).resolve().parents[1]
    exe = build_dir("fast") / "bin" / (name + ".exe")
    if not build:
        return exe
    sources = Path(__file__).parent / "video"
    codec = [
        root / "engine/render/include/alamo/render/png.hpp",
        root / "engine/render/src/png.cpp",
    ]
    if name == "ab_tool":
        inputs = [
            *sources.glob("ab_*.*pp"),
            sources / "com.hpp",
            *codec,
            root / "engine/assets/src/png_decode.hpp",
            root / "engine/assets/src/png_decode.cpp",
            root / "engine/assets/src/texture.cpp",
        ]
    else:
        inputs = [sources / "framegrab.cpp", sources / "com.hpp", *codec]
    exe_mtime = exe.stat().st_mtime_ns if exe.is_file() else -1
    stale = exe_mtime < 0 or any(path.is_file() and path.stat().st_mtime_ns > exe_mtime for path in inputs)
    if stale:
        import dev

        if dev.main(["build", name]):
            raise ValueError(f"Could not build {name}")
    return exe


def run(a):
    if a.action == "selftest":
        return selftest()
    if a.action == "verify":
        from pathlib import Path
        from ab_verify import verify
        return verify(a, video_tool("ab_tool"), Path(RUNS), mods(a.mod) if a.mod else None)
    if a.action == "compare":
        from pathlib import Path
        from ab_compare import compare
        return compare(a, video_tool("ab_tool"), Path(RUNS) / "reports")
    if a.action == "extract-video":
        from pathlib import Path
        from ab_video import extract_video
        extract_video(a, video_tool("framegrab"), Path(RUNS), mods(a.mod))
        return 0
    if a.action == "refs":
        from pathlib import Path
        from ab_refs import refs
        refs(a.operation, Path(a.session_dir) if a.operation == "promote" else None, getattr(a, "scenario_id", None))
        return 0

    import ab_win32 as desktop
    if a.action == "list-monitors":
        for m in desktop.monitors():
            print(f"{m.index}  {m.name}  {m.width}x{m.height} at ({m.x},{m.y})  {m.dpi} DPI"
                  + ("  primary" if m.primary else ""))
        return 0
    if a.action == "status":
        status(desktop, a.game, active(desktop, a.game))
        return 0
    if a.action == "stop" and not active(desktop, a.game):
        targets = [GAMES[a.game]] if a.game else GAMES.values()
        for pid, name in desktop.processes().items():
            if name in targets:
                raise ValueError(f"PID {pid} was started elsewhere. Close it manually.")
        return 0
    return control(a, desktop)


def main(options):
    try:
        return run(options)
    except (ValueError, OSError, RuntimeError) as exc:
        print(f"dev.cmd ab: {exc}", file=sys.stderr)
        return 1


def start_steam(desktop):
    import time

    if "steam.exe" in desktop.processes().values():
        return
    os.startfile("steam://open/main", show_cmd=0)
    deadline = time.monotonic() + 60
    while "steam.exe" not in desktop.processes().values():
        if time.monotonic() >= deadline:
            raise ValueError("Steam did not start within 60 seconds")
        time.sleep(0.25)


def spawn(desktop, exe, args, log):
    import subprocess

    if log is None:
        start_steam(desktop)
        return desktop.launch_retail(exe, args)
    print(f"Port log: {log}", flush=True)
    with log.open("wb") as stream:
        return subprocess.Popen([exe, *args], cwd=exe.parent, stdin=subprocess.DEVNULL, stdout=stream,
                                stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW).pid


def session_target(a, desktop, current):
    from pathlib import Path
    from ab_guards import ensure_alone

    processes = desktop.processes()
    if a.attach:
        candidates = [pid for pid, name in processes.items() if name == GAMES[a.game]]
        if len(candidates) != 1:
            raise ValueError(f"Expected one running {a.game} game, found {len(candidates)}")
        pid = candidates[0]
        ensure_alone(processes, pid)
        identity = desktop.identity(pid)
        if not identity:
            raise ValueError(f"Cannot verify PID {pid}")
        return Path(identity[0]), pid

    if a.restart and current:
        stop(desktop, current, False)
        processes = desktop.processes()
    ensure_alone(processes)
    if not a.foc_dir or not Path(a.foc_dir).is_dir():
        raise ValueError("Set ALAMO_FOC_DATA in dev.local.cmd or pass --foc-dir.")
    if a.game == "retail":
        exe = Path(a.foc_dir) / "StarWarsG.exe"
    else:
        if a.build:
            import dev

            if dev.main(["build", "--preset", a.preset, "alamo_game"]):
                raise ValueError("Port build failed")
        exe = Path(a.port_exe) if a.port_exe else build_dir(a.preset) / "bin/alamo_game.exe"
    if not exe.is_file():
        raise ValueError(f"Missing {exe}. Use --build for the port or check --foc-dir for retail.")
    return exe.resolve(), None


def start(a, desktop, current, hold_session):
    from datetime import datetime
    from pathlib import Path
    import json
    import secrets
    from ab_guards import ensure_alone
    from ab_refs import video_profile, write_session

    monitors = desktop.monitors()
    if a.monitor > len(monitors):
        raise ValueError("Invalid monitor. See dev.cmd ab list-monitors.")
    monitor = monitors[a.monitor - 1]
    stack = [] if a.attach else mods(a.mod)
    exe, pid = session_target(a, desktop, current)
    foc = Path(a.foc_dir).resolve() if a.foc_dir else exe.parent
    run = Path(RUNS) / datetime.now().strftime(f"%Y%m%d-%H%M%S-%f-{a.game}")
    run.mkdir(parents=True)
    profile = log = marker = None
    if not a.attach and a.game == "port":
        profile = video_profile(run, monitor, a.inherit_video_options, a.ui_scale)
        log = run / "port.log"
        a.sim_thread = a.sim_thread or "inline"
        if a.seed is None:
            a.seed = secrets.randbits(32)
    args = [] if a.attach else launch_args(a, foc, stack, monitor, profile)
    if not a.attach and a.game == "retail":
        marker = "ALAMO_AB=" + secrets.token_hex(12)
        args.append(marker)
    manifest = write_session(run, a.game, exe, foc, stack, monitor, a.sim_thread, a.seed, profile,
                             attached=a.attach, args=args, hidden=a.hidden)
    if not a.attach:
        ensure_alone(desktop.processes())
        pid = spawn(desktop, exe, args, log)
    identity = desktop.identity(pid)
    if not identity and not marker:
        raise ValueError(f"PID {pid} exited before startup. Check {run}.")
    if identity and os.path.normcase(identity[0]) != os.path.normcase(str(exe)):
        raise ValueError(f"PID {pid} no longer points to {exe}")
    owned = not a.attach or bool(current and current["owned"] and current["pid"] == pid and live(desktop, current))
    session = dict(game=a.game, pid=pid, created=identity[1] if identity else None,
                   exe=identity[0] if identity else str(exe), dir=str(run), owned=owned, hidden=a.hidden)
    print(f"{a.game} PID {pid}, {monitor.width}x{monitor.height}. Session: {run}", flush=True)
    try:
        if not a.hidden:
            session["hwnd"] = settle(desktop, session, monitor, a.timeout_sec, a.settle_sec, log, marker)
            hold_session(session["pid"])
        if a.ab_control_port is not None:
            from ab_control import listening_port
            session["ab_control_port"] = listening_port(log, a.timeout_sec, lambda: live(desktop, session))
            print(f"GPU snap enabled on 127.0.0.1:{session['ab_control_port']}")
    finally:
        # Keep the identity for a later stop even if placement or readiness failed.
        if live(desktop, session):
            manifest.update(session)
            (run / "session.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            pending = run / "active.tmp"
            pending.write_text(json.dumps(session), encoding="utf-8")
            pending.replace(ACTIVE)
    return session


def native_snap(a, tool, window, run, folder):
    import json
    import subprocess
    from datetime import datetime, timezone
    from ab_refs import record_snap

    cmd = [tool, "capture", "--hwnd", str(window.hwnd), "--pid", str(window.pid), "--guard", "--out", folder]
    if a.count:
        cmd.extend(["--count", str(a.count)])
    if a.every:
        cmd.extend(["--every", str(a.every)])
    if a.dedup:
        cmd.append("--dedup")
    for option in ("preview_width", "watch_roi", "change_threshold"):
        value = getattr(a, option)
        if value is not None:
            cmd.extend(["--" + option.replace("_", "-"), str(value)])
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True, encoding="utf-8",
                          creationflags=subprocess.CREATE_NO_WINDOW) as process:
        try:
            for line in process.stdout:
                frame = json.loads(line)
                if frame.pop("schema", None) != "alamo.ab_capture" or frame.pop("version", None) != 1:
                    raise ValueError("Unexpected capture format. Rebuild with dev.cmd build ab_tool.")
                date = datetime.fromtimestamp(frame.pop("epoch_ms") / 1000, timezone.utc)
                path = folder / frame.pop("path")
                if "preview" in frame:
                    preview = folder / frame["preview"]
                    frame["preview"] = str(preview.relative_to(run) if preview.is_relative_to(run) else preview)
                if a.watch_roi:
                    frame.update(watch_roi=a.watch_roi, change_threshold=a.change_threshold or 0)
                record_snap(run, path, date.isoformat(timespec="milliseconds"), a.label, **frame)
                print(path, flush=True)
        except (OSError, ValueError, KeyError, KeyboardInterrupt):
            process.terminate()
            raise
        if process.wait():
            raise ValueError("Native capture stopped. See ab_tool diagnostic above.")


def snap(a, desktop, session):
    import re
    from datetime import datetime
    from pathlib import Path
    from ab_guards import Burst, check_capture
    from ab_refs import record_snap

    if not session:
        raise ValueError("No active session. Start a game here or use start retail|port --attach.")
    run = Path(session["dir"])
    folder = Path(a.dir).resolve() if a.dir else run / "shots"
    folder.mkdir(parents=True, exist_ok=True)
    native = a.native or a.preview_width is not None or a.watch_roi is not None or a.change_threshold is not None
    if not native and session.get("ab_control_port"):
        import ab_control
        return ab_control.snap(a, desktop, session, folder, lambda: live(desktop, session))
    tool = video_tool("ab_tool", build=native)
    if native and not tool.is_file():
        raise ValueError(f"Missing {tool}. Rebuild with dev.cmd build ab_tool.")
    label = re.sub(r"[^\w-]+", "-", a.label)
    burst = Burst(a.dedup)
    for taken in burst.samples(a.count, a.every):
        window = main_window(desktop, session["pid"])
        if not window or not live(desktop, session):
            raise ValueError("No visible game window for this session")
        check_capture(desktop, window, a.bring_to_front, a.keep_cursor or taken > 0)
        if tool.is_file():
            return native_snap(a, tool, window, run, folder)
        now = datetime.now().astimezone()
        pixels = desktop.capture(window.rect)
        if burst.changed(pixels):
            name = now.strftime("%Y%m%d-%H%M%S-%f") + f"_{label}_{session['game']}.png"
            path = folder / name
            path.write_bytes(desktop.png(window.rect, pixels))
            record_snap(run, path, now.isoformat(), a.label, window.rect)
            print(path, flush=True)


def control(a, desktop):
    import time
    from ab_guards import desktop_slot

    with desktop_slot(hidden=a.action == "start" and a.hidden) as hold_session:
        session = active(desktop, a.game)
        if a.action == "stop":
            stop(desktop, session, a.force)
            os.remove(ACTIVE)
        elif a.action == "snap":
            snap(a, desktop, session)
        else:
            session = start(a, desktop, session, hold_session)
    if a.action == "start" and a.wait:
        while live(desktop, session):
            time.sleep(0.25)
    return 0


if __name__ == "__main__":
    sys.exit(main(parse(["ab", *sys.argv[1:]])))
