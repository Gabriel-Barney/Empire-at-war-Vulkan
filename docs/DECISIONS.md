# Decisions

The standing product and engineering decisions that bind this repository: scope, platform, dependencies, port features
(camera, controls, graphics, fleets) and build policy. Code cites them by heading, as `docs/DECISIONS.md "Camera and controls"`, so a heading's text
is part of the contract: do not rename a heading that code cites.

Two other documents hold the rest. `docs/MODS.md` holds mod loading and mod compatibility (what a mod may rely on, the
mod-system decisions, the out-of-scope tag-ledger rows). `docs/SIMULATION.md` holds the simulation, determinism and
verification rules (fixed step, CRC, compilers and floating point, parity tiers, outcome tests). Build and test commands
are in `docs/DEVELOPMENT.md`.

This file was carried over on 2026-11-21 from the older checkout's `docs/DECISIONS.md` (`docs/LEGACY_DOCS.md` links it). Process and roadmap entries of
that file (branching, agent tooling, roadmap layout and workflow) were not carried over; they are history, not rules.

To add a decision, add a `## Title` section with a unique heading, then one line saying who decided and when, then the rule,
then why. Change or remove a decision only on Gabriel's word, and keep the old heading if code cites it (say what replaced
it). Mark port-only behaviour `[port]` or `[port: Gabriel]` in code and cite the heading here.

## Platform, compilers and scope

Gabriel, 2026-10-27 to 2026-10-29.

- **Windows x64 is the only supported platform.** No other platforms and no non-Windows code paths. The Xlib / XCB /
  Wayland surface code, the GCC build and its toolchain were removed (2026-10-29); GCC is retired, with no GCC-only fixes.
- **clang-cl builds what ships**, rendering is **Vulkan** only. Shaders are compiled to SPIR-V by DXC (`toolchain\dxc`),
  so the C++ compiler choice does not affect them. clang-cl is the only C++ compiler ("clang-cl is the only compiler"
  below); the compiler rules that protect determinism are in `docs/SIMULATION.md`.
- **Single player only.** Multiplayer is out of scope: no networking, lobby, online screens or MP-only work (see
  "Multiplayer code removed").
- **The original game's save files are not loaded.** The port uses only its own save format (N1); do not let the
  original's save layout shape the port's state.
- **Lua 5.0.2**, the original source, vendored and pinned (`toolchain\7_lua.cmd`). It keeps its 5.0 semantics: no 5.1+
  upgrade.
