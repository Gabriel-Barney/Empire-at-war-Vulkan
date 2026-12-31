# Decisions

The index of the standing product and engineering decisions that bind this repository: scope, platform, dependencies,
port features (camera, controls, graphics, fleets) and build policy. The decisions are in `docs/decisions/`, one file per
topic; the line of a heading below links to its section. Read the topics your task touches.

Code cites a decision by heading through this index, as `docs/DECISIONS.md "Camera and controls"`, so a heading's text is
part of the contract: do not rename a heading that code cites.

Two other documents hold the rest. `docs/MODS.md` holds mod loading and mod compatibility (what a mod may rely on, the
mod-system decisions, the out-of-scope tag-ledger rows). `docs/SIMULATION.md` holds the simulation, determinism and
verification rules (fixed step, CRC, compilers and floating point, parity tiers, outcome tests). Build and test commands
are in `docs/DEVELOPMENT.md`.

The decisions were carried over on 2026-11-21 from the older checkout's `docs/DECISIONS.md` (`docs/LEGACY_DOCS.md` links
it). Process and roadmap entries of that file (branching, agent tooling, roadmap layout and workflow) were not carried
over; they are history, not rules.

To add a decision, add a `## Title` section with a unique heading to the topic's file, then one line saying who decided
and when, then the rule, then why. Add its line to the index below; `tools/lint/check_doc_refs.py` prints the line when
it is missing. Change or remove a decision only on Gabriel's word, and keep the old heading if code cites it (say what
replaced it). Mark port-only behaviour `[port]` or `[port: Gabriel]` in code and cite the heading here.

## Scope and platform

What the port supports and works on, and which third-party code it may use.

