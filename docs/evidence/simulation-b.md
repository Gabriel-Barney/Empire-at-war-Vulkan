# Milestone B · Presentation Isolation Evidence (#1897 B / #1911–#1921)

**Branch:** `isolate_presentation_branch` (stacked cleanly on Milestone S `prove_overlap_replay` `6126353b`; not merged to `main`).

All 11 Milestone B work packages under `#1897` (`roadmap:SIMTB`) are implemented, verified, reviewed, and committed on `isolate_presentation_branch` (one commit per ticket, plus a final review-fix and evidence commit).

---

## 1. Deliverable Matrix

| Ticket | Package | Key Components | Verification |
| --- | --- | --- | --- |
| `#1921` | **09h · Exchange race coverage under MSVC** | Standalone GPU/game-free `alamo_exchange` (`bounded_exchange.hpp/.cpp`) with hook points at lock, publish, wait, wake, acquire, and stop; `DeterministicExchangeClock`; debug/runtime producer & consumer owner stamps; FNV-1a retained-view immutability digests; `SnapshotExchange` owner stamps & integrity digests | `alamo_exchange_race_tests` (enumerated + 128 seeded schedules + foreign owner + deterministic clock + replayable schedule capture) passed in Release, Debug, ASan, and `/analyze` |
| `#1918` | **08 · Isolated simulation profiling** | `profile::Workload { Simulation, Render, Streaming }` independent per-workload counters; owner-safe synchronized tick ring with off-ring staging; `JobSystem` nested-wait pause/resume workload attribution across identical slot numbers; `FrameOverlay` completed-record snapshots on common monotonic clock (`profile::now_ns()`); `WorkloadScope` in `App::render_frame`, `SimOwner`, `ModelStreamer`, and `render_pool` | `alamo_core_profile_tests`, `alamo_jobs_tests`, `alamo_game_frame_overlay_tests`, `alamo_game_sim_owner_lifecycle_tests` passed in Release, Debug, ASan, and `/analyze` |
| `#1911` | **04b · Ordered transient effects** | `TransientEffectBatch`, `make_transient_effect_event`, `TransientEffectCursor`, `apply_transient_effects_to_frame` (`transient_effects.hpp/.cpp`) committed into `SnapshotExchange` before cursor exposure; consecutive-capture zaps & ability diffs; accumulated particle steps preserved across 3-tick render gaps, repeated frames, and minimized drain (`BattleView::drain_minimized`) | `alamo_render_sim_tests` (skipped 3-tick gap, repeated draw, minimized window vs inline trace) passed with 0 Vulkan validation errors/warnings |
| `#1912` | **05a · Ordered battle audio cues** | Split capture (`capture_battle_audio_tick`) from main playback (`BattleAudioPlayer::play_batch`); `OrderedBattleAudioStream` & `BattleAudioCursor` (`battle_audio_batch.hpp/.cpp`) copying anim sound ID/name/pos/visibility, spin-away deaths, presentation events, and battle cues at tick; hidden-source filtering & positions survive full `ObjectStore`/`BattleReadView` teardown; no-draw drain prevents replay on resume | `alamo_game_audio_host_tests` (inline vs skipped+repeated+minimized traces + full source teardown) passed |
| `#1913` | **05b · Ordered battle notices** | `BattleNoticeTickBatch`, `capture_battle_notices_tick`, `OrderedBattleNoticeStream` (coalescing preserving critical Victory/Intro notices + explicit reject-on-full), `BattleNoticeCursor` (`battle_notice_batch.hpp/.cpp`) covering bombardment, reserve, victory, radar, superweapon camera, and intro cues; banners/flashes/movies stay on main; minimized pumping | `alamo_game_battle_overlay_tests` (68 checks) and `alamo_game_story_present_tests` (2258 checks) passed |
| `#1914` | **05c · Immediate local feedback** | Immutable `CopiedOrderFacts` / `capture_order_facts` (`order_feedback.hpp/.cpp`) published in `PublishedSnapshot::order_facts_payload`; `App::respond` & tactical `GameAudioHost::respond` read copied facts + local modifiers; `BattleOverlays::on_local_order` fires click-ordered rapid flash on input frame; double-click voice suppression preserved; zero replay on ack/refusal | `alamo_game_audio_host_tests` & `alamo_game_battle_overlay_tests` (barrier-held deferred admission, single/double click, refusal, full inbox, stale target, newer selection) passed |
| `#1915` | **06 · Ordered command & control admission** | `CommandAdmissionQueue`, `StableObjectRef`, `SelectionReconciler`, `AdmissionHost` (`command_admission.hpp/.cpp`) with correlated request IDs, reserved reply capacity, `reset_epoch_` cross-thread guard, `Accepted` / `Scheduled` / `Refused` stages, ordered pause/resume/single-step/speed/fleet-cohesion/gate-hold controls, `SimGatePoller`, and correlated galactic rename acks | `alamo_commands_tests`, `alamo_game_sim_gate_tests` (74 checks), and `alamo_game_session_tests` (tick cutoffs, saturation, reused storage slot, byte-identical `.acmd` & CRC parity) passed |
| `#1916` | **07 · Displayed-view picking & targeting** | Immutable `PublishedPickView` / `DisplayedPose` (`world_pick.hpp/.cpp`, cached `pick_radii_` on `BattleCapture`), shared-ptr-owning `displayed_pick_tests` wired in `App::world_pick_tests()`; pure `compute_formation_preview`, tagged `PreviewQueryChannel` (coalescing superseded queries, discarding outdated replies), and commit-time validation (`tactical_targeting.hpp/.cpp`) preserving control groups without restoring retired Fleet Groups UI (`#1773`) | `alamo_game_world_pick_tests` and `alamo_game_tactical_targeting_tests` (139 checks) passed |
| `#1917` | **07a · Immediate cached reinforcement overlay** | Shared cell-centre & strict `<` squared-distance math in `engine/tactical/fog/`; owner-side `TacticalBattle::fog_reinforce_source` publishing only non-allied circles; `PublishedReinforceOverlay` + main-thread `ReinforceMaskCache` (`reinforce_mask.hpp/.cpp`) wired in `BattleCapture` & `BattleView` | `alamo_tactical_fog_tests` (945 checks), `alamo_render_r5_tests` (cell-for-cell oracle agreement, 0 Vulkan errors), and `alamo_game_battle_overlay_tests` (paused off→on→off toggle) passed |
| `#1919` | **09d · Concurrent asset streaming & teardown** | Audited VFS/MEG (immutable post-create); fixed consumer races in `TacticalMode::model_ref` (lock-free acquire/release + double-checked mutex) and `BattleCatalog::ModelCache` (per-key `std::call_once`); generation-tagged non-blocking retirement & main-thread-only GPU destruction in `ModelStreamer` (`destroy_all()` in destructor, `Workload::Streaming` tagged) | `alamo_vfs_tests` and `alamo_render_streamed_assets_tests` passed 10/10 stress runs in Release, Debug, ASan, and `/analyze` |
| `#1920` | **09f · Host-read lint & runtime owner guards** | Extended `tools/lint/check_game_host_reads.py` with shrinking per-site allowlist (`tools/lint/host_reads_allowlist.txt`) covering `session_->host()`, indirect helpers, and stored callbacks (rejecting new sites even when another in the same file is removed, and failing on stale entries); added `GameSession` owner-thread binding + `ScopedPresentationGuard` catching aliased/callback reads at runtime; wired `SimOwner::thread_main()` & `App::render_frame()` (`battle_view`), removing live `synced_selection()` read from `App::render_frame()` | `alamo_game_host_reads_lint`, `alamo_game_host_reads_lint_selftest`, and `alamo_game_session_tests` (`runtime_owner_read_guard_1920_test`) passed |

