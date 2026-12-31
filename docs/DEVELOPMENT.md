# Development

How to build, test, package and land changes. The C++20 engine builds with the pinned clang-cl for Windows x64, and the Rust Command
Center launcher uses the Windows MSVC target. `AGENTS.md` is the short version for coding agents.

Code, tools and other documents cite this file by heading, as `docs/DEVELOPMENT.md "Test slots"`, so a heading's text
is part of the contract: do not rename a heading that is cited.

## Build and test

Open PowerShell in the project root.

- **First-time setup.** Install 64-bit Python 3.10 or newer and run `.\toolchain\2_setup.cmd`. It downloads the
  compiler, Windows SDK, CMake, Ninja, Rust and engine dependencies into `toolchain\`, and prompts for the Microsoft
  license when installing MSVC.
- **After a toolchain change.** `.\dev.cmd doctor` names what a checkout lacks. Run `.\toolchain\2_setup.cmd` again: it
  installs only what is missing. A linked worktree has no toolchain of its own. `dev.cmd worktree take` links it
  ("Worktree pool"). For a worktree made another way, run the setup in the main checkout, then link each missing folder:
  `New-Item -ItemType Junction -Path toolchain\llvm-22.1.8 -Target <main checkout>\toolchain\llvm-22.1.8`.
- **One command.** `dev.cmd` is the one development command; `.\dev.cmd help` lists everything. It is a thin shim over
  `tools\dev.py`, which passes your arguments to CMake, CTest and the suite runner unchanged.
- **Build trees** come from `CMakePresets.json`: `fast` is `build\` (the default) and `full` is `build-full\`.
- **Quoting.** `cmd` reads `|`, `&`, `<` and `>` in an argument before `dev.py` sees it, so keep double quotes around
  such an argument all the way to `cmd`. In PowerShell, wrap the double-quoted argument in single quotes:
  `.\dev.cmd test -R '"alamo_skills|alamo_dev_selftest"'`. In `cmd`, plain double quotes are enough.

| Command | Result |
| --- | --- |
| `.\dev.cmd doctor` | Report the toolchain, SDK, dependencies and game-data settings, with the fix for anything missing |
| `.\dev.cmd check` | Build with warnings as errors and run the synthetic suite: the check every change needs, and what CI runs |
| `.\dev.cmd check --quick` | The same without tests labelled `slow` (the inner loop) |
| `.\dev.cmd check --target alamo_core_tests` | Build one target and run only the tests whose names start with it |
| `.\dev.cmd check --preset debug` | Build with Debug assertions enabled in `build\debug\` and run the synthetic suite, each test with four times its time limit |
| `.\dev.cmd check --preset package` | Build the configuration `dev.cmd package` ships in `build-package\` and run the synthetic suite on it. Then `.\dev.cmd suite retail --preset package` and `.\dev.cmd suite vulkan --preset package` run those suites on the same build |
| `.\dev.cmd check --preset full` | Fresh configure and clean build in `build-full\`, then every suite |
| `.\toolchain\2_setup.cmd --check` | Verify installed dependencies offline |
| `.\dev.cmd configure` | Generate the Release build in `build\` |
| `.\dev.cmd build` | Compile the engine, tools, and C++ tests |
| `.\dev.cmd build alamo_game` | Compile the game and its dependencies |
| `.\dev.cmd suite synthetic` | Run the required synthetic suite and print the per-suite report |
| `.\dev.cmd suite synthetic --fast` | The same without tests labelled `slow` (the inner loop) |
| `.\dev.cmd suite all` | Run every suite; retail and Vulkan entries skip with a reason when the machine lacks them |
| `.\dev.cmd suite retail` | Run the retail-data suite; missing game data fails the run |
| `.\dev.cmd suite retail --fast` | Run the retail-data suite without `slow` entries (>~20–30 s) for fast iteration (`vulkan --fast` does the same for Vulkan) |
| `.\dev.cmd suite validation` | Run the game's smoke scenes under synchronization and GPU-assisted validation ("Test suites"); a validation error or warning fails the run |
| `.\dev.cmd test -R alamo_core_tests` | Run CTest directly with any CTest options |
| `.\dev.cmd package --commit <sha>` | Build that commit (it must be `HEAD`, with a clean tree) and stage an internal package outside the checkout ("Internal packages") |
| `.\dev.cmd train-profile` | Play the training scenes on a counting build and write `cmake\package.profdata`, which packages are optimised with ("Package profile") |
| `.\dev.cmd build-report --preset full` | Show where that tree's last build spent its time: wall and CPU seconds, the costliest targets and files (`tools\build_report.py`) |
| `.\dev.cmd launcher` | Build `launcher\target\release\command-center.exe` and stage a copy in `build\bin\command-center.exe` |
| `.\dev.cmd launcher-test` | Run the launcher tests |
| `.\dev.cmd play` | Launch `build\bin\command-center.exe` against `build\bin\alamo_game.exe` (builds missing binaries first; `--build` forces a rebuild; extra args go to Command Center) |
| `.\dev.cmd sync` | Fast-forward local `main` to `origin/main` and rebuild `build\bin\` (`alamo_game`, `alamo_mod_check`, `Play.exe`, `command-center.exe`; `--no-build` skips the rebuild) |
| `.\dev.cmd worktree take <branch>` | Switch a pool worktree that is already built to a branch and print its path ("Worktree pool"; also `release`, `status` and `audit`) |
| `.\dev.cmd land [PR]` | Wait for a pull request's `landing` run, squash-merge the head it checked and sync local `main` ("Automatic landing"; `--no-build` skips the rebuild) |

A failed step prints the first meaningful diagnostic, the toolchain and commit, a command that reproduces it, the elapsed time and the log path. Every run's log is in `build\logs\`, and `build\logs\dev-last.json` holds the last result.

On Windows each development command owns a job containing its workers. Cancelling the command or stopping a
shell it watches ends that job and frees its test slot. Other runs keep going. A successful `play`, `port-tr` or
`retail-tr` leaves the interactive session running. The standalone suite runner also owns its workers.

Project code compiles with `/WX`. Configure with `-DALAMO_WARNINGS_AS_ERRORS=OFF` to see a warning backlog without stopping.

To play and test mods directly from the build tree without making a test package, run `.\dev.cmd play` or double-click `build\bin\command-center.exe` (staged by `.\dev.cmd launcher` and `.\dev.cmd sync`). When `command-center.exe` sits next to `alamo_game.exe`, it automatically targets that build instead of an older remembered path. To keep your local `main` checkout and `build\bin\` inline with GitHub after pull requests merge, run `.\dev.cmd sync`.

## Game logs

Each game run creates a separate `%LOCALAPPDATA%\alamo\logs\engine-*.log` file. The engine keeps the newest five
runs and leaves files open in other games alone. Command Center also keeps its own console capture.
Each file line gives UTC time, Windows thread ID, the last completed simulation tick, level and channel.

The file and the 200 recent lines default to Info. Use `--log jobs=debug,vk=warn` to change channels or
`--log "*=trace"` to change the default. Levels are trace, debug, info, warn and error. The console
continues to show warnings and errors. The file writer flushes warnings and errors. Use `--log-flush`
to flush every line. If the disk stalls and the queue fills, the writer reports a gap in the file.

## Developer console

Launch `build\bin\alamo_game.exe --developer` and press the grave accent key to open or close the console.
Escape closes it. Use Tab for completion, Up and Down for history and Page Up and Page Down for older output.
`help` lists commands. Try `log ai debug`, `overlay on`, `distance_fog off` or `fog_of_war off`. The fog settings
control only shading. A setting without a value prints its current value.

For a scripted run, add `--developer --console-command "log ai debug" --console-command "overlay on"`.
Add `--console-command "console on"` to start with the console visible. Startup commands run in order. A bad command or a missing developer switch stops the run.

Development builds (`ALAMO_DEV_TOOLS`, off for the package preset) also offer the following battle settings.
Turn each on or off from the console. The simulation owner copies the requested data between ticks, so
changes appear on the next published tick. The display never borrows live battle objects.

| Setting | What it shows |
| --- | --- |
| `draw_paths` | Remaining movement paths in cyan |
| `draw_targets` | Red lines from units and weapon hardpoints to their targets |
| `draw_ranges` | Nominal minimum (orange) and maximum (gold) weapon ranges before modifiers |
| `draw_slots` | Green circles and object IDs at assigned formation slots or individual destinations |
| `draw_fog` | Local fog cells in violet (fogged), cyan (revealed) and gold (regrowing) |
| `inspect` | A unit's orders, target, abilities, AI assignment and script state |

With `inspect on` the panel follows the first selected unit. Left-click a unit in the world to follow it
instead, including an enemy. While inspecting, these clicks do not issue orders. A destroyed unit stays
marked as gone until another pick. Use `inspect off` to return to normal controls.

### Gameplay commands

These commands require `--developer` and an active game. They run through the same command queue as
orders. A queued command takes effect when the simulation advances.

| Command | Effect |
| --- | --- |
| `credits 500` | Give your faction 500 credits in a campaign or battle |
| `spawn <type>` | Spawn a unit for your side at the centre of the battle map using its XML type name |
| `invulnerable <id>` | Protect a unit by its tactical object ID |
| `win` or `lose` | Award battle victory to you or to the first enemy in battle order |

The first successful command marks the session as cheated. The mark follows a saved game, appears in
crash reports and stays in Command Center's bug report for that session, even after clearing its console
or watching an automatic menu demo. Starting a clean game clears the report flag.
Replays and pending orders in saves still run without `--developer`.

## Crash reports

By default, look in %LOCALAPPDATA%\alamo\crashes. ALAMO_CRASHDUMP_DIR overrides the directory.
The text report beside a minidump is also embedded in its CommentStreamA stream. It includes the Windows
build identifier (PE timestamp and image size), seed, mode, map, last tick, mods in load order and up to
200 recent log lines. Before a session starts the report says “session: none”. The snapshot reserves
2,304 bytes per line, 4 KiB for session details and 32 KiB for mods. Longer entries end in an ellipsis.
Command Center’s **Copy bug report** includes the newest dump filename for that process and launch window.

The watchdog writes an `<app>-hang-<time>_<pid>.dmp` and matching note when a busy engine thread
makes no progress for 10 seconds. The note identifies the screen, the stalled thread and each watched
thread’s last observed heartbeat. One dump covers simultaneous stalls. A thread must make progress
before it can trigger another. Intentional idle time and loading between frames do not count.

- Set `ALAMO_HANG_SECONDS` to a whole number of seconds or `0` to disable the watchdog.
- The game keeps running by default. Set `ALAMO_HANG_ACTION=terminate` for exit code 3 after the dump.
- A debugger suppresses reports unless `ALAMO_HANG_DEBUGGER=1`. Disabling crash dumps also disables the watchdog.
- To test in an isolated process, set `ALAMO_CRASH_TEST=hang` with `ALAMO_HANG_ACTION=terminate`
  and `ALAMO_HANG_SECONDS=1`. Start the game or headless executable. Open the dump in WinDbg and
  use `~* k` to inspect the named threads. Clear the variables before starting another session.

## Capture a Vulkan frame

GFXReconstruct records the Vulkan calls of chosen frames and replays them (`docs/DECISIONS.md` "Vulkan frame captures").
A capture contains game assets, so keep it in `build\` and never commit or publish it. Replay it on the GPU and driver
that made it. Run these from the project root in one PowerShell window.

1. Build the tool once. It needs Git and downloads about 400 MB of source, which it deletes afterwards.

   ```powershell
   .\tools\gfxreconstruct.cmd
   ```

2. Capture a frame. Frames count from 1 at the game's start. Frame 600 of this scripted skirmish is in the battle, and
   the game quits once it is written. The file takes about 700 MB.

   ```powershell
   New-Item -ItemType Directory -Force build\capture
   $env:VK_LAYER_PATH = "$PWD\toolchain\gfxreconstruct\bin"
   $env:VK_INSTANCE_LAYERS = 'VK_LAYER_LUNARG_gfxreconstruct'
   $env:ALAMO_VK_VALIDATION = '0'
   $env:GFXRECON_CAPTURE_FILE = "$PWD\build\capture\battle.gfxr"
   $env:GFXRECON_CAPTURE_FRAMES = '600'
   $env:GFXRECON_CAPTURE_COMPRESSION_TYPE = 'NONE'
   $env:GFXRECON_QUIT_AFTER_CAPTURE_FRAMES = 'true'
   .\build\bin\alamo_game.exe --smoke skirmish --hidden --audio null --png-dir build\capture
   ```

   Then clear the variables, or later runs in this window are captured too:

   ```powershell
   Remove-Item Env:VK_LAYER_PATH, Env:VK_INSTANCE_LAYERS, Env:ALAMO_VK_VALIDATION, Env:GFXRECON_*
   ```

3. Replay the capture and write the frame to `build\capture\replay_frame_1.bmp`.

   ```powershell
   $capture = (Get-Item build\capture\battle_frame_600_*.gfxr | Select-Object -Last 1).FullName
   .\toolchain\gfxreconstruct\bin\gfxrecon-replay.exe --screenshots 1 --screenshot-dir build\capture --screenshot-prefix replay $capture
   ```

4. List the frame's calls, one JSON object per line. Each has an `index`. The `vkCmdBeginDebugUtilsLabelEXT` calls name
   the passes (`scene.opaque`, `hud`).

   ```powershell
   .\toolchain\gfxreconstruct\bin\gfxrecon-convert.exe --format jsonl --output build\capture\battle.jsonl $capture
   ```

5. To see the render target after a draw, write `build\capture\dump.json` with the indexes from step 4: the
   `vkQueueSubmit2`, the `vkBeginCommandBuffer`, the `vkCmdBeginRendering` and `vkCmdEndRendering` around the draw, and
   the draw itself. The images and a JSON file that names them go to `build\capture\dump`.

   ```json
   {"SchemaVersion": "1.0", "QueueSubmits": [{"Index": 7941, "CommandBuffers": [
     {"Index": 6937, "RenderPasses": [[7285, 7685]], "Draw": [7684]}]}]}
   ```

   ```powershell
   New-Item -ItemType Directory -Force build\capture\dump
   .\toolchain\gfxreconstruct\bin\gfxrecon-replay.exe --dump-resources build\capture\dump.json --dump-resources-dir build\capture\dump $capture
   ```

The game disables implicit layers (`VK_LOADER_LAYERS_DISABLE=~implicit~`) unless the variable is already set. The capture
layer is explicit, so it loads anyway.

## Replay diagnostics

Use the development build. A replay starts with a save and its command recording. A CRC checkpoint
only contains checksums and cannot restore the world. For a self-contained example with no game data,
run these commands from the root in PowerShell.

```powershell
$hostExe = '.\build\bin\alamo_headless.exe'
& $hostExe --save-session skirmish --campaign synthetic --save-at 25 build/start.alsv --save-when battle --ticks 500 --record-orders build/orders.acmd
& $hostExe --load build/start.alsv --replay build/orders.acmd --ticks 500 --visual-log build/battle.tsv --crc-out build/battle.crc
& $hostExe --load build/start.alsv --replay build/orders.acmd --ticks 500 --workers 0 --against-workers 4 --divergence build/workers
& $hostExe --save-session synthetic --save-at 30 build/check.alsv --ticks 100 --divergence build/continue
```

The last command compares the uninterrupted run with a reload at the save tick. A difference exits
with a failure and names the first tick and system. The tool reruns both sides through that tick and
writes `.left.txt`, `.right.txt` and `.diff.txt` beside the specified prefix. Look for stable IDs and
field values in `objects`, `battle.movement` and `battle.combat`. Other systems say they lack a dump.
Matching dumps despite different CRCs indicate missing diagnostic coverage.

The TSV begins with the format version, save and recording fingerprints, inclusive tick range, row count
and battle settings.
Subsequent rows give tick, object ID (0 for global notes), channel, shape, start XYZ, end XYZ and text.
For example, use the first three columns to isolate a decision in the synthetic battle.

```powershell
Get-Content build/battle.tsv | Where-Object {
    $row = $_ -split "`t"
    $row[1] -eq '23' -and $row[2] -eq 'target' -and [long]$row[0] -in 500..520
}
```

### View a recorded game

Use an **alamo_game save** for the viewer. The synthetic headless harness has no corresponding game map.
Set `ALAMO_FOC_DATA` in this shell or pass `--game DIR` to each command. Use the same mod arguments throughout.
For a live-play save, include `--space-steering --parallel-combat --ai-amortize` on both headless
commands. The save leaves those modes to the host. The viewer takes them from the log and ignores
local gameplay preferences. This example uses the default benchmark settings to make a Kuat skirmish
and record the next 600 ticks. Skip the first two commands for an
existing game save and matching recording.

```powershell
.\build\bin\alamo_game.exe --bench-new-save build/kuat.alsv --bench-map _MP_SPACE_KUAT --bench-human Empire --bench-ai Rebel --bench-scale 6 --bench-save-after 1000 --bench-seed 1
.\build\bin\alamo_headless.exe --load build/kuat.alsv --ticks 600 --record-orders build/kuat.acmd
.\build\bin\alamo_headless.exe --load build/kuat.alsv --replay build/kuat.acmd --ticks 600 --visual-log build/kuat.tsv
.\build\bin\alamo_game.exe --developer --load build/kuat.alsv --replay build/kuat.acmd --visual-log build/kuat.tsv --console-command "tick 1004" --console-command "unit 204" --console-command "channel target"
```

Click the timeline or use Left/Right to step, Up/Down to visit matching marks and Home/End to reach
the bounds. Page Up/Down scroll notes. Click a unit or enter `unit 204`, and use Backspace or `unit all`
to clear the selection. Use `channel goal`, `channel plan`, `channel move`, `channel target` or `channel all`
and `tick 1004` in the console. The same filters apply to marks, notes and world lines. Escape exits.
Rewinding rebuilds from the starting save. Keep the replay short for faster seeks and lower capture memory.
Append `--hidden --audio null --frames 100 --png-dir build/view` to save `build/view/visual_log.png`.

### Profile a tick and debug a replay

- **Perfetto.** Create `build/evidence` first. Run `build\bin\alamo_game.exe --smoke saveload --hidden --audio null --png-dir build/evidence --saves-dir build/evidence/saves --profile-trace build/evidence/ticks.json`. Choose **Open trace file** in [Perfetto](https://ui.perfetto.dev/) and open that JSON locally. Expand **alamo_game**, find the slow slice on **Sim Ticks** and compare **Host Frame** and **GPU** at the same time. The local smoke loaded all three tracks. Import Errors reported overlapping slices, including a 100 ns overlap between blit and HUD. Check the source JSON before relying on exact boundaries.
- **PIX timing capture (unverified locally, PIX absent).** In [PIX for Windows](https://learn.microsoft.com/en-us/windows/pix/timing-captures/timing-captures-overview), choose **Launch Process**, select `build\bin\alamo_game.exe` and **Timing Capture**. Launch, start timing capture just before the slow interval, stop and inspect CPU threads on the timeline. This recipe covers CPU scheduling and timing only.
- **Crash dump.** Keep the PDB and executable from the exact build. In [WinDbg](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/analyzing-a-user-mode-dump-file), open the `.dmp` from [Crash reports](#crash-reports), run `.sympath+ D:\path\to\matching\symbols`, `.reload /f`, `.ecxr`, then `k`. Look for named engine frames. Verified with WinDbg's CDB command-line debugger on the crash test fixture and matching debug PDB.
- **Time Travel Debugging (recording blocked locally by the first-run license prompt).** Save immediately before the suspect tick and verify the short replay without tracing. For the synthetic example above, create `build\ttd`, then use [TTD](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/time-travel-debugging-ttd-exe-command-line-util) from an administrator prompt with `TTD.exe -out build\ttd -launch build\bin\alamo_headless.exe --load build/start.alsv --replay build/orders.acmd --workers 0 --ticks 10`. Adjust the count to reach the suspect tick from the actual save tick. Open the resulting `.run` in WinDbg and step backward from the failure. Keep traces private and short because recording adds overhead and captures process memory.

## Debug a Lua script

Development builds (`ALAMO_DEV_TOOLS`, off for the package preset) can stop at a breakpoint in a Lua script and show the
stack, locals, upvalues and globals in VS Code. The game and `alamo_headless` take the same two flags.

| Flag | What it does |
| --- | --- |
| `--lua-debug PORT` | Starts at once. Attach at any time |
| `--lua-debug-wait PORT` | Starts once a debugger has attached and sent its breakpoints. Use it for a script that runs early |

Port 0 takes any free port. The run prints the address, which is always on `127.0.0.1`, so other machines cannot reach it.
A port that is already in use ends the run with exit code 2.

Set VS Code up once. It needs a small extension that names the debugger. Run this from the root in PowerShell, then restart
VS Code. Copying the folder into `%USERPROFILE%\.vscode\extensions` does not work once VS Code has its own list there.

```powershell
Compress-Archive tools\vscode_lua\extension build\alamo-lua.zip -Force
Move-Item build\alamo-lua.zip build\alamo-lua.vsix -Force
code --install-extension build\alamo-lua.vsix
```

Open the mod's folder, the one that holds `Data\Scripts`, in VS Code and save this as `.vscode\launch.json`:

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Alamo Lua",
      "type": "alamo-lua",
      "request": "attach",
      "debugServer": 4711,
      "modPath": "${workspaceFolder}"
    }
  ]
}
```

