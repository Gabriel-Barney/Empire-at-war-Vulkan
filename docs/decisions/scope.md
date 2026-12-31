# Scope and platform

What the port supports and works on, and which third-party code it may use. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Platform, compilers and scope

Gabriel, 2026-10-27 to 2026-10-29.

- **Windows x64 is the only supported platform.** No other platforms and no non-Windows code paths. The Xlib / XCB /
  Wayland surface code, the GCC build and its toolchain were removed (2026-10-29); GCC is retired, with no GCC-only fixes.
- **clang-cl builds what ships**, rendering is **Vulkan** only. Shaders are compiled to SPIR-V by DXC (`toolchain\dxc`),
  so the C++ compiler choice does not affect them. clang-cl is the only C++ compiler ("clang-cl is the only
  compiler"); the compiler rules that protect determinism are in `docs/SIMULATION.md`.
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

## Multiplayer code removed

Gabriel, 2026-10-29 (scope) and 2026-11-07 (CU7, removal).

The code once kept for multiplayer is removed, not kept on disk: the bit-packed network wire codec, the network /
lockstep scheduler paths (receive from peers, command turns, MaxAhead, FrameSync retuning, late-command bumping), the
EventBus parallel lanes, the multiplayer lobby screens, the MP-only auto-resolve dialog with its Withdraw action, and the
tactical fog overrun reveal of networked game types (`FogOfWar::service_overrun` stays with its tests). Online screens
(buddy, clan, validation, internet login) and network-only command details are out of scope too.

Layouts did not change: the `.acmd` header and the N1 saves still carry the late / mode / turn / max_ahead bytes, written
as the constants 0 / 0 / 1 / 2 and checked on read, so goldens and saves stay byte-identical.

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

## Current focus lifted

Gabriel, 2026-12-17. Replaces "Current focus: parity tiers 1 and 2 only" (2026-11-10).

Work is no longer limited to tier-1 and tier-2 parity, and tier-3 work (internals, performance, port-only features)
needs no named exception. The sections that were exceptions to the focus keep their scope and conditions. Why: the rule no longer
steered the work (Gabriel: "it doesn't seem like it's doing anything that helps us anymore").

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
