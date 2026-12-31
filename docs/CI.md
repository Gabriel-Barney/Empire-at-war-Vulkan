# Continuous integration

How the hosted checks work inside: which jobs a change runs, what they cache and share, and what runs nightly. Read it to
change `.github/workflows/`, `tools/landing_gate.py` or `tools/pr_cache.py`, or to find out why a job ran, was skipped or
was slow. What a pull request needs in order to land is in `docs/DEVELOPMENT.md` "Continuous integration".

## The required status

`.github/workflows/landing.yml` runs on every pull request into `main` and reports one required status, `landing`.
`tools\landing_gate.py` classifies the changed paths and turns the job results into that status: a skipped, cancelled,
failed or missing result of the job a change needs fails it, naming the job. Only `seed` can stand in for a skipped
`engine` job on a push to `main` (pull requests require `engine-primary` directly when code changed). The `landing`
job's summary records the pull request's head, its base and the tested merge candidate.

## What a change runs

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
`docs/agents/`, `docs/decisions/`, `docs/evidence/` and `docs/research/`. Skills include `workflow/skills/`, `.agents/skills/`,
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

## Caches and shards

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

## Nightly and local checks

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