---

## 2. Measured Overhead & Key Metrics

### Reinforcement Overlay (`#1917` / 07a, dense 128×128 grid, 64 non-allied / 96 total circles)
- **Published bytes per tick:** `1,096 B` (down from `49,280 B` legacy full fog-grid re-copy — ~45× reduction)
- **Owner scan + copy:** `p50 = 1.00–2.20 us`, `p99 = 2.40–6.00 us`
- **Main first open (cold mask build):** `p50 = 11.80–12.10 us`, `p99 = 29.10–40.20 us`
- **Main cached redraw (hit):** `p50 = 0.20 us`, `p99 = 0.30 us`
- **Main invalidation (1 circle moved):** `p50 = 12.40–19.80 us`, `p99 = 23.50–26.30 us`

---

## 3. Remaining MSVC Race Risks (Documented per `#1921` / 09h)

Because this repository builds exclusively with MSVC (`docs/DECISIONS.md "MSVC is the only compiler"`), ThreadSanitizer is unavailable. Simulation CRCs verify gameplay determinism and AddressSanitizer catches lifetime/memory errors (as demonstrated during Milestone B verification when ASan caught a `~BoundedExchange()` teardown hook stack-use-after-scope bug), but neither can exhaustively prove the absence of benign or subtle data races on arbitrary presentation reads.

Risk is contained by:
1. Restricting shared mutable cross-thread state to small bounded exchanges (`BoundedExchange`, `SnapshotExchange`, `CommandAdmissionQueue`, `OrderedBattleAudioStream`, `OrderedBattleNoticeStream`, `PreviewQueryChannel`).
2. Driving `BoundedExchange` through enumerated hook-point interleavings and 128+ seeded random schedules (`alamo_exchange_race_tests`) under Release, Debug, ASan, and `/analyze`.
3. Publishing immutable `std::shared_ptr<const ...>` views stamped with retained-view FNV-1a integrity digests and checked by producer/consumer owner thread stamps.
4. Enforcing static per-site host-read lint (`tools/lint/check_game_host_reads.py`) plus runtime `GameSession` owner-thread and `ScopedPresentationGuard` assertions.

---

## 4. Verification Summary

- **Full Release synthetic suite (`dev.cmd check`):** **286 / 286 passed** (0 failed, 0 skipped, 0 flaky), including 28 determinism checks, 5 behaviour checks, `alamo_core_maintainability_lint`, `alamo_game_host_reads_lint`, `alamo_game_host_reads_lint_selftest`, `alamo_exchange_race_tests`, and `alamo_render_streamed_assets_tests`.
- **Debug (`--preset debug`):** `alamo_exchange_race_tests`, `alamo_core_profile_tests`, `alamo_vfs_tests`, and `alamo_render_streamed_assets_tests` **4 / 4 passed**.
- **AddressSanitizer (`--preset asan`):** `alamo_exchange_race_tests`, `alamo_core_profile_tests`, `alamo_vfs_tests`, and `alamo_render_streamed_assets_tests` **4 / 4 passed** with zero sanitizer findings.
- **MSVC Static Analysis (`--preset analyze`):** `alamo_exchange_race_tests`, `alamo_core_profile_tests`, and `alamo_vfs_tests` built with **0 new `/analyze` warnings** across all touched files.
- **Vulkan GPU tests:** `alamo_render_sim_tests` and `alamo_render_r5_tests` **passed** with `gpu: validation 0 errors, 0 warnings`.