#!/usr/bin/env python3
"""#2210, #2211: a replay that is stopped, stepped and watched in Lua scripts has the CRC log of one that is not.

  python -I check_lua_debug.py --host alamo_headless.exe --out DIR [--session NAME]... [--campaign NAME]
                               [--script PATH]... [--stops N] [--ticks N] [--game DIR] [MODPATH=...]...

For each session: save a running game and record its orders, replay them, then replay them again with --lua-debug-wait
and a debugger client attached. The client sets breakpoints on every fourth line of a few scripts, reads the stack and the
variables at each stop, evaluates expressions, and then steps or continues. It clears a script's breakpoints after N stops
so that the run finishes at full speed. Each script has to stop at least once.

Sessions: skirmish and story need no game data (save_run.hpp "synthetic"). foc and galactic need it. The scripts of
another campaign or a mod are named with --script: a file, or a path below Data\\Scripts that the game's data holds.
"""
import argparse
import collections
import json
import os
import re
import socket
import subprocess
import sys
import time
from pathlib import Path

LISTENING = re.compile(r"Lua debugger: listening on 127\.0\.0\.1:(\d+)")
REPLY_SECONDS = 30
EXIT_SECONDS = 30         # from the end of the run to the end of the process, with the client still connected
LINES_PER_BREAKPOINT = 4  # steps reach the lines between
STOPS_PER_LINE = 3        # a loop must not use up the stops of the lines after it
UNREAD_SCRIPT_LINES = 2000  # lines to ask for when the script is not a file here
TABLES_PER_SCOPE = 5      # tables opened one level down

# name: (arguments that start and save it, ticks to replay, scripts)
SESSIONS = {
    # Tactical AI plans, whose threads are coroutines, and a free store.
    "skirmish": (["--save-session", "skirmish", "--campaign", "synthetic", "--save-when", "battle", "--save-at", "25"], 500,
                 ["Data\\Scripts\\AI\\SpaceMode\\SkirmishDestroy.lua", "Data\\Scripts\\FreeStore\\SkirmishFreeStore.lua"]),
    # A story script and object scripts, with recorded orders.
    "story": (["--save-session", "synthetic", "--save-at", "30"], 300,
              ["Data\\Scripts\\Story\\Story_Save_Test.lua", "Data\\Scripts\\GameObject\\Save_Test_Object.lua"]),
    "foc": (["--save-session", "skirmish", "--campaign", "foc", "--save-when", "battle", "--save-at", "600"], 600,
            ["Data\\Scripts\\AI\\SpaceMode\\MoveToLocationRush.lua", "Data\\Scripts\\FreeStore\\BusyTacticalFreeStore.lua"]),
    "galactic": (["--save-session", "galactic", "--story", "--save-at", "300"], 300,
                 ["Data\\Scripts\\FreeStore\\GalacticFreeStore.lua"]),
}


class Failure(Exception):
    pass


class Refused(Failure):
    pass