- [Platform, compilers and scope](decisions/scope.md#platform-compilers-and-scope)
- [Multiplayer code removed](decisions/scope.md#multiplayer-code-removed)
- [Approved third-party dependencies](decisions/scope.md#approved-third-party-dependencies)
- [Current focus lifted](decisions/scope.md#current-focus-lifted)
- [Mod support](decisions/scope.md#mod-support)
- [Side goals deferral lifted](decisions/scope.md#side-goals-deferral-lifted)
- [Minimum CPU](decisions/scope.md#minimum-cpu)

## Compilers, builds and packages

The compiler, build speed, static analysis and what a package holds.

- [clang-cl is the only compiler](decisions/build.md#clang-cl-is-the-only-compiler)
- [Packages use ThinLTO](decisions/build.md#packages-use-thinlto)
- [clang-tidy is the nightly analysis](decisions/build.md#clang-tidy-is-the-nightly-analysis)
- [Packages use a recorded gameplay profile](decisions/build.md#packages-use-a-recorded-gameplay-profile)
- [Build speed](decisions/build.md#build-speed)
- [fxc is never packaged](decisions/build.md#fxc-is-never-packaged)
- [Command Center ships](decisions/build.md#command-center-ships)
- [Release symbols](decisions/build.md#release-symbols)

## Workflow, landing and evidence

How work is planned, checked, recorded and landed.

- [One development entry point](decisions/workflow.md#one-development-entry-point)
- [Retail and GPU evidence is a recorded local run](decisions/workflow.md#retail-and-gpu-evidence-is-a-recorded-local-run)
- [Separate capture runs](decisions/workflow.md#separate-capture-runs)
- [Codex skills are generated, not acceptance-tested](decisions/workflow.md#codex-skills-are-generated-not-acceptance-tested)
- [Decisions live in DECISIONS.md](decisions/workflow.md#decisions-live-in-decisionsmd)
- [Simulation changes are declared](decisions/workflow.md#simulation-changes-are-declared)
- [Pull requests land squashed without an up-to-date rule](decisions/workflow.md#pull-requests-land-squashed-without-an-up-to-date-rule)
- [A tree is checked once](decisions/workflow.md#a-tree-is-checked-once)
- [A branch is updated only when its files overlap](decisions/workflow.md#a-branch-is-updated-only-when-its-files-overlap)
- [The roadmap is the issue tracker](decisions/workflow.md#the-roadmap-is-the-issue-tracker)
- [Ticket creation and implementation are model-invoked](decisions/workflow.md#ticket-creation-and-implementation-are-model-invoked)
- [Implementation tasks land automatically](decisions/workflow.md#implementation-tasks-land-automatically)

## Code structure and ownership

File splits, seams, state owners and memory safety.

- [Big-file splits are by position, with named-namespace helpers](decisions/code-structure.md#big-file-splits-are-by-position-with-named-namespace-helpers)
- [Testable seams in apps/sim](decisions/code-structure.md#testable-seams-in-appssim)
- [Maintainability roadmap](decisions/code-structure.md#maintainability-roadmap)
- [Memory safety, leaks and ownership](decisions/code-structure.md#memory-safety-leaks-and-ownership)

## Simulation, orders and AI

Port choices in the tick. The rules every change follows are in `docs/SIMULATION.md`.

- [Live play and battle saves](decisions/simulation-and-ai.md#live-play-and-battle-saves)
- [No C-runtime math in sim code](decisions/simulation-and-ai.md#no-c-runtime-math-in-sim-code)
- [Inline tick timing](decisions/simulation-and-ai.md#inline-tick-timing)
- [Headless and AI defaults](decisions/simulation-and-ai.md#headless-and-ai-defaults)
- [The AI lane stays off by default](decisions/simulation-and-ai.md#the-ai-lane-stays-off-by-default)
- [Each new game draws its own seed](decisions/simulation-and-ai.md#each-new-game-draws-its-own-seed)
- [AI and player orders stay separate](decisions/simulation-and-ai.md#ai-and-player-orders-stay-separate)
- [Objects have a gameplay id and an internal handle](decisions/simulation-and-ai.md#objects-have-a-gameplay-id-and-an-internal-handle)
- [The empty-side auto-deploy is the stand-in's](decisions/simulation-and-ai.md#the-empty-side-auto-deploy-is-the-stand-ins)
- [Service streams stay off by default](decisions/simulation-and-ai.md#service-streams-stay-off-by-default)
- [Space attack turns](decisions/simulation-and-ai.md#space-attack-turns)
- [Space path planning has a budget per tick](decisions/simulation-and-ai.md#space-path-planning-has-a-budget-per-tick)
- [Dedicated simulation thread stays opt-in across space, land and campaign](decisions/simulation-and-ai.md#dedicated-simulation-thread-stays-opt-in-across-space-land-and-campaign)

## Performance

The tick goal, and what measuring showed to be worth doing.

- [Performance goal](decisions/performance.md#performance-goal)
- [Five performance systems wait for a scene that needs them](decisions/performance.md#five-performance-systems-wait-for-a-scene-that-needs-them)
- [alamo_game runs at above-normal process priority](decisions/performance.md#alamo_game-runs-at-above-normal-process-priority)
- [CPU work a fleet battle was worth, and what was not](decisions/performance.md#cpu-work-a-fleet-battle-was-worth-and-what-was-not)
- [What a layout change is worth in the package](decisions/performance.md#what-a-layout-change-is-worth-in-the-package)

## Save system

What a save holds, which versions load and how a battle loads.

- [Save system hardening](decisions/saves.md#save-system-hardening)
- [Save versions: only the current one until 1.0](decisions/saves.md#save-versions-only-the-current-one-until-10)
- [A save records its CRC when it is written](decisions/saves.md#a-save-records-its-crc-when-it-is-written)
- [A battle load keeps the rebuild](decisions/saves.md#a-battle-load-keeps-the-rebuild)

## Graphics

Graphics options, upscalers, textures, terrain and shadows.

- [Graphics and display](decisions/graphics.md#graphics-and-display)
- [FSR upscaling](decisions/graphics.md#fsr-upscaling)
- [XeSS upscaling](decisions/graphics.md#xess-upscaling)
- [Effects always draw their best technique](decisions/graphics.md#effects-always-draw-their-best-technique)
- [The main view draws layered terrain at every distance](decisions/graphics.md#the-main-view-draws-layered-terrain-at-every-distance)
- [Shadow volumes and silhouettes keep clear of their own surface](decisions/graphics.md#shadow-volumes-and-silhouettes-keep-clear-of-their-own-surface)
- [Every texture gets a full mip chain](decisions/graphics.md#every-texture-gets-a-full-mip-chain)
- [No depth pre-pass, no size cull and no DX10 textures](decisions/graphics.md#no-depth-pre-pass-no-size-cull-and-no-dx10-textures)

## Vulkan and shaders

Loading Vulkan, optional extensions, device loss, shader translation and frame captures.

- [Vulkan frame captures](decisions/vulkan.md#vulkan-frame-captures)
- [Retail shaders are translated at run time](decisions/vulkan.md#retail-shaders-are-translated-at-run-time)
- [Vulkan is loaded at run time](decisions/vulkan.md#vulkan-is-loaded-at-run-time)
- [GPU device loss: save, say so, exit](decisions/vulkan.md#gpu-device-loss-save-say-so-exit)
- [Optional Vulkan extensions fall back](decisions/vulkan.md#optional-vulkan-extensions-fall-back)

## Cameras, controls and hotkeys

The galactic and tactical cameras, bindings and pause.

- [Camera and controls](decisions/camera-and-controls.md#camera-and-controls)
- [Tactical 360 stays at its v1 scope](decisions/camera-and-controls.md#tactical-360-stays-at-its-v1-scope)
- [Tactical camera v1 scope](decisions/camera-and-controls.md#tactical-camera-v1-scope)
- [Tactical camera rollout](decisions/camera-and-controls.md#tactical-camera-rollout)
- [Classic Retail camera preset](decisions/camera-and-controls.md#classic-retail-camera-preset)

## Fleets

Names, cohesion and groups.

- [Fleet and ship names](decisions/fleets.md#fleet-and-ship-names)
- [Fleet cohesion](decisions/fleets.md#fleet-cohesion)
- [Fleet groups](decisions/fleets.md#fleet-groups)
- [Fleet cohesion and names follow-ups](decisions/fleets.md#fleet-cohesion-and-names-follow-ups)

## Menus, HUD and launcher

Front end, mod picker, benchmark screen, HUD and Command Center.

- [Command Center launcher](decisions/interface.md#command-center-launcher)
- [Menu battle transitions](decisions/interface.md#menu-battle-transitions)
- [Modern HUD removed](decisions/interface.md#modern-hud-removed)
- [Galactic ability rows](decisions/interface.md#galactic-ability-rows)
- [Front-end and skirmish choices](decisions/interface.md#front-end-and-skirmish-choices)
- [Mod picker load report stays in-process](decisions/interface.md#mod-picker-load-report-stays-in-process)
- [The benchmark screen runs each scene as a child process](decisions/interface.md#the-benchmark-screen-runs-each-scene-as-a-child-process)