- **Parity target: base Forces of Corruption** is the content the port is measured against (Gabriel, 2026-10-28). How
  parity is judged (by behaviour within tolerance, not by matching retail's CRCs) is in `docs/SIMULATION.md`; the mod
  compatibility goal is in `docs/MODS.md`.
- RenderDoc is out of scope (its failed runs are not fixed). GPU captures of the original game use apitrace, which does
  not trace Vulkan. For the port's frames see "Vulkan frame captures".

## Vulkan frame captures

Gabriel, 2026-12-28 (#2200).

GFXReconstruct (MIT) captures and replays the port's Vulkan frames. `tools\gfxreconstruct.cmd` builds one pinned commit
from source into `toolchain\gfxreconstruct`. It is an optional development tool: no build or test needs it and it never
ships. The steps are in `docs/DEVELOPMENT.md` "Capture a Vulkan frame".

- **Nsight Graphics** was the first choice, but its release notes require an NVIDIA driver and the development machine
  has an AMD card.
- **RenderDoc** stays out of scope.
- GFXReconstruct has no window for browsing a frame. Its replay writes the frame as an image, lists every call and dumps
  the render targets, buffers and descriptors of the draws you name.

## Live play and battle saves

Codex, under Gabriel's delegated decision for #1516, 2026-12-11.

The game chooses its simulation settings at launch (#1498). Live play enables space steering for large battles, parallel
combat with per-unit random streams, and tactical AI amortization when tactical AI is available. Smoke scripts and
benchmark runs leave all three off. Steering changes how ships navigate. Parallel combat and spreading AI work across
ticks reduce the work on the critical path during play. Scripted runs keep their existing comparison baseline.

Ships are steered only in a battle with 100 ships or more, all sides together and fighters not counted
(`sim::kLiveSteeringShips`); ships in flight are steered until fewer than 75 are left. At each change they fly on from
where they are and get a new path to the same goal. In every smaller battle they fly the paths of retail's planner.
Taking the recommended option in the TR parity run, 2026-12-26 (#2185, #2217): the planner reproduces retail's
recorded flights, steering does not. Above that number the planner no longer fits a 16.7 ms tick when every ship gets
a new order every two seconds.

Keep the host's settings on load (#1515). Accept saves across modes without changing the save format. This keeps
existing saves usable and lets a benchmark apply the same rules to every input. A cross-mode load can change
the course of a battle on the next tick. For an exact continuation, use the same modes as the writer.
See `docs/SIMULATION.md` "Battle save comparisons".

The #1898 real-time space experiment opts in with `live_space 1` in its recipe. It applies the live settings
both when regenerating that save and when replaying it. Fixed-frame scenarios and benchmark defaults stay unchanged.

## Multiplayer code removed

Gabriel, 2026-10-29 (scope) and 2026-11-07 (CU7, removal).

The code once kept for multiplayer is removed, not kept on disk: the bit-packed network wire codec, the network /
lockstep scheduler paths (receive from peers, command turns, MaxAhead, FrameSync retuning, late-command bumping), the
EventBus parallel lanes, the multiplayer lobby screens, the MP-only auto-resolve dialog with its Withdraw action, and the
tactical fog overrun reveal of networked game types (`FogOfWar::service_overrun` stays with its tests). Online screens
(buddy, clan, validation, internet login) and network-only command details are out of scope too.

Layouts did not change: the `.acmd` header and the N1 saves still carry the late / mode / turn / max_ahead bytes, written
as the constants 0 / 0 / 1 / 2 and checked on read, so goldens and saves stay byte-identical.

## clang-cl is the only compiler

Gabriel, 2026-12-25 (#2121). Replaces "MSVC is the only compiler" (2026-11-21).

- **One compiler, pinned.** The engine and its tools build only with the clang-cl, lld-link and llvm-lib that
  `toolchain\14_llvm.cmd` installs (LLVM 22.1.8, by SHA-256), in daily builds, CI, nightly checks and packages. Not older
  than 22: AddressSanitizer broke every `catch` by name on Windows before it (llvm/llvm-project pull request 159618).
  `cmake/clang-cl.cmake` names them by full path and `CMakeLists.txt` stops on any other compiler, `cl.exe` and an LLVM on
  PATH included. There is no second compiler to compare with, and no `__clang__` / `__GNUC__` branches in project code;
  vendored sources keep their own.
- **The MSVC download stays.** clang-cl uses its C++ standard library, C runtime and the Windows SDK. The Command Center
  (Rust) still links with its linker, and the setup scripts that build FFmpeg and the validation layer still use `cl.exe`.
- **Floating point.** `/fp:precise` and `-Xclang -ffp-contract=off` on every target, vendored code included. The second is
  needed because clang fuses `a*b+c` into one FMA under `/fp:precise` as soon as the CPU baseline has FMA (passed via
  `-Xclang` rather than `/clang:` so `ccache` direct mode accepts it with identical LLVM IR). clang warns that one
  overrides the other (`-Woverriding-option`), so that warning is off.
- **Warnings are errors.** `/W4 -Wconversion -Wsign-conversion -Wnon-virtual-dtor` in project code; vendored code is exempt
  where it is built.
- **Before a high-risk change lands:** the nightly checks (`dev.cmd check --preset analyze` and `--preset asan`), Debug
  (`dev.cmd check --preset debug`) and optimized Release runs, and the determinism checks in `docs/SIMULATION.md`.
  `landing` does not require the nightly ones (Gabriel, 2026-11-21, #10 decision 3). The issue "Nightly checks: last
  passing" holds the dated last-passing commit.
- **Limits.** Compiler portability is not promised. Undefined behaviour and races are caught only by the nightly checks,
  the tests and review, so code that converts out-of-range values keeps using the defined helpers
  (`alamo/core/x86_int.hpp`, `alamo/core/frames.hpp`).
- **Goldens.** The goldens written by MSVC builds passed unchanged in the first clang-cl build, so they stay the
  reference. Comments that record a past measurement on MSVC are history and may stay.
- Why: on three retail scenes the mean tick was 8 to 9 % shorter than with MSVC 14.51, with the same per-tick checksums
  (2026-12-25, Ryzen 7 7800X3D). MSVC also miscompiled `computesizes` in Lua's `ltable.c`.

## Packages use ThinLTO

Recommended option of #2129 (2026-12-25), pending Gabriel's review.

- `dev.cmd package` and the `package` preset optimise across the whole program at link time (`ALAMO_THINLTO`). Daily
  builds, `landing` and the nightly checks do not, because every link becomes slow.
- The unsupported-CPU check (`engine/apps/cpu_check`) is left out: it must not take in code from the rest of the program.
- A change to the package's compiler settings runs the synthetic, retail and vulkan suites with `--preset package`.
- Why: against the same commit without it, the mean tick was 4 to 9 % shorter on three retail scenes and 7 % on a 400-ship
  Thrawn's Revenge fleet battle, with the same per-tick checksums (2026-12-25, Ryzen 7 7800X3D).

## clang-tidy is the nightly analysis

Recommended option of #2128 (2026-12-25), pending Gabriel's review. Replaces MSVC `/analyze`.

- `dev.cmd check --preset analyze` builds, then runs clang-tidy with the clang static analyzer over every project source
  (`tools/analyze.py`). `.clang-tidy` lists the checks: ones that find real bugs, not style. Vendored and generated code
  is out of scope.
- A finding not in `tests/analyze_baseline.txt` fails. A real bug is fixed or filed; only a finding accepted on purpose
  goes in the baseline. An entry is a check, a path and a message, not a line, so unrelated edits do not churn it.
- A stack frame over 16 KB is a finding too, from the sizes the compiler writes (`ALAMO_STACK_USAGE`). Test sources (a path
  with a `tests` folder) are left out: synthetic tests build sessions and battles as locals, and each growing test raised
  it again (#1834). For test frames the ASan run is the remaining check.
- AddressSanitizer runs beside it: the synthetic suite on LLVM's runtime, without the tests labelled `no_asan`
  (deliberate crashes that ASan would intercept). A test that ASan slows far past its plain limit gets an ASan-only limit
  (`alamo_asan_test_limits`, with its measured times), never a higher global one (#1834).

## Packages use a recorded gameplay profile

Recommended option of #2131 (2026-12-25), pending Gabriel's review.

- **Trained locally, checked in.** `dev.cmd train-profile` writes `cmake/package.profdata`, because the release runner has no
  game data. How and when to retrain is in `docs/DEVELOPMENT.md` "Package profile".
- **Only the `package` preset uses it** (`ALAMO_PROFILE`, `cmake/AlamoProfile.cmake`). Daily builds and `landing` do not.
- **A stale profile never fails a build.** Clang ignores the counts of a function whose control flow changed and warns;
  `dev.cmd package` prints the share of functions that still match.
- **Code the training never ran is not treated as cold.** The profile leaves such functions out (`--sparse`). With their zero
  counts clang would move them to the cold section and optimise them for size, although they may be a mod's hot path.
- **The profile fits any checkout.** Clang puts the source path in the names of file-local functions, and a hash of it in
  every name from an anonymous namespace. `-static-func-strip-dirname-prefix` and `-ffile-prefix-map` do not change that
  hash, so `tools/profile_compile.py` passes the source relative to the build folder. The build folder must therefore
  stay directly under the root, as `build-package` and `build-profile` are.
- **The unsupported-CPU check has no counters**: it runs before the C runtime, and the profile runtime, have started.

## No C-runtime math in sim code

Gabriel, 2026-11-29. Was listed among the deferred side goals as "a C-runtime math ban in sim folders"; it is a
determinism rule, not a speed goal.

Sim code (`tests/simulation_paths.txt`) does not call CRT transcendentals (`sin`, `cos`, `pow`, `exp`, `log`, `atan2`
and the rest, with their `f` / `l` variants); it uses `alamo/core/dmath.hpp`, built only from IEEE `+ - * /` and
`sqrt`. `sqrt`, `floor`, `ceil`, `trunc`, `round`, `fmod` and `fabs` are exact and allowed. The CTest
`alamo_core_sim_math_lint` (`tools/lint/check_sim_math.py`) enforces it. The lint scans the C++ files of the
simulation paths and of `engine/core`, with the exclusions `tests/simulation_paths.txt` lists (`core/src/dmath.cpp`,
the implementation, is one). Older calls it still tolerates are in `tools/lint/sim_scope_baseline.txt`, which only
shrinks. Why: CRT transcendentals are not specified to
the last bit, and an MSVC runtime update or the CPU-dependent code paths inside the CRT can change their results, which
would move per-tick CRCs, saves and goldens with no change to the port.

## Approved third-party dependencies

Gabriel, 2026-10-27 onward. `engine/` takes no third-party dependency without Gabriel's OK. Each approved one is pinned
by exact version and SHA-256 with a setup step under `toolchain\` (`toolchain\2_setup.cmd`), or vendored in the tree
where its row says so.

- **Development UI:** Codex, under Gabriel's delegated decision for #2205, 2026-12-27. Use the existing HUD text
  and quads for the console, inspector and visual log. These tools need only a few controls and can share the game's
  font, input and render paths. Dear ImGui is not approved as a dependency.
- **Lua VM:** Lua 5.0.2 (see the scope section).
- **Renderer:** Vulkan-Headers 1.3.296.0, Vulkan Memory Allocator 3.3.0 (MIT, approved 2026-10-26) and DXC 1.8.2407
  (`dxc.exe` at build time; `dxcompiler.dll` and `dxil.dll` loaded at run time, approved 2026-10-26), pinned in
  `toolchain\3_renderer_deps.cmd`. The validation layers (`toolchain\4_validation_layers.cmd`) are a development tool
  and never ship.
- **Audio + video:** miniaudio 0.11.25 for audio (`toolchain\8_miniaudio.cmd`); FFmpeg's Bink decoder for the game's Bink
  video. FFmpeg 8.1.3 is built by `toolchain\9_ffmpeg_bink.cmd` as an LGPL v2.1-or-later shared build with only the
  `bink` / `binkaudio_rdft` / `binkaudio_dct` decoders and the `bink` demuxer (no gpl, version3 or nonfree parts).
  Licence mode is dynamic linking: `engine/video` loads the unmodified DLLs at run time (no import libs), they ship beside
  the exe with `COPYING.LGPLv2.1`, and a user can drop in their own build.
- **LLVM 22.1.8** (`toolchain\14_llvm.cmd`): the clang-cl compiler, lld-link, clang-tidy and the profile and
  AddressSanitizer runtimes. A build tool; nothing of it ships.
- **Particles:** a GPU particle system (a design choice, no library).
- **SMAA:** the reference SMAA (MIT), vendored unmodified in `engine/render/third_party/smaa/` (Gabriel, 2026-11-13).
- **XeGTAO:** `engine/render/shaders/ssao.hlsl` adapts parts of Intel's reference shader (MIT); the notice is in
  `engine/render/third_party/xegtao/` and ships with the package (#1997).
- **FSR and XeSS:** see "FSR upscaling" and "XeSS upscaling".
- **Dropped:** no binary XML cache and no Lua bytecode cache (Gabriel, 2026-10-30): scripts and XML load from source.
  No Tracy; no AVX2 dispatch (baseline SSE2, no CPU-feature dispatch).

## Retail shaders are translated at run time

Gabriel, 2026-12-01, recording what the code has done since before the 2026-11-21 migration; runtime DXC was approved
2026-10-26.

The port has no closed list of effects: every effect is looked up by name through the VFS, mod folders first. A
fixed-function pass uses a built-in program. So does a programmable pass whose effect name is in the built-in table
(`engine/materials/src/programs.cpp`, the most used base-game effects), even when a mod supplies that effect file.
Built-in programs are compiled at build time by `dxc.exe`. Any other pass with a supported vertex and pixel shader pair
(shader model 1 to 3; a model-3 stage needs both stages at model 3) is translated: `shaderxlat` to HLSL, then runtime
DXC to SPIR-V, on background jobs where the job system has workers, and cached on disk. `dxcompiler.dll` and
`dxil.dll` are loaded at run time and copied beside the exe; nothing links against them. Effect selection, fallbacks
and unsupported cases are in `docs/MODS.md`.

Why: the game and its mods ship effects as compiled bytecode, so hand-written shaders alone cover only a fixed part of
the base game.

## Vulkan is loaded at run time

Gabriel, 2026-12-01, recording what the code has done since before the 2026-11-21 migration.

No target links the Vulkan loader. The Vulkan headers are built with `VK_NO_PROTOTYPES`, the renderer resolves its entry
points when it starts, and VMA is given its functions at run time. (`alamo_headless` links DXGI, only to report the GPU
name and driver in benchmark results.)

Why: headless runs, tools and tests that draw nothing do not need a graphics backend to start.

## Command Center launcher

Gabriel, 2026-11-13.

- The Command Center launcher (Rust, egui) lives in `launcher/`, beside `engine/`, never linking engine code. It starts
  `alamo_game.exe` with profiles, mods, Workshop items, saves, graphics options and diagnostics. Build and test it with
  `dev.cmd launcher` / `dev.cmd launcher-test` (`docs/DEVELOPMENT.md`); it is not part of the engine build.
- The engine's dependency rule covers `engine/` only, but the launcher's crates are pinned by `launcher/Cargo.lock`, and
  a new direct crate needs Gabriel's OK like an engine dependency. Rust 1.100.0 via rustup-init 1.29.3 (pinned
  SHA-256) in `toolchain\rust`, set up by `toolchain\12_rust.cmd`, linking with the project-local MSVC.
- **No Valve code in the launcher.** No `steamworks` crate and no `steam_api64.dll` (its SDK agreement is for Steamworks
  partners). Subscriptions, install state and download progress come from Steam's files on this PC
  (`appworkshop_32470.acf`, `workshop\content\32470`, `workshop\downloads\32470`); item details from Steam's public web
  API (`GetPublishedFileDetails`, no key). Subscribe, unsubscribe and update open the item in the Steam client
  (`steam://`) and the launcher watches the files for the result. In-launcher Workshop search needs the user's own Steam
  Web API key (`QueryFiles` refuses without one); without a key, Browse opens the search in the Steam client.

## Menu battle transitions

Codex, 2026-12-14, implementing the requested behaviour in #1628.

Fade the outgoing battle for half a second during the regular map cycle. Load behind black and reveal the next battle
over two seconds once its camera and scene are ready and it has run at least four tactical frames. The menu keeps its
music, logo, buttons and cursor. The first menu opening retains its separate fade.

If a battle ends early on an idle menu, advance directly to the next entry behind black. TR's last battle
can end seconds before its deadline. Restarting it then briefly shows the same map before the next switch.
During active input restart the current entry and its timer. A switch already in progress keeps its chosen map.

Retail TR and FotR dim the logo with the battle. Keeping it visible makes the menu usable throughout the change.

## Camera and controls

Gabriel, 2026-10-27 (later rows dated). Port features beyond the original, binding for the cameras, bindings, HUDs and
the game host; marked `[port: Gabriel]` in code.

- **Pause:** a pause button on the galactic and the tactical level, plus a rebindable pause hotkey. A pause goes through
  the command stream (port event 63, subtype `kPortPauseSubtype` "PA"), so replays stay valid. In a battle it stops the sim
  ticks: it changes when they run, never what they compute. On the campaign map it stops the galaxy, as in retail, and the
  ticks go on, so orders, story events and scripts still run (2026-12-26, #2149; `docs/re/GALACTIC_PAUSE.md`).
- **Camera FOV:** adjustable field of view for the galactic and the tactical camera, separate settings. Presentation
  only, never read by the sim. A chosen tactical FOV also holds in the overview levels, and keyboard and edge
  panning scales with it, so the view moves across the screen as fast as with the data's FOV (2026-12-25, #1816, #1817).
- **Galactic map FOV zoom (2026-12-11, #1526):** rebindable **Galactic Map Zoom In** and **Galactic Map Zoom Out**
  actions in Camera Controls, defaulting to mouse wheel up and down, narrow and widen the galactic camera FOV within
  its existing `[15°, 60°]` range during play. When a wheel direction is bound to galactic map FOV zoom, it adjusts
  FOV instead of triggering retail's wheel planet closeup zoom. In a planet's close-up the plain wheel down always
  returns to the galaxy (2026-12-26, #2158). Presentation only, never read by the sim.
- **Tactical camera rotation:** a full 360 degrees, free on yaw, pitch and roll with no clamps (`free_rotation`).
- **Movement keys:** camera movement defaults to W A S D in both modes (rebindable). W, A, S and D are used only for
  camera movement: any default hotkey on them, with or without Ctrl / Shift / Alt, moves to another key. The arrows freed
  by this drive yaw / pitch, Numpad 4 / 6 roll.
- **Queueable unit actions:** Shift+click queues an order after the unit's current ones; a plain click clears the queue.
  Each queued order is a command in the stream with a "queued" flag; the queue lives in the sim, so it is deterministic
  and replays. The HUD draws each unit's queue as a dotted path with numbered markers.
- **Mission holocron opens at campaign start** (2026-11-13; updated #1528): a new galactic conquest (not a loaded save,
  skirmish or the attract demo) opens the mission holocron by itself once its first story chapter is added and no other
  story dialog, cinematic or battle prompt is up; a campaign with no chapter in its first 300 unlocked ticks never opens
  it. Retail only flashes the holocron button. Presentation only.
- **Squadron wings** (2026-11-13): in tactical battles the local player's fighter squadrons form one wing and its bomber
  squadrons another. Buttons at the left edge (FIGHTERS n / BOMBERS n) and F2 / F3 select a whole wing, Shift adds it,
  Ctrl centres the camera only, a second press within 0.4 s centres the camera; whole squadrons up to the 127-unit cap.
  (The squadron-of-12 resize of the same day was removed on 2026-11-17; squadrons are retail's, see `docs/MODS.md`.)
- Fleet and ship names, fleet cohesion and fleet groups are their own sections below.

## Fleet and ship names

Gabriel, 2026-11-13. `[port: Gabriel]`; retail has no such names.

The player can name and rename their own galactic fleets and individual ships (any unit in one of their fleets or on a
planet's surface). A double click on an own fleet-organiser pad (fleet header or unit pad) opens a rename prompt: up to
32 characters (`kMaxObjectNameChars`), Enter saves, Esc cancels, an empty name restores the default. The rename is a
port-only command in the stream (PortExtension subtype `RN`, `kRenameSubtype`) applied by `GalacticSim::rename`. A name
belongs to its object: a ship keeps it across fleets, landings and battles; a merged-away fleet loses it. Names are
presentation only: saved since `galactic.state` v7 but not hashed, so CRCs and goldens do not change. Names show as
organiser-pad tooltips; a named ship gets its own pad instead of joining its type's stack. On the galaxy map an own
named fleet's name is drawn under its fleet button, in the planet name's font and the owner's colour (#157). In a battle
a selected own unit whose galactic unit has a name gets its own selection portrait, with the name as its tooltip (a
company's soldiers share the company's name); the HUD reads the battle participant's galactic unit, so the battle
itself carries no names (#157). Other players' names are not shown.

## Fleet cohesion

Gabriel, 2026-11-13, built as a port feature (not retail).

A per-player Loose / Tight setting for space battles. Loose is the default and retail behaviour (each ship slows down so
that the ships of an order arrive together, 0x5d4730; #2217), and every AI, Lua and script move is Loose. Tight: the
player's own UI moves, queued ones too, cap every non-fighter ship at the order's slowest such ship's max speed
(`MoveOrder::cohesion_tight`); fighters and a lone ship are not capped; a stop or a later loose order clears it. Toggled
by **O** (hotkey slot 162 `FleetCohesion`) through the port command subtype `kPortFleetCohesionSubtype` ("FC"), so
replays carry it; the battle HUD shows "Fleet cohesion: Loose / Tight (O)", and a left click on that line toggles it as
O does (#157). The preference lasts across the battles of a session and is kept in the options profile
(`fleet_cohesion`, #157): a new game starts with the last choice, a loaded save keeps its battle's. Land ignores it
(land group moves already share the slowest member's speed).

Pace (#157, 2026-12-04): the capped ships of one tight order form a pace group (`MovementSystem` `Unit::cohesion_group`,
saved and hashed only when set). Each frame a member's progress is how much nearer its goal it is than at its path's
start; a member more than 15 frames of cruise ahead of the group's least progress plays its path slower, down to a hold
at twice that lead. So a speed factor on one ship (an ability, disabled engines) slows the rest, and quick turners wait
while a slow-turning ship comes about. An immobilised ship (speed factor 0) does not hold the group, and an arrived or
stopped ship leaves it.

An attack on a moving target follows retail (0x5d51e0, 0x5d55f0): when one ship of a layer would end out of range, the
whole layer gets a new arc, and from then on its ships fly at their own speed. `[port]` A player's ships that attack
one target count as one group, also when they got their orders apart; retail keeps each order's ships together. Taking
the recommended option in the TR parity run, 2026-12-26 (#2268): it needs no lasting group in the battle save.

The ships of an attack on a chosen hard point stop on an arc around that point when the target is a station, and around
the centre when it is a ship (0x583930). `[port]` If the point would be out of range from an arc around the ship's
centre, the arc lies around the point. By retail's rule, as read in the decompile, ships would never get into range of
the far end of an Executor. An order that never gets into range is worse for the player than a different stop. A retail
recording settles it: two Nebulon-Bs coming from the bow, ordered onto the stern-most hard point of an Executor (#2268).

## Fleet groups

Gabriel, 2026-11-13.

Fleet groups (Total War: Warhammer 3 style persistent unit groups in tactical battles) are built although they are not
retail behaviour. Design: the claude.ai doc "Fleet groups design" (2026-11-13). Rules:

- **Off by default** (`[port]` option; `alamo_game --fleet-groups`, `SessionSpec::fleet_groups`,
  `TacticalBattle::enable_fleet_groups`). Off, no group can exist: every tier-1 rule, tier-2 distribution and golden CRC
  is unchanged. With it on, the save carries the `battle.fleet_groups` chunk in every battle, and group state enters
  the tick CRC only once a group or a reinforcement pick (#645) has been made in the battle; a save made with it on loads only in a session with it on. The player turns it
  on with "Fleet Groups (new games)" in the port's Camera and Controls dialog (profile key `fleet_groups`, 2026-11-22):
  it applies to games started afterwards, while a game in progress and a loaded save keep the setting they started
  with. `--fleet-groups` turns it on whatever the option says. (The retail Gameplay dialog takes no port controls.)
- Groups are shown inside the retail selected-unit bar (a framed run of portraits per group), not as a separate strip. Layout (2026-11-22):
  groups first in creation order, each a framed run of per-type portraits under a header tab (number, name, a lock
  when locked; a tab click selects the whole group), then the ungrouped units by type; past the last slot one "+N"
  slot holds and selects the rest.
- A **locked** group keeps its members' offsets, moves at its slowest member's speed **and waits for stragglers**
  (leaders slow down when a member falls behind).
- Fleet cohesion stays separate: a locked group's move is one single-ship order per member, which Tight cohesion leaves
  uncapped, so the group's own cap applies.
- Merge and split (2026-11-22): the oldest selected group's tab shows Merge when the selection spans two or more groups (the
  groups fold into the oldest, which keeps its id, name and lock; slots are recaptured; at most 40 members) and Split
  when the group is only partly selected (a new group of the selected units). A right click on a tab renames the group.
- World visuals (2026-11-22), presentation only, drawn with the unit selection circles (no new art): a selected locked
  group gets one ground outline enclosing its members in the player's selection colour, and while a ground move is
  aimed (order button held) a faint circle shows at each member's destination slot, turned with the drag's facing; the
  slots come from the same plan the order uses (`TacticalBattle::fleet_move_preview`).
- Hotkeys N (new group), U (ungroup), Y (lock / unlock), slots 163..165. Every fleet group order is one PortExtension
  event (id 63) of subtype `kFleetGroupSubtype`, so the original event catalogue is unchanged.
- Opening fleets (#173, amended by #1774 on 2026-12-14) form fresh groups each battle when the option is on.
  Human ships in the opening deployment join their galactic fleet's group or start another if it is full. AI players
  get no automatic groups. Deployed units keep their group controls.
- Reinforcements (#1774, superseding #645) arrive ungrouped. Drag from an available portrait and release over a
  valid point. The pad shows stack counts and has no group picker. Existing saves and recordings can still contain
  `AssignReserve`. The simulation reads and hashes those picks, then clears them on the last unload without
  assigning the arriving units.

## Fleet cohesion and names follow-ups

Gabriel, 2026-12-04 (#157).

The last port-feature follow-ups of "Fleet cohesion" and "Fleet and ship names" are built: cohesion's speed-factor
pace, slot-keeping waits, the clickable HUD line and the saved preference; names on the galaxy map and in battles. Both
stay port features: Loose cohesion and unnamed objects are retail behaviour, and every golden CRC is unchanged.

## Modern HUD removed

Gabriel, 2026-11-28. Replaces "Modern HUD: exception to the current focus" (2026-11-24, issue #520).

The second HUD style is removed, not kept on disk: the Modern tactical and galactic views, the Modern / Classic switch
(its F9 hotkey and the `hud_style` profile key), the alert jump key (F4), the Interface options page with the Modern options, and the HUD
feeds and read-only sim queries only Modern read (the alert strip, drop zones, idle units, lagging fleet members, group
and wing health, hero slots). The retail HUD is the only HUD. Click and draw rules that were pulled into shared functions
while Modern was built stay, because the retail HUD calls them. A video profile that still has `hud_style` or `hud_*`
Modern keys loads; the keys are ignored and dropped on the next save.

## Tactical 360 stays at its v1 scope

Recommended options of #1209, #1210, #1211, #1212 and #1213, taken in an unattended run (2026-12-07) after the
Tactical 360 playtests (#1181, #1182).

None of the five deferred extensions is built: the galactic camera keeps its retail-derived controls (#1209; amended
2026-12-11 by #1526 for rebindable galactic map FOV zoom under "Camera and controls"), the space
pivot stays on the tactical plane (#1210), the orbit stays yaw-around-up / pitch-around-right with Alt+MMB roll and no
trackball style (#1211), the HUD gets no compass or pivot overlay beyond the radar's footprint and heading chevron
(#1212), and zooming out to the overview keeps the player's roll and pitch, with Backslash and End to level it (#1213).

Why: the land and space playtests turned up nothing that any of them would fix (the one defect, the land orbit snap at
the terrain, was fixed in the orbit itself). None of them is retail behaviour, and "Tactical camera v1 scope" covers
the v1 scope only.

Revisit any of them on a player's report that Tactical 360 needs it; the galactic camera also once Classic Retail
(#1185) is verified.

## Tactical camera v1 scope

Gabriel, 2026-12-05 (#1178). The v1 scope of
`docs/camera-rework-proposal-v2.md` (tactical land and space battles). Marked `[port: Gabriel]` in code.

- **Scope:** the Tactical 360 mode (quaternion orbit, MMB grab-pan, continuous strategic zoom, selection focus, terrain
  clearance, radar footprint, `LMB + RMB` chord orbit) and its tests, fixes and refactors are covered. The galactic
  camera, manual space altitude, trackball orbit styles, HUD compass / pivot overlays and auto-level on zoom-out stay
  deferred until the playtests (#1181, #1182) are in; each needs its own decision.
- **Rollout:** decided after the playtests; see "Tactical camera rollout" below.
- **Land roll:** land keeps full 360-degree yaw and roll, as "Camera and controls" says; free pitch is limited only
  where the eye would enter the terrain (the spring arm keeps it `Min_Height_Above_Terrain` clear). The orbit's pitch
  stops there too (#1182): it does not turn on under the ground while the drawn pose is lifted.

## Tactical camera rollout

Recommended options of #1181 and #1183, taken in an unattended run (2026-12-07) on the scripted land and space
playtests (`ALAMO_SMOKE_CAMERA=1`, `engine/apps/game/app/app_script_camera.cpp`; evidence on #1181 and #1182).

- **New profiles start in Current Controls** (`tactical_camera_mode=current`); Tactical 360 stays opt-in in Camera and
  Controls. Existing profiles keep their saved mode.
- **Chord orbit is on by default** (`chord_orbit=1` in a fresh profile): once Tactical 360 is chosen, `LMB + RMB`
  orbits. It acts only in Tactical 360; Current Controls keeps retail's Both Mouse Buttons Rotate. A profile saved
  before this keeps the `chord_orbit` it wrote.

Why: the chord passed every scripted check (both press and release orders, re-press while draining, box and double-click
selection, double-press moves, the ability palette and its targeting, focus loss), so the proposal's step-4 condition
for making `LMB + RMB` the Tactical 360 orbit is met. The proposal keeps Current Controls as the rollout default, and
nothing in the playtests argues for changing a retail player's first camera: the playtests were scripted, not played by
a person, and Classic Retail (#1185) is not verified yet.

Revisit if players who try Tactical 360 prefer it as the first camera, or once Classic Retail is verified.

## Current focus lifted

Gabriel, 2026-12-17. Replaces "Current focus: parity tiers 1 and 2 only" (2026-11-10).

Work is no longer limited to tier-1 and tier-2 parity, and tier-3 work (internals, performance, port-only features)
needs no named exception. The sections that were exceptions to the focus keep their scope and conditions. Why: the rule no longer
steered the work (Gabriel: "it doesn't seem like it's doing anything that helps us anymore").

## Inline tick timing

Codex, 2026-12-30, following the recommended option in #2115 during automatic implementation.

At 30 ticks/s, inline play and real-time benchmarks measure elapsed time in microseconds and accept a tick up
to 1 ms before its 1/30 s period ends. Each tick starts the next interval at the actual sample time, with no
catch-up. Other speeds, dedicated and headless pacing keep the retail millisecond gate. The simulation still
advances by 1/30 s per tick.

Two refreshes at 60 Hz can take 32.8 ms. Rounding the timestamps to milliseconds could make that interval
look like 32 ms and hold the tick for another refresh, leaving the drawn motion almost still for a frame.

## Graphics and display

Gabriel, 2026-10-28 (later rows dated). Port features beyond the original. Presentation only, never read by the sim;
marked `[port: Gabriel]` in code. Most are settings on the Display or
Graphics page. Three have no setting: refresh-rate interpolation is always on in live play and real-time benchmarks,
galactic Hor+ always applies above 4:3, and the frame is always drawn in 16 bits per channel and dithered for display.

- **Refresh-rate aware:** views interpolate between the last two sim snapshots (render alpha from tick timing), so
  motion is smooth at any refresh rate instead of stepping at 30 Hz.
- **V-sync mode:** FIFO (standard) or Mailbox (low latency); V-sync off asks for Immediate and falls back to
  Mailbox, then FIFO. Mailbox falls back to FIFO where the device lacks it, and the Display dialog shows the mode in use.
- **Frame rate cap:** Off, the display's refresh rate, or a custom 20 to 500 fps; works with V-sync on. With V-sync (FIFO) a
  cap at or above the refresh rate is left to the display (2026-12-25, #2009): a second clock at the same rate drifts against
  it and shows frames twice.
- **Anti-aliasing list** (2026-11-13): the original's D3D9 back-buffer MSAA was never ported; the list is one exclusive
  choice of Off, SMAA, TAA, MSAA 2x, MSAA 4x, MSAA 8x, one fixed level each. The renderer keeps `RecordOptions::taa`,
  `smaa` and `msaa` independent so they can stack through options and `alamo_render` flags. TAA uses Halton(2,3)
  jitter, depth reprojection with per-object motion vectors (`Instance::motion_id`), and depth-based disocclusion
  rejection; skeleton animation is not in the motion vectors. Alpha-tested foliage gets no MSAA smoothing.
- **Ambient occlusion:** half-resolution GTAO from depth, land battles only, off by default, one checkbox and no quality
  levels. It replaced the 12-tap spiral SSAO on 2026-12-29 (#1997, decided in an unattended run, pending Gabriel's review
  of the comparison): clearer contact under units and at building bases for about the same GPU time (4K: a tenth more
  for the pass). Numbers and limits are in `docs/research/ambient-occlusion-recommendation-2026-12-04.md`.
- **Anisotropic filtering:** Off, 2x, 4x, 8x, 16x (clamped to the device) for every linear-filtered world texture.
- **Render Scale:** 50, 60, 67, 75, 85 or 100 % of the window's pixels for the 3D scene; HUD and dialogs stay native
  (profile key `render_scale`).
- **Upscaler lists:** Upscaler (Off, AMD FSR, Intel XeSS; key `upscaler`) and Upscaler Quality (Native AA, Quality,
  Balanced, Performance, Ultra Perf., each with its ratio; key `upscale_quality`), apart from Anti-aliasing. While
  Upscaler is Off, Upscaler Quality is greyed out; while an upscaler is on, Anti-aliasing and Render Scale are.
- **Detail lists** (Gabriel, 2026-12-01, recording the code): the original's seven 0 to 100 detail sliders are lists
  of named levels on the Graphics page. Particle, Mesh, Shader and Environment have Low, Medium, High and Ultra; Water
  and Texture have Low, Medium and High; Shadow has Off, Low, Medium and High, retail's ShadowDetail 0 to 3 (2026-12-03,
  #1023: retail's slider has four positions). A Detail Level list (Low, Medium, High, Ultra, Custom)
  sets all seven, and a mix that matches no level shows as Custom. The profile keeps the 0 to 100 values.
- **Display Mode list** (2026-11-13): replaces "Run in window". **Fullscreen** switches the monitor to the picked mode
  and takes exclusive Vulkan full screen (`VK_EXT_full_screen_exclusive`; alt-tab minimizes and restores the desktop
  resolution; without the extension a frameless window over the switched monitor). **Borderless fullscreen** keeps the
  desktop resolution. **Windowed** is a framed window. Profile key `window_mode=fullscreen|borderless|windowed` (old
  `windowed=0|1` still loads).
- **UI scale** (2026-11-13): 100 % to 500 %; at scale s one HUD canvas unit is s x 1440 / 768 physical pixels, so 100 %
  is the original's size on a 1440p screen. Past the original's fit-the-screen size only text keeps growing (at most
  4 / 3). The game starts at 100 % whatever Windows' display scale is; scripted, smoke and benchmark runs keep the
  original fitted UI. Profile key `ui_scale`.
- **The F11 overlay moves** (recommended option of #2011, 2026-12-25, pending Gabriel's review): Ctrl+F11 takes the
  frame-time overlay round the four corners and the top and bottom centre, clear of the command bar, the minimap, the
  objectives and the hero portraits. The capture badge and toast go with it. Profile key `overlay_anchor` (default
  `top_right`).
- **The scene is 16 bits per channel** (decided during the unattended run of #1955, 2026-12-29, pending Gabriel's review):
  the world, its post chain and the HUD are drawn in `R16G16B16A16_UNORM`, and one last pass (`Renderer::draw_output`)
  writes the frame to the image shown through the Gamma setting, with up to 0.45 of a step of that image's format of fixed
  per-pixel noise (`engine/materials/shaders/dither.hlsli`). Long dark ramps no longer show contour lines, and an exact
  8-bit level at gamma 1 is unchanged. This replaces the dithered background scene of #2005 (2026-12-25), which stays for a
  device that cannot draw into the format: its scene is `RGBA8` as before. Steps in the source textures stay, as in retail.
- **UNORM, not the `RGBA16F` that #1955 names:** the original's 8-bit target clamps to 0..1 after every blend and every
  MSAA resolve. Clamping in the shaders does not restore that for a float target: additive stacks add up past 1 inside a
  pass, and later alpha blends and resolves average the excess in. On the busy space battles that made pixels up to 75 of
  255 brighter than the 8-bit scene; UNORM stayed within 5, which is the 8-bit scene's own accumulated rounding. Single
  pixels move further where a later pass amplifies that rounding, with either format: under heat haze (up to 23) and at
  thin edges with SMAA, TAA, FSR or XeSS. To reverse the choice, change `pick_scene_color_format`; tone mapping or HDR
  output would need float.
- **10-bit output, on a monitor that takes it** (decided during the same run, pending Gabriel's review): the swapchain
  is `A2B10G10R10_UNORM_PACK32` with `SRGB_NONLINEAR` when the surface offers it and Windows does not drive the window's
  monitor at fewer than 10 bits per channel; else 8 bits as before. A surface offers 10 bits on an 8-bit monitor too, where
  the last two bits, and with them the 10-bit noise, would be cut off and the contour lines would return. A window moved to
  another monitor keeps its format until its swapchain is next replaced (a resize, a display setting). Screenshots stay
  8 bits. No setting: the picture is the same apart from the finer steps.
- **Galactic map Hor+** (2026-11-13): the original's galactic horizontal FOV, atan(0.5), is taken as the 4:3 value;
  wider windows keep 4:3's vertical FOV with no aspect cap. The tactical camera keeps the original's Hor+ rule capped at
  16:9.
- **Removed options** (2026-11-13): Auto Detect (thresholds were a guess) and Hardware Mouse (the game always draws its
  own cursor). Old `hardware_mouse=` lines are ignored.
- **Aspect as base FoC, Widescreen ticked by default** (Gabriel, 2026-12-08: "match base foc with the widescreen box
  checked"; replaces the 2026-11-13 removal of Widescreen): the Display dialog's Widescreen box is on by default and the
  game renders at the window's own shape. Unticked, it renders a 4:3 frame at the window's height and stretches it across
  the whole window, as retail does (no bars, `docs/evidence/ui-retail-2026-12-03/retail-1095-4x3-*`). Profile key
  `widescreen` (default 1). Scripted, smoke and benchmark runs render at the window's shape.
- **Dialogs stretch as retail's** (Gabriel, 2026-12-08; reverses "Dialogs keep their shape", 2026-12-03): on a canvas
  wider than 4:3 every GUI dialog's x and widths are stretched by (canvas aspect) / (4:3), with or without Widescreen,
  as retail draws its 1024 x 768 dialog space across the screen (`retail-1034-video-dialog`: a 16:9 Video box about
  1.33 x its resource width). Glyphs are not stretched (`GuiDialog::stretch_x`).

## FSR upscaling

Gabriel, 2026-11-13 ("Approve FidelityFX SDK"), lifting the tier-3 pause for this one feature.

AMD FidelityFX / FSR SDK 2.4.0 is an approved dependency. Only the Vulkan upscaler is used: the C API headers and the two
AMD-signed DLLs `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll` from the v2.4.0 release commit
(`7539ae8b`), pinned by SHA-256 in `toolchain\11_fidelityfx.cmd` (MIT). The DLLs are loaded at run time and copied
beside the exes (`alamo_render_copy_ffx`); without the headers the renderer builds without FSR. A missing DLL, a device
or driver without FSR, or a failed context creation turns FSR off, and the frame is drawn at full resolution with TAA.
The runtime picks FSR 4.1 (ML) where the GPU supports it and FSR 3.1 otherwise. FSR replaces the TAA resolve for its
frames and reuses TAA's jitter and motion bookkeeping. Presentation only, never read by the sim.

## XeSS upscaling

Gabriel, 2026-11-13 ("Approve, start XeSS"), lifting the tier-3 pause for this one feature, as for FSR.

Intel XeSS SDK 3.0.2 is an approved dependency. Only XeSS Super Resolution on Vulkan is used (no frame generation, no
XeLL): the headers `xess.h` / `xess_vk.h` and the Intel-signed `libxess.dll` from the v3.0.2 release commit
(`8fe81bdb`), pinned by SHA-256 in `toolchain\13_xess.cmd`. Binary-only under the Intel Simplified Software License:
the unmodified DLL may be redistributed with its notice (copied beside the exes as `intel_xess_license.txt`); no reverse
engineering or modification. Loaded at run time; any failure turns XeSS off and the frame falls back to TAA.
`rhi::ContextDesc::upscaler_features` also enables `VK_EXT_mutable_descriptor_type` for it. XeSS is one choice in the
Upscaler list; its five quality levels show as Native AA (1x), Quality (1.7x), Balanced (2x), Performance (2.3x) and
Ultra Perf. (3x); the render size is the
runtime's `xessGetOptimalInputResolution`. `[port]` choices: the same inputs and jitter sequence as FSR, and the
display-referred colour passed as LDR input (exposure 1), since the frame graph has no HDR scene colour.

## Mod support

Gabriel, 2026-11-25.

Work whose only users are mods is wanted: data formats and tags that no vanilla map or file uses but mods do (for
example the old map environment format 0x100/0 and /1, #329 / #577), the mod corpus and differential checks (#78, #79),
and the mod tooling (mod golden fingerprints, #349). The rules in `docs/MODS.md` still bind it. There is no mod-specific
code in `engine/`, fixes are general mechanisms, and base FoC does not move: base-FoC goldens stay byte-identical.
Why: mod compatibility is a stated goal (`docs/MODS.md`), and a format only mods use can never come up as tier-1 or
tier-2 parity work.

**Precompiled Lua is trusted mod content.** Recommended option of #2079 (2026-12-24), pending Gabriel's review.

A mod's `.lc` chunk loads and runs like its `.lua` scripts, with no refusal and no prompt. The only check on it is Lua
5.0's `luaG_checkcode`, which is not a full verifier: bytecode crafted to pass it can read or write the game's memory. A
mod's scripts are therefore trusted like native code, and players should install only mods they trust. Refusing `.lc` files
would not change that, because a text script can build the same bytes and pass them to `loadstring`, which retail's base
library offers and mods may use.

Why: retail's `require` looks for `NAME.lc` after `NAME.lua`, so a mod may ship only the compiled form. None on the
development machine does: on 2026-12-24 the 17 installed Workshop items (16 with Lua) and both retail data folders held no
precompiled chunk, loose or in a MEG.

## Side goals deferral lifted

Gabriel, 2026-12-17. Replaces "Side goals deferred" (2026-11-06).

The side goals are no longer deferred: first-launch shader precompile, loading and build speed (per-map preload, LTO /
PGO, a performance regression gate), CPU efficiency (job system rework, scratch arenas, parallel AI scoring), GPU
efficiency (half-resolution particles, cheaper water) and graphics fidelity are ordinary work and need no decision
here to start. Why: the deferral rested on the performance goals being met with wide margins, which the 2026-12-08
tick goal in "Performance goal" superseded, and its CPU-efficiency and loading items had been landing since (#1828,
#1830, #1831).

## Galactic ability rows

Lane-3 run, 2026-11-25, #455 (docs/re/GALACTIC_ABILITY_ROWS.md); ratified by Gabriel, 2026-12-01.
Retail's row placement is not read. Its valid-move test `0x3f0010` is the route search that `fleet_drag_route` ports
(#2219). While an own map fleet is dragged:
- each planet's one `g_special_ability` row sits at the planet centre plus the component's Offset;
- another planet shows its row when `fleet_drag_route` reaches it;
- the fleet's own planet shows its row when the fleet is not moving, and never shows the raid row there (a raid is a
  move).

## Front-end and skirmish choices

- **New Campaign by data** (lane-3 run, 2026-11-25, #452; ratified by Gabriel, 2026-12-01): New Campaign opens FoC's
  `IDD_MAIN_CAMPAIGN_DIALOG`, with the first-click tutorial question, only when the data has both that dialog and the
  campaign its Start plays (`Full_Story_Campaign_Underworld`). Other data keeps the story-set list
  `IDD_CAMPAIGN_SELECTION_DIALOG`, with no question. This covers EaW, whose GUIDialogs.rc also has an
  `IDD_MAIN_CAMPAIGN_DIALOG`, and mods. EaW's own New Campaign handler is not reverse-engineered, and the list starts
  every story campaign the data has. Esc on the question closes it, and the tutorial list it opens goes back to the
  main menu as it does from there; retail's answers for both are not traced.
- **EaW main-menu attract demo** (Gabriel, 2026-10-28): the port does not replay `.rec` recordings. For EaW's
  `Front_end_demo_attract.rec` it reads only the map path from the header and runs the same live AI-vs-AI battle as the
  FoC attract path. Replay would need tick-exact parity with the EaW exe and an undecoded command format.
- **No startup splash screen** (Gabriel, 2026-12-01, #80): the port opens on the main menu and does not play
  `Splash_E3_Music_Event`. `GameAudio::splash_screen`, which nothing called, is removed. `AudioSystem` keeps retail's
  music mode 11 and its rule (unforced mode music does not replace it), which a test still covers. Whether retail plays
  that event at startup is not traced. The per-language splash rows are already out of scope (`docs/xml-scope.md`).
- **Pre-battle skirmish buy screen kept** (Gabriel, 2026-11-04): the port keeps its buy-units screen between skirmish
  staging and Start Game, although retail single-player skirmish has none (its buy dialog opens only inside a battle).
  Its list follows retail's filter. Revisit if the in-battle buy dialog is built. Vanilla only (Gabriel, 2026-12-08): with
  a mod loaded the screen is skipped and the slots start with the mod's default forces, as in retail (Thrawn's Revenge
  playtest finding 5).
- **Screenshot files** (lane-3 run, 2026-11-24, #466; ratified by Gabriel, 2026-12-01): the screenshot key keeps
  retail's name `EAW_<YYYYMMDD>_<HHMMSScc>` and `ScreenShots` folder, but writes a PNG (the port's capture path
  already encodes PNG; retail writes TGA) into a folder beside the saves, not under the game's working folder (the
  port's executable folder can be read-only).
- **Credits logos** (lane-3 run, 2026-11-24, #458; ratified by Gabriel, 2026-12-01): retail loads the three logo
  textures when the roll starts; the port loads them through the GUI image pages over the next frames, so a logo is
  drawn and counted by the end test from the frame its texture first resolves (long before it reaches the screen), and
  keeps that size afterwards.

## Mod picker load report stays in-process

Gabriel, 2026-11-23 standing rule for the three-lane issue run (take the recommended option and record why), applied
2026-11-24; #136.

The mod picker's load report (`App::check_mod`, `app_mods.cpp`) keeps running `game::check_picked_mod` on a worker thread
inside `alamo_game`. It is not moved to an `alamo_mod_check --json` child process.

Why:

- **Memory:** a child process does not lower what the machine uses. The checker's second copy of the mod's data exists
  either way; only the process that holds it changes, and a child adds its own start-up baseline. The issue measured
  Thrawn's Revenge at 576 MB peak working set (modc t38 b). A standalone `alamo_mod_check --no-dxc` run, without the
  runtime DXC compile as in the picker, measured on 2026-11-24 gives 447 MB for the base game (1 s) and 888 MB for
  Thrawn's Revenge (281 s). That figure is the whole checker process, start-up included. The game's own peak is not
  the limit: x64 has no address-space pressure, and the copy is freed when the report ends.
- **Cost:** a child process needs a JSON reader for the whole `ModCheckReport`, kept in step with the writer.
  `alamo_mod_check` now ships next to `alamo_game` ("Command Center ships"), but the game would still have to find it
  at run time and would need process-spawn and timeout plumbing.
- **Responsiveness:** the menu already stays responsive, because the check runs on a worker thread.

Revisit if a checker crash ever takes the game down (a child process would isolate it), or if the picker must cancel a
long check. Today a running check is not cancelled; the newest request waits for it to finish.

## Headless and AI defaults

- **Game-object Lua scripts run in base FoC** (Gabriel, 2026-11-13, replacing the 2026-11-04 mod-only rule): a retail
  probe showed vanilla objects run their `Lua_Script`, so every `GameSession` runs them and `alamo_headless` runs them by
  default; `--no-object-scripts` turns them off.
- **Headless GameScoring stays opt-in** (Gabriel, 2026-11-04): `alamo_headless` runs the GameScoring script only with
  `--scoring`; `alamo_game` always runs it, as the game does. Without it the headless CRC goldens stay fixed.
  Exception (Gabriel, 2026-12-01): a `--skirmish-ai` run loads the GameScoring script when the data names one and
  object scripts are on, so `--no-object-scripts` turns both off.
- **Galactic AI stagger stays off** (Gabriel, 2026-11-12): every player's galactic AI clocks run on the same frames, as
  retail (`GalacticAiConfig::stagger = false`). A per-player phase moved random-driven outcomes out of retail's range.
  `alamo_headless --ai-stagger` keeps it as a benchmark knob.
- **Tactical / skirmish AI matches galactic** (Gabriel, 2026-11-12): the tactical and skirmish AI drop the per-player
  phase by default too (`TacticalAiConfig::stagger`, `TacticalAiSetup::stagger` false) and use retail's cadence with the
  galactic player count. The scheduling rules are in `docs/SIMULATION.md` "AI scheduling".

## Performance goal

Gabriel, 2026-10-30; later amended by the AI stagger rows above. Gabriel, 2026-12-08: the tick goal is every tick below
16.7 ms, keeping 30 ticks/s: a tick is run between two frames on the main thread, so one longer than a 60 fps frame
stutters even though the sim keeps time. The 33.3 ms limit stays the hard limit while that goal is worked towards.

Use the cores better and keep large game or AI updates off single ticks (budget: tick p99 below 16.7 ms and no tick above 33.3 ms, `docs/SIMULATION.md`): measure
first, then move long AI and pathing work to background jobs applied a fixed number of ticks later, parallelise serial
per-object passes, budget Lua GC. Results must stay identical for any worker count (`docs/SIMULATION.md`). The parallel
sim redesign (`docs/SIMULATION.md` "Parallel simulation design"; steps P0-P7 of `legacy docs/SIM_PARALLEL_DESIGN.md`)
lands every step that moves AI decisions or random draws behind a config flag defaulting to the old path; the default is
switched in its own commit only after the parity harness shows the new path inside the old path's distribution.

## Five performance systems wait for a scene that needs them

Outcome of #1999 (2026-12-25), pending Gabriel's review.

Measured on a 200 v 200 Thrawn's Revenge fleet battle and two land battles with forces x4 (Ryzen 7 7800X3D, RX 9070 XT;
tables on #1999). Only data-oriented storage for the hot passes of the tick gets a ticket (#2119, done; see "What a layout
change is worth in the package"). Not built for now:

- **Dynamic resolution**: the GPU frame is 5.5 ms median and 8.4 ms p95 at 3840x2130 in the heaviest scene.
- **GPU-driven rendering**: cull, sort, fill and recording take 2.4 ms in the fleet battle and 1.2 ms or less on land.
- **Shadow caching**: shadows are stencil volumes counted into the current view, so there is no map to keep. They are still
  the largest GPU pass on a mod land map (1.6 of 3.9 ms).
- **A Lua garbage collection budget**: collection is already spread over ticks; the worst tick spends 1.2 ms on it in a
  battle and 3.4 ms in the galaxy.
- **Texture streaming**: the mod uses at most 3.1 GB of video memory and loads a saved battle in under 4 s.

Revisit when a slower GPU or a smaller cache is measured: this machine is fast, and no other was.

## The AI lane stays off by default

Recommended option of #100 and #638, taken in an unattended run (2026-12-07).

The tactical AI lane (`--ai-lane`; AI decisions at tick N + k_ai, think() on its own thread) stays behind its flag, off
by default in `alamo_game` and `alamo_headless`. The lane itself is done: inline and threaded lanes give identical CRC
logs with no live reads (#636), and its outcome A/B passes (96 seeds of `geonosis_skirmish`, #637).

Why: #100's own bar for the switch is a `land_battle` tick median at least 20 % below lane off, and the threaded lane
is 11 % below (1.792 against 2.016 ms, #637). What is left on the sim thread is the capture (`tac.ai.capture`, about
0.44 ms a tick). The switch also moves every battle's AI timing by k_ai ticks away from retail's, against tier-1 and
tier-2 parity. Speed alone, at 11 %, does not pay for that.

Revisit if the capture cost comes down far enough to meet the 20 % bar (the candidates are on #100: the production
facts, the per-tick snapshot store copy), or if a tick budget (`docs/SIMULATION.md`) is missed with the lane off.

## Build speed

Gabriel, 2026-11-13 and 2026-11-19.

The shared PCH (`engine/pch`) holds std headers only and defaults ON only when no compiler cache is active (sccache
cannot cache `/Fp` compiles). Hosted CI builds through sccache with the PCH off (2026-11-21), except a pull request with no compiler cache to
restore, which builds with the PCH and without sccache: a cold sccache build took ~37 min, the PCH build ~22 min
(2026-11-21). Rejected as no gain: lld-link, removing `-U ALAMO_ENGINE_MODULES`.

Amended 2026-12-30 (Gabriel): Hosted CI switches from `sccache` to pinned `ccache` 4.14.4 direct+depend mode (with
`-Xclang -ffp-contract=off` for identical LLVM IR) with `ALAMO_PCH=ON`, avoiding per-hit preprocessing and
server-lifecycle fragility while sharing `alamo_pch` at `/O2` for engine libraries and `alamo_pch_test` at `/Od`
(`ALAMO_FAST_TEST_COMPILE`) for test-only executables (`*_tests`, `*_selftest`), keeping the 12 compute-heavy test
targets at `/O2` and package/profile/analyze builds unchanged; pure Python source-tree lints
(`tests/source_lints.txt`) run on a parallel Ubuntu `lints` job; split-runner sharding uses static reverse `#include`
closure across 2–8 runners (1 primary + 1–7 helpers; 6 shards on global rebuilds) with automatic `build.ninja`
binary-dep exclusion, helper restore of `main`'s compact `ccache` cache (~4 s) to share identical `.pch` hashes, a
180 s bounded wait, `--skip-configure` reuse in `dev.cmd check`, and a fast Defender registry check.

Amended 2026-12-12 for free hosted CI improvements. Allow targeted include changes beyond the bo3 split
when Ninja dependency counts show fewer objects depend on a frequently edited header. Keep the interface,
simulation behaviour and full synthetic coverage unchanged. Broader header refactoring stays out of scope.

Amended again on 2026-12-12 (Gabriel, #1680): narrowing who includes the `TacticalBattle` header and the game host
header (`game_app.hpp`) is in scope, by moving value types to their own headers, forward declarations, and the battle
read view (#1684, #1691, #1697). Each pull request records the Ninja dependency count before and after. Other header
refactoring stays out of scope.

Reopened 2026-12-28 (Gabriel, #2331): story, animation, Lua and AI are plain dependencies of the simulation. A module
list that selects everything `alamo_sim` is built from gets `anim`, `lua` and `ai` as well, and `engine/apps` has no
branch for a build without them. The 2026-11 rejection was about configure time and still stands. The cost that decided
this is reading and changing the simulation's busiest files, whose fallback paths no preset builds and no test covers.
`ALAMO_ENGINE_MODULES` stays for builds that do not select the simulation, and so do the toolchain switches (audio,
FFmpeg, upscalers).

## One development entry point

Gabriel, 2026-11-21.

`dev.cmd` at the repository root is the only development command, for people, agents and CI alike. It stays a thin
shim: it checks that `toolchain\venv\Scripts\python.exe` exists (printing the remediation if not) and passes every
argument unchanged to `tools/dev.py`. The logic (doctor, check presets, suite, package, reports) lives in Python, not
in batch, and there is no `dev.ps1`. This replaces the PowerShell entry point proposed in
`docs/GROUND_UP_WORKFLOW_DESIGN.md`.

Why: the rest of the automation (`tools/test_suite.py`, the lints, the gate checks) is already Python, so the entry
point can share its code and test itself with `unittest`. Every caller (cmd, PowerShell, Git Bash, GitHub Actions,
Claude Code, Codex) runs the same command with exact argument lists and no execution-policy setup. Batch keeps only
what it does best: running on a bare machine and reporting a missing Python.

## Retail and GPU evidence is a recorded local run

Gabriel, 2026-11-21.

The GitHub repository is public. Hosted CI runs the synthetic suite only, and no self-hosted runner executes
pull-request code. Game data, retail captures and private mods never reach hosted CI. A change that needs the retail,
vulkan or traces suite (the evidence table of `docs/GROUND_UP_WORKFLOW_DESIGN.md`) is checked on the maintainer's
Windows machine with `dev.cmd suite <name>` at the pull request's head commit. The pull request records that commit,
the suite, and the counts and skip reasons from `build\test-results\report-<suite>.md`.

Why: a self-hosted runner on a public repository would run untrusted pull-request code on the machine that holds the
game install, and the retail data may not be copied to hosted runners.

## Separate capture runs

Gabriel, 2026-12-12.

Record retail and the port one game at a time. Finish one run before starting the next.
Use the same mod version, settings, resolution and starting state. Match the captures by
game event or elapsed time in the sequence. Keep the original files and timestamps separate.
Launch the port without a visible terminal window and retain its diagnostics in a log.

Running the games separately avoids competition for frame time and changes in window focus.
See `docs/MODS.md` under "Comparing retail and the port".

## Codex skills are generated, not acceptance-tested

Gabriel, 2026-11-21.

`tools/skills.py` keeps generating `.agents/skills/` for Codex from the same source as `.claude/skills/`, and
`alamo_skills_check` keeps checking both trees. The workflow is acceptance-tested in Claude Code only: no sample issue
is run in Codex, and no cross-client resume (one client plans, the other implements) is required. When Codex comes into
use, run one user-invoked and one model-invoked skill in it first and check for name clashes. Codex is in occasional
use since 2026-11-30 (Gabriel, 2026-12-01); those two checks are still to be run and their result recorded here.

Why: the cross-client proofs cost more than they buy for one maintainer working in Claude Code.

## Decisions live in DECISIONS.md

Gabriel, 2026-11-21.

The architecture decision records (ADRs) of `docs/GROUND_UP_WORKFLOW_DESIGN.md` are sections of this file, written as
its introduction says; there is no `docs/adr/` folder. Simulation and mod rules stay in `docs/SIMULATION.md` and
`docs/MODS.md`. Terms go in `GLOSSARY.md`, created when the first term is settled.

Why: code already cites these headings and `tools/lint/check_doc_refs.py` checks them, so one file keeps every
decision findable by its heading.

## Simulation changes are declared

Gabriel, 2026-11-21 (#10).

A pull request that changes a path listed in `tests/simulation_paths.txt` has a `Behaviour:` line in its description,
`none` or the scenarios and systems whose behaviour changes, and `landing` fails one without it
(`docs/SIMULATION.md` "Declared behaviour changes"). This replaces the `Behaviour:` trailers on the head commit that
`docs/GROUND_UP_WORKFLOW_DESIGN.md` first proposed. The list is the definition of simulation code; a pull request that
moves code into or out of the simulation updates it.

Why: pull requests land squashed, and the squashed commit takes the pull request's title and description, not the head
commit's trailers. The description is where the declaration survives and where a reviewer reads it. A checked-in path
list can be checked against the diff; the issue's Risk field cannot.

## Pull requests land squashed without an up-to-date rule

Gabriel, 2026-11-21.

The `main` ruleset requires `landing` to pass but not that the branch be up to date with `main`. Pull requests land
by squash only, with linear history, and the branch is deleted after the merge. A break between two changes that
landed close together shows up in the `landing` run on the push to `main` and is fixed by a follow-up pull request.

Why: with the up-to-date rule, every landing forced a merge of `main` into each other open pull request and another
full `landing` run. The pull request run already tests the merge with `main` as it was then, so for one maintainer
the extra merges cost more than the rare break they catch. A merge queue would cover both, but GitHub offers it only
to repositories owned by an organization.

## A tree is checked once

Gabriel, 2026-12-24.

A push to `main` skips the engine job when a pull request run of `landing` from this repository already passed on
exactly the same git tree. A short `seed` job adds that run's compiler objects to `main`'s cache instead. The launcher
job still runs. A different tree, a failed lookup or a failed `seed` runs the engine job in full, and so does a manual
run. This replaces the rule that every push to `main` runs the engine job.

Why: pull requests land one at a time and up to date, so `main` rebuilt what had just passed. On 2026-12-24 all five
merges had the pull request's tree, and `main`'s runs took 54 of the 123 minutes. The seed trusts objects compiled by a
same-repository branch, whose authors can already land code here. Forks are excluded.

Extended the same day (Gabriel): a push that adds only prose or skills to a commit of `main` whose own `landing` passed
also skips the engine job, as such a pull request already does. If that earlier run is unfinished or failed, the push
gets the full run.

Amended 2026-12-30 (Gabriel, #2435, Option 7B): a push to `main` also skips the `launcher` job when no `launcher/` or
`toolchain/` path changed since `github.event.before` and `before`'s `landing` passed on `main`. On a seeded `main`
push, `seed` checks and ensures `main`'s slim engine toolchain cache (and, when `launcher` is skipped, the full engine
toolchain cache) exists for subsequent pull requests. Any push that touches `launcher/` or `toolchain/`, lacks a passing
`landing` on `before`, fails the lookup, or runs via `workflow_dispatch` still runs `launcher` in full. Why: unchanged
`main` pushes were spinning up a Windows runner and rebuilding the launcher crate on every non-launcher merge despite
nothing under `launcher/` or `toolchain/` changing.

## A branch is updated only when its files overlap

Gabriel, 2026-12-30.

A finished pull request is pushed at once and lands without taking in `main` first. `dev.cmd land` stops it for an
update only when `main` changed a code file the pull request also changes after its `landing` run started. Lists such as
`CMakeLists.txt` and `tests/required_synthetic.txt` count only when they conflict: many pull requests add a line. So does
prose. Merges still happen one at a time, but the next one does not wait for `main`'s run; it stops only while `main`'s
last finished run did not pass. Dependent tickets share a pull request instead of stacking. This replaces the instruction of
2026-12-24 to bring in `main` before every push. "A tree is checked once" still applies when `main` has not moved.

Why: the last 100 pull requests held 53 separate merges of `main`. 24 had no conflict, 14 conflicted only because a
stacked branch had been squashed below them, 5 only in shared lists or prose (4 in `tools/lint/maintainability.txt`),
and 10 in code. The cost is that two changes in different files can each pass and break `main` together. None of the 15
merges since 2026-12-18 that landed after `main` had moved did so. `main`'s full run catches such a break.

Budgets in `tools/lint/maintainability.txt` are lowered in a pull request of their own for the same reason: 22 of the 26
commits among the last 160 that changed the file only lowered one.

GitHub's merge queue would test each combination before it lands. It needs a repository owned by an organization, which
can be a free one now that this repository is public. Reconsider it if `main` starts breaking: the move changes the
roadmap page's address and needs a `merge_group` run, and a queue does not resolve conflicts either.

## Big-file splits are by position, with named-namespace helpers

Gabriel, 2026-11-13 (roadmap bo3).

A very large `.cpp` is split into `<stem>.cpp` plus `<stem>_partN.cpp` and a shared header, in the same CMake target.
The file's anonymous namespace becomes the named namespace `bo3split` in that header (helpers `inline`), so every part
shares one definition. Test executables keep one `main`, their test names and `add_test` entries; the parts move only
`Class::member` and external function definitions. Behaviour, goldens and CRCs do not change.

Feature files added later beside a class split this way (`tactical_battle_chase.cpp`, `tactical_battle_retreat.cpp`,
`tactical_battle_spin.cpp`) use the same header, and some of its helpers are declared there and defined in one file.
That does not make topic a way to split an existing file (Gabriel, 2026-12-01; #794).

Amended 2026-12-12 (Gabriel, #1680): an existing file may be split by topic under the maintainability roadmap, and
the by-position parts are replaced by topic files as their topics move (#1690, #1698 to #1703). A topic split moves
definitions only: no function body changes in the moving commits, and behaviour, goldens and CRCs do not change. For
a class's state, the topic's members move with its code into a value the class owns ("Maintainability
roadmap"). Why the change: the parts kept every file under a size limit but left one member set
behind them, so a change to one topic still read and rebuilt all of them. The rule for other tickets remained a split by
position until #1705.

Amended 2026-12-14 (#1705, final step of #1680). The size check in `landing` now rejects numbered `_partN`
sources. Split by topic using the same rules for helpers and definition moves above. See
[Size and coupling budgets](DEVELOPMENT.md#size-and-coupling-budgets) for the fixed limits.

## alamo_game runs at above-normal process priority

Gabriel, 2026-11-14 (asked for better frame times at high worker counts).

`[port]` `alamo_game` sets `ABOVE_NORMAL_PRIORITY_CLASS` at start (`set_process_priority`,
`engine/apps/game/app/game_display.cpp`). `--priority normal` keeps it normal; `--smoke` runs stay normal unless
`--priority above` is given. Why: on a loaded CPU every fork-join of the sim and renderer waits for the worker the OS
scheduled last; above-normal priority halved the loaded frame p99. Scheduling only: nothing reads it, results and CRCs
do not change. `alamo_headless` and the test executables stay at normal priority.

## fxc is never packaged

Gabriel, 2026-11-29. Replaces "fxc ships in test builds" (Gabriel, 2026-11-16), which let private test builds carry fxc.

`fxc.exe` and `d3dcompiler_47.dll` (Windows SDK) are never in a package: `dev.cmd package` refuses them (`tools/dev.py`
`NEVER_PACKAGED`, docs/DEVELOPMENT.md "Internal packages"). `alamo_game` and `alamo_mod_check` run the `.fx` prebuild by
themselves when a mod is mounted and fxc is found (`$ALAMO_FXC`, a copy someone puts in `fxc\` beside the exe, or the
toolchain's); without it the fallback still works and the report says the source is not compiled. Why: no Microsoft SDK
redistributable in anything handed to a tester, and one rule instead of two that disagreed.

## Command Center ships

Gabriel, 2026-11-30. Replaces the part of #27 decision 3 that kept Command Center out of packages because it needs the
Rust toolchain.

`dev.cmd package` builds Command Center (`cargo build --release --locked`) and ships `command-center.exe` with
`alamo_mod_check.exe` beside the game, so a test build has the mod launcher: profiles, mod stacks, Workshop items,
conflicts and saves. Packaging needs the pinned Rust toolchain (`toolchain\12_rust.cmd`); the release workflow installs
it. `licenses\command-center-third-party.txt` is generated at package time from `cargo metadata` and the crates' own
licence files (`tools/dev.py` `command_center_notice`); a crate that publishes no licence file is listed with its
declared licence and repository. `Play.exe` stays the plain double-click entry. Why: Gabriel asked for a way to launch
mods from a test build, and Command Center already does it with the port's own mod check.

## Release symbols

Gabriel, 2026-11-15.

Crash minidumps need the PDB of the exact build that crashed. `ALAMO_RELEASE_PDB` (`/Z7` plus
`/DEBUG /OPT:REF /OPT:ICF`) stays off by default in every build tree; test builds turn it on and keep the symbols on the
developer machine, not in the player's package. The release workflow's draft GitHub release may carry the build's PDBs
as a separate `-pdb` zip beside the package, so crash dumps from that test build can be read; they never go inside the
package or onto a published release (Gabriel, 2026-11-22).

## The roadmap is the issue tracker

Gabriel, 2026-11-22 ("Import everything"; GitHub Pages for the roadmap page).

All open work of the old roadmap store became GitHub issues (#44-#163), and the store is no longer updated. The roadmap
page (docs/DEVELOPMENT.md "Roadmap") draws the flowchart from `docs/roadmap/flow.json` and reads the issues live, joining them to
boxes through `roadmap:<box>` labels; it is published with GitHub Pages.

Amended 2026-12-05 (Gabriel: the roadmap should update itself when work completes, without a landing for each change):
the chart moved from `docs/roadmap/flow.json` into the open issue labelled `roadmap-chart`, which the page reads with
the other issues, and the README keeps no copy of the progress. A box is done when its issues are closed; a chart change
is an issue edit (`tools/roadmap_flow.py pull` / `push`). Only a change to the page itself needs a pull request.

Amended 2026-12-30 (Gabriel: issues are sorted into boxes automatically, without being asked): whoever files an issue
labels its box, and `.github/workflows/sort-issues.yml` gives every open issue without one the box of the earlier issues
most like it, or a new box when none is, marked `box-auto` until triage confirms it (`tools/roadmap_flow.py sort`).

## Each new game draws its own seed

Gabriel, 2026-11-22 (#192, relayed by the #58 planning session).

Without `--seed`, alamo_game seeds each new front-end campaign or skirmish from the wall clock and logs the seed
(`session: seed N (replay with --seed N)`), as retail seeds the synced RNG per session. `--seed N` gives every new game N.
`--smoke` and benchmark runs keep their fixed seed, and so does the attract demo (the run's seed plus its start count). A
story LOAD_CAMPAIGN reuses the running game's seed, and a loaded save keeps the seed it was saved with. The clock is read
once by the host before the session starts, so this is an input to the session, not a wall-clock value the sim sees
(`docs/SIMULATION.md` "Scheduling by tick number"). Why: identical choices should not replay identical AI, combat and
auto-resolve outcomes, while tests and replays stay deterministic.

## AI and player orders stay separate

Gabriel, 2026-11-24 (#407, split from #147).

The tactical AI keeps its own order semantics in `TacticalBattle::ai_order`. AI moves, attacks and Lua MoveTo /
AttackMove / Guard are not merged into the player order path (`order_move` / `order_attack` / `order_move_to_object`).
Both already enter through `TacticalBattle::apply_order` (#147).

Why: the rules `ai_order` keeps are RE-cited as AI-specific (Move_Internal flags 0 gives a kind-1 snapshot; one land
attack order per target group; the task force as one group order; Attack_Move on a non-hostile object; the task-force
Order_Attack refusal drop), and there is no [M] or better evidence that retail's AI orders behave like player command
events. Merging would replace cited AI behaviour with the player path's. Revisit only with such evidence.

## Objects have a gameplay id and an internal handle

Gabriel, 2026-12-01, recording what the code has done since before the 2026-11-21 migration.

`ObjectId` is the original's gameplay-visible id: Lua, saves and ordering use it. The primary stores of all modes share
one counter per game, a secondary store has its own, ids are never reused and `0x3FFFFF` is never handed out.
`ObjectHandle` (generation and slot) is the port's internal reference and detects a reference to a reused slot.
`destroy()` marks an object dead at once and unlinks it in the flush at the end of the update
(`engine/objects/include/alamo/objects/object_store.hpp`). A refactor of saves, Lua or the object store keeps all
three.

Why: scripts and saves need retail's creation-order ids, while the engine needs references that fail safely after a
removal.

## Testable seams in apps/sim

Gabriel, 2026-11-28 (#794, recorded by #809).

Tier-3 work that gives `apps/sim` testable seams: a battle read view for
presentation, one wiring of the script hooks, one session assembly, one unit-removal function, building a battle in a
test without the whole session, and hangar glue behind its own interface. It covers the tier-3 tickets of phases 2 to 4
of the architecture roadmap (#794): #810, #811, #812, #815, #817, #818, #820, #821, #822, #823; and #825, #826, #827 once
each has the decision #794 asks for. Two conditions bind every pull request under it:

- **`Behaviour: none` only.** The pull request declares `Behaviour: none` and keeps every CRC log byte-identical. A
  change that needs any other `Behaviour:` line is not covered.
- **The behaviour check must pass** (#795, landed 2026-11-29: the synthetic scenarios' checkpoint CRC logs compared
  with the stored references in `landing`), so `Behaviour: none` is verified for those scenarios, not just declared.

Extended on 2026-11-30, on the same two conditions, to #882 and to the same kind of seam outside `apps/sim`: #828
(`engine/ai`), #829 and #888 (`engine/galactic`) (Gabriel, 2026-12-01). Every ticket named here is closed. #827 was
answered during the A4 run (keep `BattleHooks`), ratified by Gabriel, 2026-12-01. #830 and #831 of the same batch were
renderer and launcher work with no tier and are not part of this exception.

Extended on 2026-12-11 to #1515, on the same two conditions (Gabriel, 2026-12-11): the battle settings travel as values
(`BattleConfig::settings`, a `BattleSettings`; the AI lane and amortization on `TacticalAiSetup`) instead of the
process-wide `TacticalBattle::ServiceRunDefaults` and `ai_lane_defaults()`. Saves are unchanged: a load gets the same
settings from its host again.

Extended on 2026-12-12 to #1581, the shared campaign battle start and result write-back. Both conditions above apply.

Extended on 2026-12-12 to #1579, the battle read view's presentation values. Both conditions above apply.

Why: the hot spots the 2026-11-28 audit found (`App`, `sim::TacticalBattle`, the hand-kept save / hash / hook lists) are
where tier-1 fixes keep landing, and today much of that code is reachable only through the game executable or a full
session. Seams that change no behaviour make the tier-1 and tier-2 work cheaper to verify; the behaviour check makes
"no behaviour" a checked fact rather than a claim.

## Maintainability roadmap

Gabriel, 2026-12-12 (#1680, recorded by #1681).

Tier-3 work that moves state to owners and files to topics: a size and
coupling ratchet in `landing`, component state inside `sim::TacticalBattle`, fewer includers of its header, topic files
for the largest sources, and shared test builders. It covers #1682 to #1691 and #1698 to #1705, and the open follow-ups
of the architecture roadmap on the simulation side: #1577, #1672, #1673, #1678. Three conditions bind every
simulation-side pull request under it:

- **`Behaviour: none` only**, with every CRC log byte-identical, as in "Testable seams in apps/sim".
- **The behaviour check must pass.**
- **A local `dev.cmd suite retail` run is recorded on the pull request**, because the behaviour check covers the
  synthetic scenarios only.

Component state keeps the save: a topic's members become one value the class owns, the class's single state walk and
hash functions keep naming the fields in the same order, and the save ledger tracks each field (#1683). No ticket here
changes a save version.

The game host tickets (#1671, #1674 to #1677, #1692 to #1697) move state out of `App` into the library the synthetic
tests link. The conditions above do not bind them.

The simulation-side tickets run in one lane: they pass through the same few files and pull requests land squashed.

Why: on 2026-12-12 `TacticalBattle` had 240 data members behind a 3,857-line header that 36 non-test files include,
`App` had 306, eight source files exceeded 3,000 lines, and nothing in `landing` stopped them growing at about 880
commits a month. The seams of #794 made the hot spots testable; they did not make them smaller. Target numbers are in
#1680.

## Save system hardening

Gabriel, 2026-11-30 (#909).

The tier-3 phases of the save system audit may proceed: Phase 1 (checks that name the chunk: a save, load and save
again before any tick compared chunk by chunk; a delayed comparison of a loaded run against one never saved; a ledger
lint that checks the fields of saved inner records, piloted on one record in #925; save fixtures the continue test
lacks) and Phase 2 (load order: one step after every chunk is read, a first pass that fails loudly, no story Lua run
during a load). Phase 3 (one shared write / read / hash codec) is not covered. Whether to split battle setup into a
load skeleton and a new-battle step was decided after Phase 1: no split ("A battle load keeps the rebuild").

- **A run with no save is unchanged.** A pull request under this exception keeps every CRC log of a run that never
  loads a save byte-identical; what it changes after a load it declares on its `Behaviour:` line. Two changes are
  outside this rule (Gabriel, 2026-12-01): #957 changes when `alamo_game` records a save's CRC ("A save records its
  CRC when it is written"), and a member added to the hash under the next bullet is its own declared change.
- **Unhashed saved members (#797) stay out of the per-tick CRC** until the Phase 1 comparisons find one that matters;
  then it is added as its own declared change, one at a time.

Why: save-continue failures keep coming back from three causes the audit named (a battle load that runs a new battle's
setup and overwrites it, derived state synced inside single chunk reads, field lists kept by hand), and save corruption
is fixed regardless of tier. The Phase 0 fixes treated the symptoms; these phases make the next one fail a test naming
the chunk.

## Save versions: only the current one until 1.0

Gabriel, 2026-11-30 (#909).

Until 1.0 every saved system reads only its current version and refuses older ones, as the tactical battle's State part,
movement and combat systems already do. Readers kept for older versions are removed, once the benchmark `.alsv` saves are checked to
load at the current versions (and re-saved if they do not). A version bump says in its pull request which saves stop
loading.

Why: each kept reader is a second load path that has to stay in step with the write and the hash, and before 1.0 no
player depends on an old save. 1.0 is where a compatibility promise starts.

## A save records its CRC when it is written

Gabriel, 2026-11-30 (#909).

A save captures the CRC record at the point the save is written, not when the save dialog opens
(`GameSession::check_save`). Opening the dialog changes nothing a replay of the commands would see.

Gabriel, 2026-12-01: a save is written when the save file has replaced its destination. The log then has one record
at the save tick, however many saves share the tick. Opening or cancelling the dialog, a refused save and a failed
write add none. When a run is replayed for comparison, the replay records the same off-cadence ticks the live log
still holds, so both logs have the same records; the command recording is unchanged and a save is not an input to
the replay. #957 implements this (`GameSession::save_written`, called by `save_game`).

Why: a replay has no dialog, so a record taken when the dialog opens is one a replay of the same commands can never
produce.

## A battle load keeps the rebuild

Gabriel, 2026-12-01 (#955, delegated: the recommended option).

A save taken during a battle keeps loading as it does now: `CampaignBattles::rebuild` runs the battle's full
`TacticalBattle::setup()` between the two load passes, and pass 2 replaces what it made. `setup()` is not split into a
load skeleton and a new-battle step.

- **The comparisons are the guard.** The re-save comparison (#943) and the delayed comparison (#944) keep running in
  `alamo_sim_save_continue` and in the headless `--save-check` (#963). A chunk they find differing is fixed in the
  system that leaks; it is listed as known only while its fix is open.
- **What setup makes, a load can unmake.** A change that lets setup-made state go away mid-battle also clears the
  rebuilt copy when the save has none. The known case is #917: removing a cash point when its structure dies.
- **No new effect outside the saved state.** A step added to `setup()` whose effect lands outside what pass 2 reads
  (Lua, a host callback, anything a later save does not hold) is skipped on a rebuild, as the tactical story scripts
  are since #954. The one such step left, the object-script attach of the objects setup spawns, is covered by the
  `space_object_script` fixture (#947).

Revisit when a comparison finds a leak that a fix in the leaking system cannot close.

Why: across the 14 save-continue fixtures and the 11 retail save-checks the comparisons found no differing chunk, and
any leak they are built for (saved state setup leaves, unsaved state that drives the simulation) fails a test that
names the chunk. A skeleton would move the map load's derived state (cash points, obstacle stamps, the map's
statistics and team swap, the type tables' order) from "made again by setup" to "saved or recomputed". That changes every battle
load and likely the battle save version, for roughly 600 to 1,000 lines in about 12 files, and each moved item is a new
place for the next escape.

## The benchmark screen runs each scene as a child process

Gabriel, 2026-12-03 (#160 preplanning decisions).

The main menu's Benchmark screen (`app_bench_menu.cpp`, `game/bench_menu.hpp`) runs a scene as a child
`alamo_game --game <root> --bench-scenario <scene> --bench-report <file>`, the base game without mod arguments. The menu
window hides and stops drawing until the child ends, then reads the report back. Escape in the child cancels the run:
result `cancelled`, exit 4. The scenes come from `<exe>/../bench_scenarios` (`--bench-scenes DIR` overrides); a missing,
incomplete or stale scene shows which one and the command that makes it. Reports go to
`%LOCALAPPDATA%\alamo\Benchmarks\<scene>-<time>.json`.

Why: the benchmark is a whole-process mode. Its preset sets the window size, present mode and audio backend before the
window exists, and the CRC cadence is set for the process; an in-process run would have to undo all of that. A child
writes no options file (`live_input()` is false in benchmark mode), so the player's settings and saves stay untouched.

## The empty-side auto-deploy is the stand-in's

Recommended option of #1170, taken in an unattended run (2026-12-04).

When a side has no unit on the map, the battle's stand-in deploy (`TacticalBattle::reinforce`) gives it its next reserve
at once, with no drop pick, landing transport, drop test or cap. That stays only for sides the stand-in drives. A human
player's reserves (`BattleConfig::skip_human_units`, the game's battles) never deploy on their own, even when the side is
empty: the player calls them in with Reinforce, or the side loses once its last unit dies.

Why: retail reserves are galactic objects and never count for victory 0xb (`BATTLE_TRANSITIONS` §3.1a item 1 [H]), and a
land attacker with an empty start list calls its orbiting transports in itself (§2.3 [H]). The port's deploy dropped a
unit where the player had not chosen and kept a wiped-out side alive through the victory countdown. Headless and
stand-in battles keep the deploy, so a stand-in battle with an empty start side still starts.

Revisit if the tactical AI's sides should lose it too: with the tactical AI on, an AI side still gets the deploy.

## Effects always draw their best technique

Recommended option of #1152, taken in an unattended run (2026-12-05).

Every `.fx` effect draws its highest-LOD technique (`DX9`, or no `LOD` annotation), whatever Shader Detail and Water
Detail are set to: `materials::pick_best_technique` is `[port]`. Retail's `EffectClass::SelectTechnique` (0x1aead0,
`docs/re/PLAYTEST3_UI_ANSWERS.md` §3 [H]) skips techniques whose `LOD` (FIXEDFUNCTION 0, DX8 1, DX8ATI 2, DX9 3) is
above Shader Detail or whose `WaterDetail` annotation is above Water Detail, so at lower settings it draws the DX8 or
fixed-function techniques. Shader Detail and Water Detail keep their other retail effects in the port: the water clamp
and the shadow and soft-shadow gates.

Why: the lower techniques are there for DX8-era and fixed-function hardware. Every GPU the port runs on runs the DX9
technique, and the lower techniques would go through translation and fixed-function paths that no test covers, for a
speed-up the port does not need. Switching would also mean reloading every material when the option changes.

Revisit if a low-end preset needs the cheaper techniques for speed.

## Classic Retail camera preset

Recommended option of #1185, taken in an unattended run (2026-12-07).

Camera and Controls lists a third tactical camera mode, **Classic Retail** (`tactical_camera_mode=classic`): Current
Controls without the port's additions. Yaw and pitch are clamped to the data (`Yaw_` / `Pitch_Min` / `Max`, free rotation
off, no roll), the scroll keys are the arrows while the player kept the port's W A S D, and the port's keyboard yaw /
pitch / roll / zoom keys do nothing. Wheel zoom, Insert overview levels, End, Home, edge scroll speed and the land pitch
spline are Current Controls' code, which already follows `docs/re` (`alamo_ui_tests`); a test checks that Classic Retail
gives exactly the same results for them.

Why: the proposal reserves the name for a preset verified against retail. The behaviours come from the decompile, but
the by-eye comparison against a retail capture (both-buttons rotate, zoom steps, overview levels, End / Home, edge
scroll, land pitch) has not been made, because the retail capture is blocked until the user is back. #1185 stays open
for that capture.

Revisit if the capture shows a difference: fix it in Current Controls' retail code, which both modes share, or in the
Classic Retail clamps and bindings.

## Service streams stay off by default

Recommended option of #347, taken in an unattended run (2026-12-07), keeping Gabriel's hold of 2026-11-25.

The counter-based service streams (`hangar`, `reinforce`, `landing`, `garrison`, `pads`, `weapons`, `queues`;
`BattleSettings::streams`) stay off: the services draw from the synced stream, as retail does, and
`--svc-streams` stays an opt-in for tests and A/B runs. No default switch is made, so per-seed battle outcomes, CRC goldens
and parity baselines do not move.

Why: Gabriel held the switches until tier-2 parity is reached (#95), because they move the per-seed outcomes that the
parity work measures, and #95 is still open. The port-vs-port A/B (`parity_harness.py outcome`, 12 seeds per arm, all
seven services on together) found no failed outcome check either way. But on `foc_land_campaign` the three ended battles
changed from 3 all-destroyed Empire wins to 3 all-retreated, one of them a Rebel win, and three ended battles per arm is
too few to call that inside the distribution. The grading against retail that docs/SIMULATION.md "Flag-gated tier-2
changes" asks for needs the Q2 reference runs, which are not on this machine.

Revisit when #95 closes: then switch one service per change, each with its own 12-seed distribution A/B against the
synced path and retail, as docs/SIMULATION.md "Flag-gated tier-2 changes" describes.

## Space attack turns

Gabriel, 2026-12-17 (#1836).

Prevent repeated circling and unnecessary reversals even when they occur in retail Thrawn's Revenge.
Live space steering may slow a ship to reach a tight final waypoint. When both broadsides have equal
firepower and beat the bow, use the one that needs less turning. Keep retail's choice on an exact tie
in turning distance.

A slow-turning ship could keep missing its waypoint while firing. Comparing one broadside with the bow
could also send it the long way around. This is a deliberate tier-1 change to order response. Weapon
power, range and target selection keep their rules, though the approach can change when shots land.

## Space path planning has a budget per tick

Taking the recommended option in the TR parity run, 2026-12-26 (#2185, #2217). Replaces "Space re-plan bursts spread over
8 ticks" of 2026-12-10 (PR #1497).

`[port]` Retail plans every space path in the tick that asks for it, all tries of 0x417520 at once. The port's planner adds
about 12,000 search nodes per tick at most; a try is never split, so one of the large last tries has a tick for itself. What
is left goes on in the next tick, the ship that has waited longest first, and a ship flies its old path until its new one is
ready. The budget counts nodes, never time, so the result is the same on any machine and worker count. A battle save holds
each ship's place in its retries and in the queue (movement save version 44).

The tries themselves follow retail, also where it looks like a slip. 0x417520 lowers the divisor of the remaining distance
(CurrentPathCostCoefficientSpace) for the fourth and each later try, which makes a search greedy. But the search 0x59a900
reads the divisor (0x14059a979) before it takes over the new value (0x14059aa13), so the fourth try is not greedy yet and
the fifth is the first that is. With a greedy fourth try ships flew into a pocket of an asteroid belt and out again, up to
half as far again as the straight line.

A new order does not send a waiting ship back to the end of the queue. In retail it throws the unfinished path away, so
ships that get orders faster than paths never start; that is not copied.

A ship whose new path would touch one given out on the same tick plans again on the next tick: retail plans one ship after
another, so each sees the paths before its own.

Why: one ship that finds no way costs up to eight tries, each larger than the last, and a fleet-wide order asks for hundreds
of paths at once. The old rule acted only above 256 requests in one tick, planned a stripe of the fleet whatever it cost, and
ran later tries of a ship before it was known that they were needed. The cost of the new one is that a ship with a hard way
starts a few ticks later than in retail.

## Ticket creation and implementation are model-invoked

Gabriel, 2026-12-11.

`eaw-to-tickets` and `eaw-implement` are `"invocation": "model"` in `workflow/skills/manifest.json`, so the agent may
start them when the work calls for it instead of waiting for `/eaw-to-tickets` or `/eaw-implement`. Setup, triage,
specification, multi-session planning, handoff and retrospectives stay user-invoked.

Why: the user drives most work in unattended runs that break plans into tickets and implement them, and a user-only
gate on those two steps only added a round trip. Publishing issues and opening pull requests still go through the
client's permissions.

## Implementation tasks land automatically

Gabriel, 2026-12-12.

By default, the implementing agent takes verified work through a pull request, waits for `landing`,
squash-merges the checked commit into `main` and syncs local `main`. A user request to stop earlier
takes precedence. Client permissions and repository protections still apply.

This lets an unattended run finish the task without a separate handoff after commit or CI.
The agent follows `docs/DEVELOPMENT.md` "Automatic landing" for its own work. Other pull requests
keep their existing merge process.
## Dedicated simulation thread stays opt-in across space, land and campaign

Recommended option of #1939, taken in an unattended run (2026-12-18).

Inline single-thread execution (`--sim-thread inline`) remains the default for **space skirmishes**,
**land skirmishes**, and **galactic campaigns**. `--sim-thread dedicated` is qualified as an opt-in
for all three modes, keeping smoke runs, attract demos, fixed benchmarks, insufficient-core hosts
(`insufficient_cores`), and unsupported loads strictly inline with an explicit logged `fallback_reason`
and never migrating a running session across threads.

Why: each mode was evaluated independently against the Revision 5 release gates (`docs/evidence/simulation-e.md`).
Correctness, save/continue continuity, owner tick budgets (`30.29 TPS`, `lateness_ms` p99 `0.26–0.35 ms`),
memory bounds, and clean teardown (`0` leaked Lua VMs) pass across space, land, and campaign (including
base FoC and unmodified Thrawn's Revenge `1125571106`), and paired full-presentation CPU-frame p99
improvements exceed the 10% target on both space (`+54.03%`, 95% CI `[+52.83%, +56.02%]`) and land
(`+39.42%`, 95% CI `[+38.44%, +40.13%]`). However, two mandatory broad-rollout gates remain open on this
single 8-core AMD Ryzen 7 7800X3D host: (1) paired results from both a **4–6 core CPU** and a **hybrid or
higher-core CPU**, and (2) fixed-60 Hz **authoritative live-order `input_to_display_ms`** sweeps (distinct
from replay `publish_to_display_ms`, retained as a failing gate in `measure_latency_e.py`), plus land
noise/control pairs and a paired galactic campaign benchmark.

Revisit per mode once those missing gates are attached: switch a qualifying mode's default in its own
isolated pull request while keeping `--sim-thread inline` and its fallback tests intact.

## Memory safety, leaks and ownership

Recommended options of #2010 (2026-12-19), pending Gabriel's review.

- **Ownership is RAII.** Engine code calls no `delete` or `free` and no raw `new` outside `make_unique` /
  `make_shared` or a private-constructor factory. A type that owns an OS, Vulkan, FFmpeg or miniaudio handle deletes
  its copy operations (or holds the handle through `unique_ptr<Impl>`), and its move leaves the source empty.
  `rhi::Buffer`, `rhi::Image` and `rhi::Allocation` follow it (#2078): move-only, and a non-owning user holds a
  `BufferRef` / `ImageRef`. Their destructor knows nothing of frames in flight, so it is only the safety net: owners
  still release through `Allocator::destroy` or the renderer's deferred release. A `memcpy` into a struct needs it to
  be trivially copyable, and bytes from files, mods and saves are bounds-checked when parsed, so hot loops index only
  validated data.
- **A save's claimed size is bounded before it is allocated.** Recommended option of #2079 (2026-12-24), pending
  Gabriel's review. Saves can come from other players and their checksum is not keyed, so `SaveFile::decode` refuses an
  LZ body larger than its packed bytes can expand to (`lz_max_unpacked_size`: 2^20 + 2 bytes per 20 bits), besides the
  1 GiB cap. No valid save reaches the bound. The format compresses runs so well that about 2.6 KB can still unpack to
  1 GiB; that is accepted.
- **AddressSanitizer stays synthetic in CI.** Hosted CI has no game data, so the nightly `dev.cmd check --preset asan`
  keeps the synthetic suite. Before a high-risk change to a parser, a session lifetime or a thread lands, run
  `dev.cmd suite retail --preset asan` locally and record it on the pull request ("Retail and GPU evidence is a
  recorded local run"). A test that ASan slows past its limit gets its own ASan limit through
  `alamo_asan_test_limits` (#2094).
- **ASan finds no leaks; a leak gate does.** AddressSanitizer has no LeakSanitizer on Windows. Heap leaks are gated by a
  steady-state test: a CRT debug-heap checkpoint delta in the `debug` preset and a live-allocation count in Release,
  after a warm-up cycle (#2074). Vulkan leaks are gated by `rhi::report_shutdown`, the last step of every GPU test and
  smoke run: it reads the validation counters after `vkDestroyDevice` and fails on VMA allocations still live at
  allocator shutdown (#2073). Process-lifetime caches bounded by the game data
  (`assets::AssetCache`, the audio SFX cache) are not leaks.
- **Races are caught by stress tests and asserts, not a race detector.** clang has no ThreadSanitizer for Windows
  ("clang-cl is the only compiler"). Cross-thread code gets seeded stress tests that drive the production classes in the
  synthetic suite, so the nightly ASan build turns a lifetime race into a use-after-free report, plus owner-thread
  asserts in the `GameSession::bind_owner_thread` pattern (#2077).

Why: the #2010 investigation found the code already RAII-owned and its parsers bounds-checked, with no ASan finding in
207 retail tests; the gaps were checks that never fail (Vulkan leak reports arrive after the last check, VMA leaks only
log), no leak detection at all, and stress tests aimed at a queue the game does not use.

## The main view draws layered terrain at every distance

Outcome of #1954 (2026-12-24), pending Gabriel's review.

The land main view keeps one draw per (patch, texture layer), without a distance LOD. The baked patch textures stay for
the water views and the tactical overview, where the original uses them.

Why, on an RX 9070 XT at 1440p:

- **Baked textures beyond a distance** save 0.026 ms (Kamino) to 0.081 ms (Endor) of a 1.5 ms frame even with every patch
  switched. They hold 128 texels over 620 units, without normal or specular detail. Switched beyond 600 units they show at
  the default zoom; beyond 1500 no default view reaches them, and on low cameras distant hills still wash out; beyond 3000
  they save 1 to 14 of 77 to 281 draws.
- **One splat shader for all layers** can save no more than that. A visible patch has 7 to 14 layers, but each
  covers only part of it: 1.6 to 1.7 layers over any spot on average (drawn triangles over patch triangles). One shader
  that samples every layer would read far more textures than the passes do. This option was not built.
- **Geometry LOD** has little to win: a default view draws 12,700 to 20,000 terrain triangles. Drawing patches front to back
  changed nothing measurable.

Revisit if terrain costs clearly more on a weaker GPU, or if a view far beyond the default zoom becomes normal play.

## Shadow volumes and silhouettes keep clear of their own surface

Outcome of #2117 (2026-12-25), pending Gabriel's review.

A stencil shadow volume starts on the surface of its caster, and an occlusion silhouette is the unit drawn again. Both are
compared with the depth of that surface, so a rounding difference decides whether a unit shades or tints itself.

- **Positions are relative to the camera** in the built-in mesh shaders and in every world-view-projection matrix.
- **Shadow volumes sit further back** than the original's offset of 0.001 near: 8 steps of a float depth buffer more,
  and a quarter of the depth slope.
- **Silhouettes sit closer** by about 1% of the distance. The original has no such offset.

Why: a mod map with a near clip of 1 has the camera thousands of units from the origin. One float step there is as
large as the original's offset, and whole rocks went dark for single frames.

## Minimum CPU

Recommended option of #2124 (2026-12-25), pending Gabriel's review.

Every shipped C++ program (`alamo_game`, `alamo_headless`, `alamo_mod_check`, `Play.exe`) checks the CPU and Windows
before its C++ static initialisers run, since those could already hold instructions the CPU lacks. A program that cannot
run says what is missing and exits with 0xE0435055 (`cpu_check::kUnsupportedCpuExitCode`, "CPU" in ASCII). The windowed
ones also show a message box, unless something captures their output. The Command Center's console and mod checks show
the same text; its notification, which knows only the exit code, says that the computer is not supported.

The check tests AVX2, what a compiler may use with it (FMA, BMI1, BMI2, LZCNT, MOVBE, F16C) and that Windows saves the
AVX registers. It is off (`ALAMO_REQUIRE_AVX2` in `engine/apps/cpu_check/CMakeLists.txt`) while the engine is built for
the x64 baseline, so no player is turned away. `ALAMO_CPU_CHECK_TEST=cpu` or `=windows` makes it fail for a test.

AVX2 as the baseline was tried and not adopted (#2130, recommended option, pending Gabriel's review). On top of ThinLTO the
mean tick moved by -0.6 to +1.3 % on three retail scenes and a Thrawn's Revenge fleet battle, which is noise, and it would
have turned players away for that. Try it again if the engine gains code written for wide vectors.

## GPU device loss: save, say so, exit

Recommended options of #1959 (2026-12-25), pending Gabriel's review.

When the driver reports `VK_ERROR_DEVICE_LOST`, `alamo_game` writes a recovery save, writes a report beside the crash
minidumps, tells the player and ends.

- **The first report sticks.** Every Vulkan call that can report the loss goes through `rhi::DeviceLoss`
  (`engine/rhi/include/alamo/rhi/device_loss.hpp`). After it nothing is submitted, acquired or presented.
- **The process ends with 0xE0475055** (`game::kGpuLostExitCode`, "GPU" in ASCII), which the Command Center shows as
  "GPU device lost" and its mod bisect counts as a crash. It ends through `crash::end_process`, not the normal teardown:
  a driver that lost its device may hang or crash there and replace the code. Smoke, hidden and benchmark runs skip the
  message box and return the same code.
- **The recovery save is an ordinary save** under the manual save's rules, named "Recovery - <date and time>". It never
  replaces a save, and nothing removes old ones. A game that cannot be saved at that moment is not saved, and the message
  gives the reason. A benchmark and the menu's demo battle are not saved.

- **The report names the pass the GPU stopped in.** Every frame writes breadcrumbs (`rhi::Breadcrumbs`,
  `engine/rhi/include/alamo/rhi/breadcrumbs.hpp`): two words in host memory for each GPU pass, written when it begins and
  when it ends. `<app>_<time>_<pid>_gpu.txt` lists them for the frames in flight, with the effects noted in the open
  pass (materials by name, particles as one entry, HUD quads not at all),
  the driver's `VK_EXT_device_fault` details where the device offers them, the mods and the last log lines. The vendor's
  own dump goes beside it as `_gpu.bin`.
- **No recovery in place (#1964).** The game does not rebuild the device and carry on. That would mean tearing down and
  refilling the allocator, swapchain, uploads, pipelines, streamed models, particles, upscalers and HUD, all to save the
  player one restart, and the recovery save usually keeps the game. How often a device is lost in practice is not known yet.
  Revisit if the reports show one driver or one mod losing the device again and again.

`alamo_game --inject-device-lost FRAME` loses the device on purpose, without the driver noticing. `--hang-gpu FRAME` makes
that frame's HUD pass wait for ever, so the driver really resets; run it by hand only, because every program using the GPU
sees the reset.

## Every texture gets a full mip chain

Recommended option of #2000, taken in an unattended run (2026-12-25), pending Gabriel's review.

A DDS that ships one level, or a chain that stops early, is completed on load in every format, block-compressed and float
included (`generate_mips`, `engine/assets/src/texture.cpp`). Retail loads its 2D textures through D3DX the same way, with a
full chain asked for and a box filter. `[port]` Four of its some 45 call sites ask for one level (the blob textures, a
background and one material list); the port completes those too, which only softens them at a distance. A block-compressed level is decoded, filtered and encoded again in the same format, so
video memory stays compressed; D3DX's own block encoder is not reproduced, so those levels are not bit-identical to it. A
file whose full chain would pass the texture size limit keeps its own levels.

It matters most for mods: 139 of the 722 DDS files in Forces of Corruption are block-compressed with one level, and 1,160 of
5,681 in Thrawn's Revenge. No file in either game or the 18 mods installed here is a float DDS. Loading the Thrawn's Revenge
land battle took 0.15 to 0.26 s longer, and the video memory counter did not move.

## No depth pre-pass, no size cull and no DX10 textures

Outcome of #2001, taken in an unattended run (2026-12-25), pending Gabriel's review. The scenes and numbers are on the issue.

- **Depth pre-pass: no.** Drawing the opaque and terrain passes again over their own finished depth, the best a pre-pass can
  do, shaded as many fragments and saved at most 0.02 ms of GPU time in a 200 v 200 fleet battle and two land battles.
- **Culling instances under 2 pixels: no.** They are 14 % of the instances in the fleet battle, nearly all distant fighters,
  and none on land. Leaving them out saved about 0.1 ms and the fighters would vanish.
- **DX10-header DDS (BC7 and others): still refused**, as retail's D3DX refuses them. Retail ships none; three of the 18
  mods hold 13 between them, which retail shows as missing too.

## CPU work a fleet battle was worth, and what was not

Recommended options of #2002, taken in an unattended run (2026-12-25), pending Gabriel's review. Measured on a 200 v 200 Thrawn's
Revenge fleet battle and two land battles (Ryzen 7 7800X3D, RX 9070 XT). The table for every item is on the issue.

- **Fleet ticks.** Four searches did the same work over and over: the free spot around a move target, the healing auras, the
  AI's force sums around a target and its "can I build this" question. The results are bit-identical. Of 900 ticks, about
  130 were longer than 33.3 ms, the worst 68 ms; now 4 to 6 are, the worst 37 to 40 ms. In the package configuration it is
  none to two, the worst 33.3 to 34.3 ms, so the target of none is reached only on some runs.
- **The live game keeps no audio event log** unless `ALAMO_AUDIO_LOG` names a file. Nothing else read it, and it cost
  1.2 ms of a 4.9 ms audio update in that battle. With the file, it keeps the newest 1,048,576 entries. A sound that waits
  for a free voice asks once per update and is logged once: it asked about ten times and logged each, about 80 MB a second
  in a battle of 120 ships and 630 fighters (#2260).
- **No change to land movement.** With 1,080 units its tick is 1.6 ms at the median and 10.2 ms at worst; all of movement
  takes 0.1 ms, 1.0 ms at worst. Its path scratch, collision contacts and containers have nothing left to give.
- **No other allocator.** Every heap call on the simulation thread together takes at most 1.2 ms of a 22 ms tick, and a
  replacement would be a new third-party dependency.
- **Services stay in one chain.** Combat and movement are half the tick and already use every worker inside; the other 68
  steps take 6 ms together, none above 1 ms, and the largest also run wide inside.
- **The autosave at battle start and movie decoding stay on the main thread.** The save takes 13 ms in Forces of Corruption
  and 25 ms in Thrawn's Revenge, once, before the load screen. A movie frame takes 1.7 ms, 2.3 ms at worst.

## What a layout change is worth in the package

Outcome of #2119 and #2141, taken in an unattended run (2026-12-26), pending Gabriel's review. Same battle and machine as
above; tables on the issues. Results are bit-identical.

- **Time a layout change in the package configuration.** Its whole-program and profile-guided optimisation already drops the
  fields a caller does not read. A locomotor column and a compact animation record saved 34 % and 41 % of `tac.pre_move` and
  `tac.anim` in the development build, and nothing in the package. The record was dropped; the column stays, because
  the removal of a dead unit reads it.
- **No further zone is converted.** The first zone missed #2119's bar of 10 % in the package. The AI's perception fill, which
  rebuilt three maps every tick, does save 30 % (1.28 to 0.89 ms). `cmb.d_serial` and `cmb.d_units` are gameplay steps in a
  fixed order, not a scan of a few fields.
- **No tick is over 33.3 ms.** In four package runs of 900 ticks the worst is 29.9 to 31.4 ms, before 39.4 to 41.6 ms in the
  runs without outside disturbance. What fell: several deaths in one tick (12.3 to 3.8 ms), the AI's target search (11.7 to
  7.5 ms) and the first force-disable pass (2.8 ms to nothing). Movement units now stay in place when others are removed,
  which costs the animation pass 0.04 ms.
- **The group order at tick 902 stays at 6.6 ms.** Three other ways to search for its free spots were tried. Two were slower
  and the third saved 1 ms for about 100 lines.
- **Both AI players still expire their readings on the same tick.** Staggering them would change AI decisions.

## Optional Vulkan extensions fall back

Gabriel's issue #1945; the choices within it were taken in an unattended run (2026-12-25), pending Gabriel's review.

An extension beyond Vulkan 1.3 is optional: the engine enables it when the device offers it and otherwise keeps the path it
had. `ContextDesc::hidden_extensions` hides one so that a test can run the other path. Why: what drivers offer differs by
vendor, and Vulkan 1.3 stays the minimum.

- `VK_EXT_memory_budget`: `Context::memory_budget` gives use and budget per heap, start-up logs them for video memory, and
  VMA sizes its blocks by them. A heap's size alone does not say how much of it other programs hold.
- `VK_EXT_swapchain_maintenance1`, or its promoted `VK_KHR_` name (what AMD's 26.11.2 driver offers): each present signals a
  fence, so replacing a swapchain waits for those (at most 1 s, then the old path) and destroys its semaphores. The 1.3.296 validation layer does not know the KHR
  name, so with validation on a device that has only that one keeps the retirement path.
- `VK_EXT_depth_bias_control`: a D3D9 depth bias means the same offset at every depth, on a driver with its float or forced
  UNORM representation (exactly the D3D9 value where it also has `depthBiasExact`). Without it a D32F depth buffer gives the
  full offset only from depth 0.5 on, and an eighth of it at 0.1 (measured on an RX 9070 XT, whose driver lacks the
  extension; the path with it has not run on hardware yet).
- Not adopted: `VK_KHR_present_id` and `VK_KHR_present_wait`. Their successors `VK_KHR_present_id2` and
  `VK_KHR_present_wait2` already time presents, and nothing else needs to wait for one. Nor is the present mode switched
  without a new swapchain: it changes only when the player changes the setting.