class Client:
    """The Debug Adapter Protocol requests of one attached client."""

    def __init__(self, port, deadline):
        self.deadline = deadline
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=REPLY_SECONDS)
        self.received = b""
        self.events = collections.deque()
        self.sequence = 0

    def close(self):
        self.socket.close()

    def read(self, until, waiting_for):
        """The next message, or None when the run ended and closed the connection."""
        while True:
            head, separator, rest = self.received.partition(b"\r\n\r\n")
            if separator:
                size = int(head.removeprefix(b"Content-Length: "))
                if len(rest) >= size:
                    self.received = rest[size:]
                    return json.loads(rest[:size])
            try:
                self.socket.settimeout(max(0.01, until - time.monotonic()))
                chunk = self.socket.recv(65536)
            except TimeoutError:
                raise Failure(f"timed out waiting for {waiting_for}") from None
            except ConnectionResetError:
                chunk = b""
            if not chunk:
                return None
            self.received += chunk

    def ask(self, command, **arguments):
        self.sequence += 1
        body = json.dumps({"seq": self.sequence, "type": "request", "command": command, "arguments": arguments}).encode()
        self.socket.settimeout(REPLY_SECONDS)
        self.socket.sendall(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        until = min(self.deadline, time.monotonic() + REPLY_SECONDS)
        while True:
            message = self.read(until, f"the reply to '{command}'")
            if message is None:
                raise Failure(f"the debugger closed the connection instead of answering '{command}'")
            if message["type"] == "event":
                self.events.append(message)
                continue
            if message["request_seq"] != self.sequence or not message["success"]:
                raise Refused(f"'{command}' failed: {message.get('message', message)}")
            return message.get("body", {})

    def event(self, name):
        """The body of the next event, which has to be `name`. None when the run ended."""
        message = self.events.popleft() if self.events else self.read(self.deadline, f"a '{name}' event")
        if message is None:
            return None
        if message.get("event") == "terminated":
            return None
        if message.get("event") != name:
            raise Failure(f"expected a '{name}' event, got {message}")
        return message.get("body", {})


class Script:
    """The breakpoints of one script, until enough stops."""

    def __init__(self, path, stops):
        self.path = path
        self.name = re.split(r"[\\/]", path)[-1].rsplit(".", 1)[0].lower()
        self.stops_left = stops
        self.line_stops = collections.Counter()
        self.functions = collections.Counter()
        self.on_disk = Path(path).is_file()
        count = len(Path(path).read_bytes().splitlines()) if self.on_disk else UNREAD_SCRIPT_LINES
        self.lines = set(range(1, count + 1, LINES_PER_BREAKPOINT))

    def set_breakpoints(self, client):
        # every other one has a condition, which is true
        wanted = [{"line": n, "condition": "missing == nil" if i % 2 else ""} for i, n in enumerate(sorted(self.lines))]
        given = client.ask("setBreakpoints", source={"path": self.path}, breakpoints=wanted)["breakpoints"]
        if len(given) != len(wanted):
            raise Failure(f"asked for {len(wanted)} breakpoints in {self.path}, got {len(given)}")
        if self.on_disk:  # the debugger has checked the lines and moved them to the next ones with code
            self.lines = {b["line"] for b in given if b["verified"]}
            if wanted and not self.lines:
                raise Failure(f"no breakpoint in {self.path} was accepted: {given[0].get('message')}")

    def stopped(self, client, line, function):
        self.functions[function] += 1
        self.line_stops[line] += 1
        self.stops_left -= 1
        if self.stops_left == 0:
            self.lines.clear()
        elif self.line_stops[line] == STOPS_PER_LINE:
            self.lines.discard(line)
        else:
            return
        self.set_breakpoints(client)


def read_stop(client):
    """Read what an editor shows at a stop. Returns the frames and the number of variables read."""
    frames = client.ask("stackTrace", threadId=1)["stackFrames"]
    if not frames:
        raise Failure("a stopped script has no stack")
    read = 0
    for frame in frames:
        for scope in client.ask("scopes", frameId=frame["id"])["scopes"]:
            variables = client.ask("variables", variablesReference=scope["variablesReference"])["variables"]
            tables = [v for v in variables if v["variablesReference"] > 0][:TABLES_PER_SCOPE]
            read += len(variables)
            for table in tables:
                read += len(client.ask("variables", variablesReference=table["variablesReference"])["variables"])
    return frames, read


def evaluate(client, frame):
    """A watch and a condition's worth of reading, and two expressions that would change the run."""
    client.ask("evaluate", expression="missing == nil and 1 + 1 .. ''", frameId=frame["id"], context="watch")
    for refused in ("missing = 1", "tostring(1)"):
        try:
            client.ask("evaluate", expression=refused, frameId=frame["id"], context="repl")
        except Refused:
            continue
        raise Failure(f"the debugger evaluated '{refused}'")


def go_on(client, stop):
    """Leave stop number `stop`: every kind of step in turn, then on to the next breakpoint."""
    client.ask(("stepIn", "next", "stepOut", "continue")[stop % 4], threadId=1)


def debug_run(client, scripts):
    """Attach, stop in `scripts` and stay attached until the run ends."""
    client.ask("initialize", adapterID="alamo-lua", linesStartAt1=True, columnsStartAt1=True)
    if client.event("initialized") is None:
        raise Failure("the run ended before the debugger was set up")
    client.ask("attach")
    for script in scripts:
        script.set_breakpoints(client)
    client.ask("setExceptionBreakpoints", filters=["all"])
    client.ask("configurationDone")
    reasons = collections.Counter()
    variables = 0
    while (stop := client.event("stopped")) is not None:
        frames, read = read_stop(client)
        evaluate(client, frames[0])
        reasons[stop["reason"]] += 1
        variables += read
        if stop["reason"] != "breakpoint":  # anywhere
            go_on(client, reasons.total())
            continue
        top = frames[0]
        name = top.get("source", {}).get("name", "").rsplit(".", 1)[0].lower()
        script = next((s for s in scripts if s.name == name), None)
        if script is None:
            raise Failure(f"stopped outside the scripts with breakpoints: {top}")
        script.stopped(client, top["line"], top["name"])
        go_on(client, reasons.total())
    return reasons, variables


class Check:
    def __init__(self, options, name):
        self.start, ticks, scripts = SESSIONS[name]
        if name == "galactic":
            self.start = ["--campaign", options.campaign, *self.start]  # --save-at and its file come last
        self.ticks = options.ticks or ticks
        self.script_paths = options.script or scripts
        self.stops = options.stops
        self.scripts = []
        self.name = name
        self.host = str(options.host.resolve())
        self.data = (["--game", options.game] if options.game else []) + options.mod_args
        self.out = (options.out / name).resolve()
        self.deadline = time.monotonic() + options.timeout
        # The synthetic skirmish writes its game data to %TEMP%: give it a folder that no other test uses.
        self.temp = self.out / "temp"
        self.temp.mkdir(parents=True, exist_ok=True)
        self.environment = os.environ | {"TEMP": str(self.temp), "TMP": str(self.temp)}

    def fresh(self, name):
        path = self.out / name
        path.unlink(missing_ok=True)
        return path

    def spawn(self, log, *arguments):
        command = [self.host, *map(str, arguments), *self.data]
        with log.open("wb") as output:
            return subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT, env=self.environment)

    def finish(self, process, step):
        try:
            code = process.wait(max(0.01, self.deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            raise Failure(f"{step} did not finish in time") from None
        if code != 0:
            raise Failure(f"{step} exited with {code}")

    def run_host(self, step, *arguments):
        """Run alamo_headless to its end. The last lines of its log are printed when it fails."""
        log = self.out / f"{step}.log"
        process = self.spawn(log, *arguments)
        try:
            self.finish(process, step)
        except Failure:
            print_tail(log)
            raise
        finally:
            stop_process(process)

    def run_debugged(self, *arguments):
        log = self.out / "debugged.log"
        process = self.spawn(log, *arguments, "--lua-debug-wait", "0")
        client = None
        try:
            client = Client(self.wait_for_port(process, log), self.deadline)
            result = debug_run(client, self.scripts)
            self.deadline = min(self.deadline, time.monotonic() + EXIT_SECONDS)
            self.finish(process, "the debugger closed the connection, but the debugged replay")
            return result
        except (Failure, OSError) as error:
            print_tail(log)
            raise Failure(f"{error} (exit code {process.poll()})") from None
        finally:
            if client:
                client.close()
            stop_process(process)

    def wait_for_port(self, process, log):
        while time.monotonic() < self.deadline:
            ended = process.poll() is not None
            if match := LISTENING.search(log.read_text("utf-8", "replace")):
                return int(match[1])
            if ended:
                raise Failure("the debugged replay ended before it listened for a debugger")
            time.sleep(0.02)
        raise Failure("the debugged replay did not listen for a debugger in time")

    def find_script(self, path):
        written = self.temp / "alamo_a1_skirmish_ai" / path  # skirmish_run.cpp synthetic_session
        return str(written) if written.is_file() else path

    def run(self):
        save, orders = self.fresh("start.alsv"), self.fresh("orders.acmd")
        plain, debugged = self.fresh("plain.crc"), self.fresh("debugged.crc")
        self.run_host("record", *self.start, save, "--ticks", self.ticks, "--record-orders", orders, "--workers", 0)
        if not save.exists() or not orders.exists():
            print_tail(self.out / "record.log")
            raise Failure("the recording run made no save")
        self.scripts = [Script(self.find_script(path), self.stops) for path in self.script_paths]
        replay = ["--load", save, "--replay", orders, "--ticks", self.ticks, "--workers", 4, "--crc-out"]
        self.run_host("plain", *replay, plain)
        reasons, variables = self.run_debugged(*replay, debugged)

        for script in self.scripts:
            hit = ", ".join(f"{function} {count}" for function, count in script.functions.items())
            print(f"{self.name}: {script.path}: {sum(script.functions.values())} stops ({hit or 'none'})")
        if missed := [s.path for s in self.scripts if not s.functions]:
            raise Failure(f"no breakpoint was hit in {', '.join(missed)}")
        if not reasons["step"]:
            raise Failure("no step ended in a script")
        if not variables:
            raise Failure("no stop had a variable to read")
        records = self.compare(plain, debugged)
        print(f"{self.name}: ok, {', '.join(f"{n} {reason}" for reason, n in reasons.items())} stops, {variables} variables read, {records} CRC records the same")

    def compare(self, plain, debugged):
        """The CRC logs without their comments, which name files. Returns the number of tick records."""
        logs = [[line for line in path.read_bytes().splitlines() if not line.startswith(b"#")] for path in (plain, debugged)]
        records = sum(line[:1].isdigit() for line in logs[0])
        if records <= self.ticks:
            raise Failure(f"the plain replay wrote {records} CRC records for {self.ticks} ticks")
        if logs[0] != logs[1]:
            # names the first tick and system that differ
            subprocess.run([self.host, "--compare", plain, debugged], stdin=subprocess.DEVNULL, timeout=60, check=False)
            raise Failure(f"stopping at breakpoints changed the CRC log: {plain} {debugged}")
        return records


def stop_process(process):
    if process.poll() is None:
        process.kill()
        process.wait(REPLY_SECONDS)


def print_tail(log):
    print(f"--- end of {log}")
    print("\n".join(log.read_text("utf-8", "replace").splitlines()[-15:]))
    print("---")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", required=True, type=Path, help="alamo_headless.exe of a development build")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--session", action="append", choices=SESSIONS, help="default: skirmish and story")
    parser.add_argument("--campaign", default="Sandbox_Heart_Of_The_Maw_Underworld", help="of the galactic session")
    parser.add_argument("--script", action="append", help="where to stop (default: the session's own list)")
    parser.add_argument("--stops", type=int, default=200, help="stops per script")
    parser.add_argument("--ticks", type=int, help="ticks to replay")
    parser.add_argument("--timeout", type=float, default=240, help="seconds for one session")
    parser.add_argument("--game", help="game data folder (default: ALAMO_FOC_DATA)")
    parser.add_argument("mod_args", nargs="*", metavar="MODPATH=...")
    options = parser.parse_args()
    if options.stops < 1:
        parser.error("--stops must be at least 1")
    if unknown := [a for a in options.mod_args if "=" not in a]:
        parser.error(f"unexpected argument: {unknown[0]}")
    sys.stdout.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
    for name in options.session or ["skirmish", "story"]:
        try:
            Check(options, name).run()
        except (Failure, OSError) as error:
            print(f"FAIL: {name}: {error}")
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