`debugServer` is the port. `modPath` is the folder that holds `Data\Scripts`, so scripts in the stack open from your files.

Start the game with the mod, or a headless replay. The replay uses the files from
[View a recorded game](#view-a-recorded-game). Set `ALAMO_FOC_DATA` first or pass `--game DIR`.

```powershell
.\build\bin\alamo_game.exe --lua-debug 4711 MODPATH=Mods\MyMod
.\build\bin\alamo_headless.exe --load build/kuat.alsv --replay build/kuat.acmd --ticks 600 --crc-out build/kuat.crc --lua-debug-wait 4711
```

Set breakpoints in the scripts and press F5 in VS Code. At a stop you can step and hover over names or add watches.

- **Steps** go into script functions and coroutines, and over engine calls. A step that reaches a yield ends in the script
  that resumed the coroutine, or at the thread's next line in a later tick when the engine resumed it.
- **Conditions and watches** are Lua 5.0 expressions that only read values. What would call a function, assign a variable
  or create a table is refused, because it would change the run. A condition that fails while the script runs stops there
  and says why.
- **Script errors** stop where they are raised, with the stack intact. "Uncaught Script Errors" is on by default. "All
  Script Errors" adds those the script catches with `pcall`.
- **The game freezes at a breakpoint.** A stopped script blocks its thread, so the window can stop responding until you
  continue. Disconnecting also lets the script run on.
- **Debugging does not change the run.** A replay that is stopped, stepped and watched writes the same CRC log as one that is not.
- **Scripts you have no copy of** open read-only from the game's data. To set a breakpoint in one, pause first and open it
  from the stack. VS Code keeps the breakpoint for later sessions. Compiled `.lc` scripts have no text to show.
- **Engine functions** appear in the stack without a source.
- **Changing mods from the main menu** restarts the game without the debugger.

## Automatic landing

For implementation work, continue through merge and sync unless the user sets an earlier stopping point
(for example, local only or draft PR). A request only to review changes or draft PR text stops at
the requested output. Client permissions and repository protections still apply.

1. **Isolate the work.** Reuse the task branch for follow-up fixes. For new work, fetch `origin/main`
   and branch from it. Use a separate worktree if the checkout has unrelated work. Keep other changes
   out of the index, commits and branch history.
2. **Publish the verified commit.** After verification and review, stage only task changes and inspect
   `git diff --cached` before committing. Run required local suites at that commit. Check `git log origin/main..HEAD` and `git diff origin/main...HEAD` for unrelated
   work before running `git push -u origin HEAD`. Push as soon as the work is verified, even when other PRs are
   waiting to land. `dev.cmd land` says whether the branch needs `main` first.
3. **Open or update the PR.** Use `eaw-pr` for the body. Include the required `Behaviour:` line for
   simulation changes. Update the task's existing PR or run
   `gh pr create --base main --head <branch> --draft --title <title> --body-file <file>`.
   Publish one PR per completed batch. Mark the workflow's draft ready with `gh pr ready <PR>` once the
   evidence is in place. Respect any explicit review hold.
4. **Land it.** Run `dev.cmd land` from the branch's checkout, or `dev.cmd land <PR>` from any other. It waits for
   `landing` on the PR's head, squash-merges exactly that head and runs `dev.cmd sync` in the checkout of `main`
   (`--no-build` for changes that need no rebuild). The wait is as long as the CI run, so start it in the background.
   It merges nothing and says why when:
   - the PR is a draft, conflicts with `main`, targets another branch or waits for a review, or the local branch has
     commits the PR lacks;
   - `landing` failed. Inspect the failure and fix task-related problems through the same verification and review
     steps, refresh the PR evidence, push and land again;
   - `main` changed code files this PR also changes after the PR's run started. Prose and
     lists (`.md` and `.txt` files, `CMakeLists.txt` included) count only when they conflict. Update the branch once:
     merge `origin/main`, run `dev.cmd check` and the affected local suites, push, refresh the evidence and land again;
   - `main`'s own last `landing` run did not pass. Rerun it if the runner was at fault. Otherwise land the repair with
     `--fix-main` before anything else.
5. **Confirm.** Report the PR URL, merge SHA and sync result. When `land` says that `main` checks the tree in full,
   look at that run before the task ends. The next merge does not wait for it.
   Sync refuses uncommitted changes to tracked files. Untracked files stay as they are; if one is in the way of an
   incoming file, sync stops and git names it, so move it and run `dev.cmd sync` again.
   If blocked at any step, preserve local work and report the last completed step and the blocker.

### Landing an engine change without a second build

When `main` has not moved since the PR's run, the squash commit has a different commit ID but the same Git tree as the
merge candidate the run tested. `main` then reuses that check instead of building again. When `main` has moved, its run
builds the new tree in full. Nothing waits for that build, so never update a branch only to avoid it.

To verify reuse, check both runs in Actions.

1. On the PR, look for a successful **Record the tested tree** step and a `tested-tree-<tree>` artifact.
   The artifact lists the objects used and carries any new ones. Only a successful `landing` from this
   repository's PR workflow qualifies it for reuse.
2. Find the push run for the squash commit with
   `gh run list --workflow landing.yml --event push --branch main --commit <merge-sha>`.
   In `gh run view <run-id>`, expect `seed` and `landing` to pass, the engine job to be skipped, and `launcher` to be
   skipped unless `launcher/` or `toolchain/` changed (or to pass when it did).
   The `landing` summary names the PR run that tested the tree.

If the engine runs, compare `git rev-parse "<merge-sha>^{tree}"` with the artifact name and check the
push's `classify` and `seed` logs. A different tree, missing evidence or failed seed requires a full check.
Let it finish. The local `dev.cmd sync` rebuild is independent of this hosted CI decision.

### Several pull requests at once

A branch takes in `main` only when `dev.cmd land` stops it: it conflicts, or `main` changed the same code files. Plan the work so that rarely happens, and
let every PR's CI run at the same time.

- **Give each module one owner at a time.** Branch each PR from `origin/main` and give it files no other open PR
  touches. When two tickets change the same files, put them in one PR, or start the second from `main` once the first
  has merged.
- **Do not stack PRs.** A squash merge replaces the lower PR's commits, so the PR above it conflicts with its own code.
  Put dependent tickets in one PR with one commit each. A simulation behaviour change still gets its own PR
  (`docs/SIMULATION.md` "Declared behaviour changes"), so work that needs it starts after it has merged.
- **Push each PR when it is finished.** Its CI runs beside the others.
- **Land in any order** with `dev.cmd land`. Several can wait for CI at once; they merge and sync one at a time, without
  waiting for `main`'s run. Use `--no-build` for all but the last, since a rebuild holds the next one's turn.
  Each merge adds a line to `%ProgramData%\alamo-dev\test-slots\landing\landed.jsonl`, so a merged PR without a line
  there skipped the command.
- **Group small related work.** One PR with several small related tickets needs one engine run. Put a docs change in
  the code PR it belongs to. Keep risky or unrelated changes in their own PRs.
- **When a branch must be updated**, merge `origin/main` into it; never rebase or force-push a pushed branch. Update only
  the PR `dev.cmd land` stopped, and only when it is the next to land.

## Continuous integration

`.github/workflows/landing.yml` runs on every pull request into `main` and reports one required status, `landing`.
`tools\landing_gate.py` classifies the changed paths and turns the job results into that status: a skipped, cancelled,
failed or missing result of the job a change needs fails it, naming the job. Only `seed` can stand in for a skipped
`engine` job on a push to `main` (pull requests require `engine-primary` directly when code changed). The `landing`
job's summary records the pull request's head, its base and the tested merge candidate.

What a change runs:

| Change | What runs |
| --- | --- |
| Prose or skills only | Ubuntu runs the doc-reference lint and self-test. Skill changes also require the generated skill check and skill, hook and gate self-tests during classification. On pull requests, speculative `engine-primary` exits cleanly after its inline path check without restoring caches |
| Under `launcher\` | The launcher job instead of the engine build: the pinned MSVC and Rust toolchains, the doc-reference and mod-system lints, git commit timestamp restoration on `launcher\` (`tools/pr_cache.py restore-mtimes`), and `dev.cmd launcher-test` (using Cargo's `test-fast` profile: release optimization without ThinLTO, keeping `lto = "thin"` for `dev.cmd launcher` and `dev.cmd package`), with the Rust toolchain and `test-fast` dependencies cached by `main`'s push runs. On pull requests, speculative `engine-primary` exits cleanly after its inline path check |
| `launcher\src\testdata\game_flags.json`, `launcher\src\testdata\video_options.json`, or launcher changes mixed with engine changes | Both Windows jobs |
| Anything else | The Windows engine job (`engine-primary` on pull requests, starting speculatively in parallel with `classify`; `engine` on pushes and manual runs) and parallel Ubuntu `lints` job: Windows restores or installs the slim CI toolchain (`2_setup.cmd --engine-only --slim --accept-msvc-license`, cached under `toolchain-engine-ci-*` by the setup scripts' hash, with bundled `ccache`), runs `dev.cmd doctor --engine-only --slim` on cold toolchain installs and `push` to `main` (skipped on warm PR cache hits), and runs `dev.cmd check --preset fast --no-source-lints` with compiles going through `ccache` direct mode and tests four at a time (`CTEST_PARALLEL_LEVEL=4`); Ubuntu runs all pure Python source-tree lints and selftests (`tools/source_lints.py`, listed in `tests/source_lints.txt`) in parallel |
| Push to `main` of a source tree that already passed as a pull request | The `seed` job instead of the engine and `lints` jobs (`docs\DECISIONS.md` "A tree is checked once"); `launcher` runs only when `launcher\` changed since `before` or `before`'s `landing` did not pass |
| Push to `main` that adds only prose or skills to a commit whose own `landing` passed | The `docs` job (doc-reference lint), and the skill checks in `classify` when needed; both engine and `launcher` are skipped |
| Push to `main` of an untested code change with no `launcher\` change onto a commit whose own `landing` passed | Engine and `lints` jobs (`launcher` skipped) |
| Any other push to `main` (including `launcher\` changes or a non-passing `before`), or a manual run | Engine, `lints`, and launcher jobs |

Prose includes the root README, AGENTS and CLAUDE Markdown files and Markdown directly under `docs/`,
`docs/agents/`, `docs/evidence/` and `docs/research/`. Skills include `workflow/skills/`, `.agents/skills/`,
`.claude/skills/` and `tools/skills.py`. For launcher changes mixed with skills, Ubuntu checks the skills and
the launcher job covers the doc lint.

`classify`, `docs`, `lints`, `prune`, and `landing` run on Ubuntu with preinstalled `python3`. `classify` uses a
`fetch-depth: 2` checkout (diffing `HEAD^1..HEAD` on pull-request merge commits, deepening on demand for multi-commit
pushes) and fetches the PR description via `gh pr view` lazily only when simulation paths or behaviour references
change; `landing` fetches `tools/landing_gate.py` directly via `gh api` without checking out the repository. On pull
requests, `engine-primary` starts speculatively at `T+0s` in parallel with `classify` while `classify` fans out
`engine-helpers`, `lints`, `docs`, and `launcher`; on pushes to `main` and manual runs, `engine` waits on `classify`
and `seed`. CTest starts long tests early on fresh runners (`COST` and `PROCESSORS` hints). The engine summary shows
the requested base, restored key, Ninja timings and compiler cache statistics when available. The test results and
`build\logs\` are attached.

Rules for simulation changes:

- A pull request that changes simulation code (`tests\simulation_paths.txt`) needs a `Behaviour:` line in its
  description, and `landing` fails without one (`docs\SIMULATION.md` "Declared behaviour changes").
- The synthetic scenarios' CRC logs are compared with references stored in `tests\goldens\behaviour\`, so a change
  that moves one fails `landing` unless it regenerates the references
  (`python -I tools\goldens\behaviour_check.py regen`) and declares the change (`docs\SIMULATION.md` "Behaviour check").

Caches:

- Only pushes to `main` publish shared compiler caches, after a successful engine check or from `seed`. Keep two
  distinct commits capped at 1024 MiB each, prioritizing the tip of `main` and then recency. Prefer the PR base or
  previous tip for pushes, then the newest compatible entry with the same `ccache` version and toolchain scripts.
  A PR never waits for a cache to finish building.
- A passing engine check on a same-repository PR with a warm cache uploads `tested-tree-<tree>`. It lists the
  objects the build used and includes the new ones. On a push of that tree, `seed` adds them to `main`'s cache
  and drops the least recently used objects over the cap. Cold builds and builds with more than 512 MiB of new
  objects skip the upload. Artifacts expire after 7 days. On a seeded `main` push, `seed` runs `lookup-only` checks
  for `main`'s slim `toolchain-engine-ci-*` cache (and, when `launcher` is skipped, the full `toolchain-engine-*` and
  `toolchain-compiled-*` caches), installing and saving only on a miss; when `launcher` runs on a push, `launcher`
  saves the full caches if missing.
- Hosted CI builds through bundled `ccache` 4.14.4 (`toolchain\15_ccache.cmd`, `CCACHE_DEPEND=1`,
  `CCACHE_COMPILERCHECK=string:<toolchain-hash>`, `CCACHE_NOHASHDIR=1`, and
  `CCACHE_SLOPPINESS=include_file_mtime,include_file_ctime,time_macros,pch_defines`) with `ALAMO_PCH=ON`, avoiding
  preprocessing and `clang-cl.exe` content hashing on cache hits and avoiding any background server process. Engine
  libraries share `alamo_pch` at `/O2`, while test-only executables (`*_tests`, `*_selftest`) compile at `/Od`
  (`ALAMO_FAST_TEST_COMPILE`) with `alamo_pch_test` (keeping the 12 compute-heavy test targets at `/O2`) and link
  directly through `lld-link.exe` with `/MANIFEST:NO` (skipping CMake's `vs_link_exe` manifest wrapper while shipped
  binaries keep their manifest settings unchanged). Before checkout, Windows runners check the Defender real-time
  protection registry keys first to skip importing the slow Defender PowerShell compatibility module when real-time
  monitoring is already off.
- The `landing` engine runners use a slim toolchain cache (`toolchain-engine-ci-*`, `2_setup.cmd --engine-only --slim`)
  that omits the validation layers, upscaler DLLs, MSVC `VC\bin`, debug CRT libraries and extra LLVM analysis tools,
  while `launcher`, `nightly` and `release` use the full engine toolchain cache (`toolchain-engine-*`).
- The validation layers and FFmpeg are compiled from source, 18 of a toolchain install's 20 minutes on the hosted runner.
  They also have their own cache entry, so only a change to their own setup scripts builds them again
  (`.github/actions/toolchain`).
- After a push to `main` that saves a compiler cache, the `prune` job deletes the caches of closed PRs, older compiler
  caches, and `main`'s toolchains unused for two days once a newer one exists in each toolchain family
  (`toolchain-engine-ci-*` and `toolchain-engine-*`; `tools/pr_cache.py`).
- A repeat push or rerun on a same-repository PR can also reuse its own compiled objects. After restoring
  the shared cache, `tools/pr_cache.py` copies in only missing objects. The first successful eligible run
  can save one set of new objects per PR and toolchain, up to 512 MiB, while repository cache usage is below
  6 GB. An unavailable cache or a failed budget check skips this optimization. Forks and first runs skip it.
- A pull request with no compatible cache entry skips `ccache` and builds directly with the shared PCHs (about 22
  minutes against a cold uncached build), so every push of a pull request that changes the toolchain builds that way
  until it lands.
- On public, same-repository PRs (`attempt == 1`), `tools/landing_gate.py` computes the static reverse `#include`
  closure across `engine/` and `tools/`. The run pre-warms `T = 3` Windows CTest shard runners (`engine-primary` as
  shard 0 plus 2 required `engine-test-shards` runners, `continue-on-error: false`) and, when at least 40 translation
  units are affected (or a global CMake/PCH/toolchain file changed), scales compile sharding up to 14–16 runners
  (`14` on global rebuilds, `~28` TUs/shard, with compile-only `engine-helpers` shards `>= 3` staying
  `continue-on-error: true`). `engine-primary` computes the same shard plan inline so it starts compiling shard 0 at
  `T+0s` while `classify` checks cache budget once and fans out `engine-test-shards` and `engine-helpers`.
  `dev.cmd build-objects` packs objects by LPT using `$CCACHE_DIR/tu-timings.json` (recorded on `main`, with a
  `cpp_bytes + 0.08 * trans_hdr_bytes` fallback), pins direct shader-gen targets to primary so helpers run zero DXC
  compiles, and excludes objects whose `build.ninja` dependencies pull in compiled binaries. Peers exchange newly
  compiled objects via `.github/actions/restore-helpers` (2 s poll, parallel streaming download/decompression) and
  `tools/pr_cache.py merge-helpers`; `engine-primary` builds `all` while test shards `1..T-1` link only the ~28
  executables their LPT CTest shard runs (`dev.cmd check --test-shard i/T`). Ubuntu `landing` downloads all
  `ctest-shard-*` artifacts and verifies `union(passed + quarantined) ∪ source_lints.txt ⊇ required_synthetic.txt`
  fail-closed (`tools/test_suite.py --merge-shards`), while a non-blocking Ubuntu `cleanup-helpers` job removes
  temporary helper caches off primary's critical path. Pushes to `main`, forks, and reruns fall back to `T = 1`.
- Every push to `main` gets its own run, which is never cancelled or replaced by a later push, so no
  untested tree on `main` goes unchecked. A run of the engine or `seed` job saves the caches new pull requests start from.

Nightly and local checks:

- `.github/workflows/nightly.yml` runs the AddressSanitizer check (`dev.cmd check --preset asan`, build folder
  `build-asan` with up to four tests at a time) and the analysis (`dev.cmd check --preset analyze`, build folder
  `build-analyze\`: clang-tidy with the checks of `.clang-tidy`, and stack frames over 16 KB outside test sources) every
  night and on demand. A finding missing from `tests\analyze_baseline.txt` fails it (`tools\analyze.py`), and the issue
  "Nightly checks: last passing" records each check's last passing date and commit. A check that fails on `main` opens one
  bug issue, "Nightly check failing: <preset>", labelled `needs-triage`, with the first diagnostics and the run. Later
  failing nights rewrite it, and it closes when the check passes (#2460: a red row alone prompted no fix for 12 days).
  A test that ASan slows far past its plain limit gets its own ASan limit through `alamo_asan_test_limits`
  (`engine\CMakeLists.txt`), never a higher global one.
- Retail, Vulkan and trace checks stay local (`docs\DECISIONS.md` "Retail and GPU evidence is a recorded local run").

Landing a change:

- `main` is protected by the repository ruleset "main: landing required". Force pushes and deleting `main` are
  blocked, and no one bypasses the ruleset.
- Every change lands through a pull request as one squashed commit, so `main` has a linear history. `landing`,
  reported by GitHub Actions, must pass on the pull request.
- The branch does not have to be up to date with `main`: the pull request run tests the branch merged with `main` as
  it was then, and the full run on a push to `main` of an untested tree catches a break between two changes that
  landed close together. `dev.cmd land` asks for an update only when both changed the same code files
  (`docs\DECISIONS.md` "A branch is updated only when its files overlap").
- No approving review is required, because the maintainer cannot approve their own pull request.
- Work on a branch from the latest `main`, push it, and open a pull request into `main`.
  `dev.cmd land` merges it when `landing` passes, and the branch is deleted after the merge. Do not turn on GitHub's
  auto-merge: it skips the overlap check.

### Size and coupling budgets

`dev.cmd check` and `landing` run `alamo_core_maintainability_lint` and its self-test. They scan first-party
engine C++ outside test, fixture, generated and third-party directories. New sources have a 1,500-line budget.
Up to nine existing sources can exceed it with a reason on each baseline entry and a ceiling of 3,000 lines.
Headers (including `.inl` files) must stay under 1,000 lines. Use topic names for splits. Numbered `_partN` files
fail the check even in tests.

New named classes and structs have a 59-field budget. The check uses the save ledger's parser, counts nested
types separately and tracks larger existing types by file and name. Ledger owners and `App` keep their own
budgets even below 59. A missing owner budget defaults to zero. Register a new ledger owner with its
measured count in the baseline for review. For example, `members App: measured 49, budget 48` means the host gained a field.
Move the state to its owner or reduce the count in the same change. The check also counts distinct files
directly including `game_app.hpp` or `tactical_battle.hpp`. The latter has a hard limit of 11.

A count below its budget passes, and the check says how many budgets can be lowered. Do not lower them in a feature
PR: nearly every PR would then change `tools/lint/maintainability.txt` and conflict with the others. After a batch of
work has landed, or when the check reports ten or more, run `python -I tools/lint/check_maintainability.py --update` from the root and land the lower limits
in a PR of their own. Files that shrink to 1,500 lines or less leave the list.
The command refuses to rewrite the baseline while any budget is exceeded.

## Internal packages

`.\dev.cmd package --commit <sha>` builds an internal test package of one exact commit. It refuses a commit other than `HEAD` and a tree with uncommitted or untracked changes. It configures the `package` preset (`build-package\`, Release with PDBs and ThinLTO: `docs\DECISIONS.md` "Release symbols" and "Packages use ThinLTO"), builds `alamo_game`, `alamo_headless`, `alamo_play` and `alamo_mod_check`, builds Command Center with `cargo build --release --locked` (the pinned Rust toolchain, `toolchain\12_rust.cmd`), and stages the package in `%LOCALAPPDATA%\alamo-dev\packages\` (`--out <folder>` picks another folder outside the checkout):

- `alamo-<sha>\` holds `Play.exe`, `command-center.exe`, `alamo_game.exe`, `alamo_headless.exe`, `alamo_mod_check.exe`, the runtime DLLs (DXC, FFmpeg, FidelityFX, XeSS) and `licenses\`. `licenses\command-center-third-party.txt` is written at package time from `cargo metadata`: every crate Command Center is built from, with its declared licence, repository and the licence files it ships. The folder also holds `MANIFEST.json` (the commit, the toolchain, the compiler with its link-time optimisation, profile and instruction set, the dependency versions, and the SHA-256 and size of every file and PDB) and `SHA256SUMS`.
- `alamo-<sha>.zip` is that folder.
- `alamo-<sha>-pdb.zip` holds the PDBs, which never go in the package.

`fxc.exe` and `d3dcompiler_47.dll` are never in it. A listed file missing from the build fails the command and names the file. No game data ships. Packages are for testing and are not published (`docs\DECISIONS.md` "fxc is never packaged").

Testers have two ways in:

- **`Play.exe`.** A tester double-clicks `Play.exe`. It finds Forces of Corruption (`game_path.txt` beside it, `ALAMO_FOC_DATA`, the Steam libraries), or asks for the folder once and keeps it in `game_path.txt`. It then starts `alamo_game.exe` with `--game`, writes the game's output to `alamo_game_log.txt`, and offers that log in a message box if the game exits with an error. `alamo_game.exe` started on its own looks for the game itself (`game_path.txt`, Steam, the registry, then the fixed drives) and exits with only a console line if it finds none.
- **`command-center.exe`.** A tester who wants mods, profiles or saves double-clicks `command-center.exe`. On its first run it picks up the `alamo_game.exe` beside it, and it lists mods through the `alamo_mod_check.exe` beside it (`docs\DECISIONS.md` "Command Center ships").

`.github\workflows\release.yml`, started by hand on `main` (Actions → release → Run workflow; a run from another branch fails at once), runs `dev.cmd package` for that commit on a hosted runner. It attaches `alamo-<sha>.zip`, `alamo-<sha>-pdb.zip` and `SHA256SUMS` to a draft GitHub Release named "Internal build <sha>". Only collaborators can see a draft, and nothing is published. A second job on a fresh runner then downloads that exact package from the draft and runs `python -I tools\package_smoke.py check <zip> --sums SHA256SUMS`, which you can also run locally on a package. It verifies every checksum and the manifest. Then, from the unpacked folder, it checks that `alamo_game --list-flags --json` equals the launcher's copy, and runs `alamo_headless --selfcheck` and the replay with `--check-workers`. A gameplay `--smoke` with game data is a recorded local run on the same package.

### Package profile

The `package` preset optimises with a recorded profile of the game being played, `cmake\package.profdata` (`docs\DECISIONS.md` "Packages use a recorded gameplay profile"). It holds function names and counts, no game data, and is checked in, so the release runner needs no game to use it. Other presets don't use it.

`.\dev.cmd train-profile` records it again. The command builds `alamo_headless` and `alamo_game` with counters in `build-profile\`, makes each training scene from its recipe in `tests\benchmark\` and plays it, merges the counts and overwrites the file. Commit the result.

- **Scenes:** `space_battle`, `land_battle` and `galactic_late` in `alamo_headless`, and `tr_fleet_battle` in `alamo_game`, which also trains the renderer. Don't add `nebula_battle` or `water_battle`: they stay untrained to show what the profile does to other scenes.
- **Needs:** `ALAMO_FOC_DATA`, `ALAMO_EAW_DATA`, Thrawn's Revenge (Steam Workshop 1125571106, in the same Steam library) and a Vulkan GPU. The command stops before building and names any missing data.
- **One scene:** `--scene <name>` tries single scenes and writes `build-profile\training\trial.profdata` instead.

`dev.cmd package` prints how many of the profile's functions the build still has unchanged, and `MANIFEST.json` records the start of the profile's SHA-256 as `build.profile`. A function edited, renamed or moved since the training is optimised as if there were no profile, with a `-Wbackend-plugin` warning if it was edited. That never fails a build. Retrain:

- before a release, when the printed share is below 90 %;
- after a change to the flags of the `package` preset or to the LLVM version;
- after hot code was rewritten.

## Roadmap

The roadmap page is https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/. It shows the stages and boxes of the road to playable as a flowchart, with each box's GitHub issues, its progress and the open issues that matter most. The page reads the issues live from GitHub, so it is current on every visit.

- **The work** is the GitHub issues. An issue belongs to a box through its `roadmap:<box id>` label (`docs\agents\triage-labels.md`). A box's progress counts its closed issues and the `- [ ]` / `- [x]` checklist items in their bodies. The tier comes from the title's `[T1]`, `[T2]`, `[T3]` or `[no tier]`. An issue labelled `chart-exclude` (a status log or an index of other issues) is listed in its box but not counted.
- **New issues sort themselves.** Whoever files an issue gives it a box when they know it. `.github\workflows\sort-issues.yml` runs `python -I tools\roadmap_flow.py sort` for each new issue and once a day, which gives every open issue without a box the box of the earlier issues most like it, plus the label `box-auto`. An issue like no other starts a new box in the stage "New task groups" at the end of the chart, and later issues like it join that box; at triage, move the box to its stage or merge it into another with `pull` and `push`. (An issue like no other from someone other than the repository owner waits for a hand-set label.) `sort` chose the right box for about 3 of 4 recent issues, so check a `box-auto` box at triage: correct it if needed and remove `box-auto`. Boxes still marked `box-auto` do not count as examples for later issues. `sort --dry-run` only prints the choices.
- **Done** comes from the issues: a box is done when every issue with its label is closed (closed as not planned doesn't count), so finishing work needs no edit to the chart or to the README. A box with no issues is done only when the chart says `"done": true`.
- **The chart** lists the stages, the boxes in each stage and the arrows between boxes. A solid arrow means the earlier box is needed first, and a dashed one means it feeds into the later box. It lives in the one open issue labelled `roadmap-chart`, as a `json` block in its body, and the page reads it live with the other issues. So adding a box or changing a note is an issue edit, not a pull request. Run `python -I tools\roadmap_flow.py pull chart.json`, edit the file, then `python -I tools\roadmap_flow.py push chart.json`. `push` checks the chart, writes it to the issue, creates the `roadmap:<box id>` label of any new box and updates the description of any label whose box was renamed. If a hand edit on GitHub breaks the JSON, the page keeps showing the last chart it read, with a notice.
- **Publishing:** GitHub Pages publishes `main` as it is, so only a change to the page itself (`docs\roadmap\index.html`) needs a pull request.
- **A downloaded copy:** `index.html` opened from disk works too, since it reads everything from the GitHub API.
- **Without network:** to view the page locally, serve the folder with `python -m http.server` and add `?issues=<file>` to read a saved copy of the issue list (the page source says how to make one). Unsigned GitHub reads are limited to 60 an hour per address, and reading every issue takes one request per 100 issues and pull requests. So the page reuses its last read for five minutes, then reads only the issues changed since (usually one request), and reads everything again once a day. When GitHub refuses a read, the page shows its last copy under a red notice that says when it was read.

The old roadmap store (`Empire-Vulkan-Brenach`) is no longer updated. Its open items became issues #44–#163 (imported in #32).

## Game data

Set `ALAMO_FOC_DATA` to the Forces of Corruption installation directory and `ALAMO_EAW_DATA` to the base game's installation directory. Each path should contain a `Data\` folder. For persistent settings on this machine, use `dev.local.cmd` at the project root. Example contents follow.

```bat
@echo off
set "ALAMO_FOC_DATA=D:\Games\Star Wars Empire at War\corruption"
set "ALAMO_EAW_DATA=D:\Games\Star Wars Empire at War\GameData"
```

The optional `extracted\foc_data_text.zip` enables XML conformance checks during configuration. Retail trace comparisons read captures from `ALAMO_Q2_TRACES`. Keep game files, captures and machine settings local.

The optional `extracted\format_examples\` folder holds glTF exports and reference renders of game models for `alamo_assets_tests` and `alamo_render_reference_tests`. Without it, those glTF checks skip. They are made from the installed game. For example, extract `DATA\ART\MODELS\EI_ROYALGAURD.ALO` and `EI_ROYALGAURD_IDLE_00.ALA` from FoC's `Data\models.meg` with `build\bin\megtool.exe extract`, then run `build\bin\alo2gltf.exe --anim EI_ROYALGAURD_IDLE_00.ALA EI_ROYALGAURD.ALO extracted\format_examples\EI_ROYALGAURD.gltf`. The reference PNGs come from `tools\formats\python\render_gltf.py`. Game assets and anything made from them are never committed.

## Test suites

Every CTest entry belongs to one suite, carried as a CTest label:

| Suite | Needs | Notes |
| --- | --- | --- |
| `synthetic` | Nothing outside the checkout | Runs with the game-data variables cleared and Vulkan drivers hidden (`VK_LOADER_DRIVERS_DISABLE=*`), so it behaves the same on every machine. Hosted CI runs this suite and it must pass. |
| `retail` | `ALAMO_FOC_DATA` and sometimes `ALAMO_EAW_DATA` | Also covers entries that need `extracted\foc_data_text.zip`. |
| `vulkan` | A Vulkan 1.3 device | |
| `traces` | `ALAMO_Q2_TRACES` | |
| `validation` | `ALAMO_FOC_DATA`, a Vulkan 1.3 device and the pinned validation layer (`toolchain\vvl`) | The game's smoke scenes under the layer's slow checks. Run it for changes to barriers, uploads, descriptors, shaders or frame resources. |

A test that mixes kinds of checks has a synthetic entry plus companion entries named `<test>_retail`, `<test>_vulkan` or `<test>_retail_vulkan`. A skipped data or GPU part therefore appears as its own skipped result instead of hiding inside a pass. `tests\test_suites.txt` lists the tests that are not purely synthetic. Update it when a test gains a data or GPU part.

The `retail`, `vulkan`, `traces` and `validation` entries run behind `alamo_test_gate`. It checks the prerequisites first. If any are missing, it exits with skip code 77 and prints the reason. A `SKIP ...` line from the test inside a gated entry also turns the entry into a skip. When a suite is required, missing prerequisites fail the run instead. `dev.cmd suite retail` requires `retail`. Add `--require retail,vulkan` to `dev.cmd suite all` to require more suites, or set `ALAMO_TEST_REQUIRE`.

`dev.cmd suite` writes `build\test-results\report-<suite>.md`. The report counts passed, failed, skipped and flaky entries by suite and gives the reasons for skips. A synthetic run fails when an entry listed in `tests\required_synthetic.txt` is missing from the build tree, for example because a module was left out or Python was not found. After adding or renaming a synthetic test, regenerate the list with `dev.cmd suite synthetic --write-required` and review the diff.

Each failed test gets one retry, except determinism checks and the `validation` suite. A test that passes on the retry counts as passed and appears as flaky in the report. Its first failing output is kept in `build\test-results\flaky.jsonl`.

A known flaky, non-critical test can be quarantined in `tests\quarantine.txt`: test name, tracking issue, owner and expiry date, tab-separated. Through its expiry date (local time), the test's failure is listed under "Quarantined" in the report and does not fail the run. After the expiry it fails again, and the run names the expired entry. Determinism checks and `validation` entries cannot be quarantined, and a malformed or repeated entry fails the run before any test runs.

Tests write images and reports to `build\artifacts\<entry>\`, never to the source tree.

**Fast iteration tier (`--fast`).** Pass `--fast` to `dev.cmd suite synthetic --fast`, `dev.cmd suite retail --fast`, or `dev.cmd suite vulkan --fast` to exclude entries labelled `slow` (long-running retail/Vulkan entries over ~20–30 s, and slow synthetic checks). Mixed tests can mark only their slow suite companion via `alamo_label_suite_slow` (`cmake\AlamoTestSuites.cmake`) so their `synthetic` and `vulkan` entries stay in the fast tier. Full `dev.cmd suite retail` and `dev.cmd suite vulkan` runs remain required for recorded PR evidence.

**Subsystem labels.** Non-lint tests and their suite companions also carry domain/subsystem CTest labels assigned in `cmake\AlamoTestSuites.cmake`: `render`, `ai`, `sim`, `saves`, `mods`, `smokes`, `outcomes`, `bench`, `ui`, and `audio`. Pass `-L` to `dev.cmd suite <suite> --` to intersect a suite with a subsystem (for example, `.\dev.cmd suite retail -- -L render`, `.\dev.cmd suite retail -- -L '"^ai$"'`, or `.\dev.cmd suite vulkan --fast -- -L render`), or to `dev.cmd test` across all suites. In `cmd`, plain `"^ai$"` is enough — `cmd` strips unquoted `^`, so keep double quotes around anchored patterns as noted under "Build and test". Always anchor `-L ^ai$`, because unanchored `ai` is a substring of the `retail` suite label and would select every retail test.

### Validation suite

`dev.cmd suite validation` plays the skirmish, campaign and land smokes twice, about two minutes in all. `suite retail` and `suite vulkan` do not include it. `suite all` does.

- `alamo_game_validation_sync_*` use synchronization validation, including what shaders read and write. They find missing or wrong barriers. The pinned layer does not report one case: two dispatches that write the same storage buffer with no barrier between them.
- `alamo_game_validation_gpu_*` use GPU-assisted validation, which checks shaders while they run. They find accesses outside a descriptor's range, and textures used in the wrong image layout. The layer's normal checks are off here, because the `sync` runs have them. The pinned layer does not check the range when a shader loads a whole struct, as the mesh and fixed-function shaders do with their draw data, so a wrong index there goes unreported.

A run fails on any validation error or warning the engine counts, and when validation is off. The engine logs these without counting them (`Context::on_debug_message`): loader messages, messages raised inside a third-party upscaler's own calls, and one notice the pinned layer prints at every GPU-assisted start. Both variants' settings are in `alamo_set_validation_env` (`cmake\AlamoTestSuites.cmake`).

`alamo_rhi_validation_probe_sync` and `alamo_rhi_validation_probe_gpu` make deliberate errors with the same settings and pass only when the layer reports each one. If a probe says an error was not reported, the game runs of that variant prove nothing, so look at the probe first, for example after a layer or driver update.

The pinned layer can lose GPU-assisted errors when a command buffer is reset or freed right after its wait. With GPU-assisted validation on, `Queue::submit` therefore waits for the queue to go idle, so those runs say nothing about timing between frames. The GPU probe also fails when the layer stops losing errors, because the wait can then go.

Read the first error of a failed GPU-assisted run first. After an error the layer skips its layout update for that command buffer, so thousands of `InvalidImageLayout` errors can follow that have no cause of their own.

To run one entry: `dev.cmd suite validation -- -R alamo_game_validation_sync_land`.

### Local test parallelism

On the 8-core, 16-thread development machine, use these defaults in the checkout's ignored
`dev.local.cmd`. Reconfigure with `dev.cmd configure` after changing them, including in existing worktrees.

```bat
if not defined CTEST_PARALLEL_LEVEL set "CTEST_PARALLEL_LEVEL=12"
if not defined ALAMO_RETAIL_JOBS set "ALAMO_RETAIL_JOBS=16"
```

`CTEST_PARALLEL_LEVEL` controls simultaneous tests. `dev.cmd suite synthetic` runs `tools/source_lints.py`
concurrently beside CTest (`-LE ^source_lint$`), so `12` keeps all 16 hardware threads busy without
oversubscribing the concurrent lint workers (benchmarked at `23.2s` with 0 flakes vs `26.7s` at `8`; `16`
can shave another ~1.5 s when the machine is otherwise idle). `dev.cmd suite retail` uses `ALAMO_RETAIL_JOBS`
instead when set. At configure time the same positive integer limits the seed processes in each AI outcome test
and its CTest processor reservation. The long Empire vs Underworld sweep can run all ten seeds at once.
Shorter sweeps use up to four so one can run beside it. Without the override each sweep uses up to four.
Use a smaller limit if other work competes for memory or CPU. Leave the machine-wide test slot count at one.

`dev.cmd test` and `dev.cmd suite` reserve one CTest game slot per rendered smoke, validation scene
or benchmark. `tests/game-resources.json` provides eight slots. On the development Radeon, starting
eleven hidden games together lost a device at swapchain creation (#2366). Other tests can use the
remaining parallel jobs. A custom `--resource-spec-file` must also define the `game` resource.

Time `dev.cmd suite synthetic` and `dev.cmd suite retail` back to back on the same build. Include startup and retries.
Check the two reports for the same tests, skips and failures, and the per-scenario reports under
`build/engine/apps/outcome/` for the same seed results. Keep the optional XML archive available at configure
time to include the limits tests. Queue time and compilation are separate from the test budget.

## Test slots

`dev.cmd check`, `dev.cmd test` and `dev.cmd suite` take one of this machine's test slots while their tests run (`tools\test_slots.py`). With the default single slot, a second job started meanwhile, from this checkout or another and by any user, waits instead of running beside the first and timing out. It prints which job holds the slot (process id, command and folder), repeats that every minute, and starts when that job exits, even if the job crashed: a slot is a Windows file lock, released by the system when its process ends. Set `ALAMO_TEST_SLOTS` (for example in `dev.local.cmd`) to let more test runs share the machine. The slots live in `%ProgramData%\alamo-dev\test-slots\` (`ALAMO_TEST_SLOT_DIR` overrides it). `python -I tools\test_slots.py status` lists the test and build slots, their holders, and the waits of the last seven days.

Builds queue the same way for a build slot (`ALAMO_BUILD_SLOTS`, default two), taken only while Ninja compiles, by every command that builds: `build`, `check`, `sync`, `play`, `package` and `train-profile`. The Rust launcher and hosted CI's object shards take none. When no slot is free, a build of at most 60 steps goes ahead without one.

The limit does not make a batch of builds finish sooner, because one build already uses the whole processor. Three clean builds started together took 536 s without a limit and 534 s with two slots (#2461). What it changes is when each one finishes (on average after 412 s, not 531 s) and memory: three at once left none of the 32 GB free, two at least 4.6 GB.

A command gives its build slot back before it asks for a test slot, and nothing that holds a build slot waits for a test slot or a turn to land. Keep it so when adding a command: a circle of waits would never end.

Each finished wait for a slot, or for a turn to land, is one line of `waits.jsonl` in the slot folder: how long, which command and folder, and which jobs it waited for. A job stopped while it waits leaves no line.

Each run also gets its own temporary folder, `build\tmp\<run>\`, and a copy of its report and JUnit files in `build\test-results\runs\<run>\`. `build\test-results\` itself keeps the latest run's files, and the 20 newest run folders of each kind are kept.

## Worktree pool

A new worktree starts with a full build. The pool is up to six permanent worktrees, `.claude\worktrees\pool-1` to `pool-6` in the main checkout, that keep their build trees between tasks. Moving a built worktree across ten merges (241 files) and building took 126 s; a new worktree at the same commit took 183 to 207 s (#2462). The fewer files differ, the more it saves.

1. **Take.** `.\dev.cmd worktree take <branch> --for "#2462"`, from any checkout, prints the worktree to work in: the free one nearest to the branch, or a new one while there are fewer than six. A new branch starts at `origin/main`. It links the toolchain and `extracted\` and copies the main checkout's `dev.local.cmd`. Taking the same branch again returns the same worktree.
2. **Release.** After the merge, run `.\dev.cmd worktree release` there. When all six are held, `take` reuses one whose pull request has merged, so finish follow-up work on a merged branch under a new branch.

Neither command switches a worktree that has uncommitted changes, or commits that are neither pushed nor merged. `.\dev.cmd worktree status` lists the holders.

| Tool | How a task gets its pool worktree |
| --- | --- |
| Claude Code | Run `take`, then enter the printed path with the `EnterWorktree` tool's `path`, instead of starting the session or an agent in a new worktree |
| Codex | Start the thread in the local checkout, run `take`, then use the printed path as the working directory |
| Antigravity | Run `take`, then open the printed path as the workspace, or give it to a subagent as its working directory |

`.\dev.cmd worktree audit` deletes nothing. It lists the other worktrees whose exact commit has merged and that have no uncommitted changes. Check that no session still uses one, then unlink the junctions it names with `[IO.Directory]::Delete("<junction>", $false)` before deleting the folder: a recursive delete can follow them into the main checkout's toolchain. Ignored files, such as logs and captures in `build\`, go with the folder.

Local builds use no compiler cache. Between two worktrees `ccache` had 0 hits in 1,163 compiles, because it does not rewrite absolute paths when clang-cl uses a precompiled header, and it made a first build slower (224 s).

## Working with Claude Code or Codex

Open this directory as the project root in either tool. Both use the development guide in `AGENTS.md`.

Claude Code also loads these checked-in files:

| File | What it adds |
| --- | --- |
| `.claude/settings.json` | Two hooks (`tools/claude_hooks.py`): an edit to a generated skill under `.claude/skills/eaw-*` or `.agents/skills/eaw-*`, or to `workflow/skills/upstream/`, is refused with the source to edit instead, and an edit under `workflow/skills/` reruns `tools/skills.py generate`. |
| `.claude/agents/` | `dev-check-runner` runs a `dev.cmd` command and returns only the outcome and first diagnostic from `build\logs\dev-last.json`. `vulkan-sync-reviewer` reviews Vulkan-path diffs for barrier, semaphore and lifetime hazards against the `engine/rhi` contracts. |
| `.mcp.json` | Documentation servers: Microsoft Learn (the C++ standard library, Windows APIs) and context7 (Vulkan, VMA and other library docs). Claude Code asks once before using them. |

The clangd and rust-analyzer language-server plugins (Anthropic plugin directory) give Claude code navigation. clangd
reads `build\compile_commands.json`, which `dev.cmd configure` writes, and needs `clangd` on `PATH`.
