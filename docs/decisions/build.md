# Compilers, builds and packages

The compiler, build speed, static analysis and what a package holds. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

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

Amended 2026-12-30 (Gabriel, local workflow optimization): Local builds automatically enable pinned `ccache` 4.14.4
(`toolchain\15_ccache.cmd`, opt-out `ALAMO_NO_CCACHE=1`) across worktrees with `ALAMO_PCH=OFF`, `CCACHE_BASEDIR=<root>`,
and canonical `realpath` MSVC paths (`tools/dev.py`), because `ccache` disables `base_dir` rewriting when `clang-cl`
uses a PCH; hosted CI checks out to one fixed path and keeps `ALAMO_PCH=ON`. `engine/pch/pch.hpp` adds the remaining
most-included pure-standard headers (`<atomic>`, `<bit>`, `<chrono>`, `<deque>`, `<fstream>`, `<limits>`, `<mutex>`,
`<set>`, `<thread>`, `<tuple>`, `<unordered_map>`). `dev.cmd build` and `dev.cmd check` skip redundant `cmake --preset`
reconfigures when `build.ninja` and `CMakeCache.txt` already match (`--reconfigure` forces it).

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
