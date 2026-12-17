# Domain Modeling Audit (2026-11-29)

Conducted using the `eaw-domain-modeling` discipline (`docs/agents/domain.md`). No root glossary file exists yet in the repository; this document captures the terminology collisions found in code and documentation, a proposed pure-domain root glossary draft, and undocumented load-bearing architectural trade-offs that meet all three ADR criteria for `docs/DECISIONS.md`.

---

## 1. Top 10 Overloaded / Drifting Domain Terms

1. **Fleet / Fleet Group / Wing / Squadron / Task Force / Formation**
   - Strategic `GalacticFleet` (`galactic_hud.hpp`, line 172) and `OrbitFleet` (`ai_free_store_path.hpp`, line 91) collide with tactical port `FleetGroup` (`fleet_groups.hpp`, line 64 — whose UI helpers use `group_selection_fleets` and `FleetOutline` in `tactical_hud.hpp` lines 77 & 92), `TacticalBattle::FleetEntry` (`tactical_battle.hpp`, line 3487), fighter/bomber `HudWing` (`tactical_hud.hpp`, line 355), `Squadron` (`galactic_rules.hpp`, line 33), AI `TaskForceDef` (`ai_plans.hpp`, line 34), and movement `Formation` (`formation.hpp`, line 44).

2. **Object / Unit / Entity / Handle**
   - `ObjectStore` (`object_store.hpp`, line 132) models planets, fleets, props, projectiles, and units identically; `ObjectId` is `int32_t` in simulation (`object_store.hpp`, line 54) vs `uint32_t` on the command wire (`commands/event_types.hpp`, line 36); `ObjectHandle` is a generational slot reference (`object_store.hpp`, line 57); `docs/SIMULATION.md` calls it "entity id"; HUD/groups call it `HudUnit` / `FleetUnitInfo`.

3. **Tick vs Frame**
   - `docs/SIMULATION.md` equates "Tick / frame" (30 Hz fixed simulation step) and `SimHost` uses `global_frame` / `mode_frame` (`game_modes.hpp`, line 78), while `README.md` and `FrameLimiter` (`game_display.cpp`, line 292) use "frame" for rendered display frames (30–240 Hz), and `engine/anim/` uses animation clip frames.

4. **Mode / World / Session / Battle**
   - `GameSession` (`game_session.hpp`) owns `SimHost` and the `GameMode` stack (`GalacticMode` / `LandMode` / `SpaceMode`, `game_modes.hpp` lines 104–326), yet `Mode` is overloaded across 9+ unrelated enums (`AiMode`, `AudioMode`, `FogMode`, `MoveMode`, `UiMode`, `ModeKind`, `TacticalMode`, `RunMode`, `WindowMode`), and `World` across 9 unrelated subsystems (`GalacticAiWorld`, `TacticalAiWorld`, `AnimWorld`, `LuaPlayerWorld`, `ParticleWorld`, `PerceptionWorld`, `WorldHud`, `FlyWorld`, `InterestingWorld`).

5. **Order / Command / Event**
   - `commands/command.hpp` defines an "order" as a `Command` carrying `EventData` (`EventType`); `game_modes.hpp` (line 95) adds `UnitOrder` and `ui/orders.hpp` (line 108) adds `UiOrder`; meanwhile "Event" also denotes `RadarEvent`, `GuiEvent`, `PresentationEvent`, and story events (`docs/MODS.md` "Story ledger").

6. **Pad vs Slot**
   - "Pad" means both a tactical build pad (`TacticalPad` in `battle_facts.hpp`, `PadState` in `tactical_battle.hpp`) and a galactic/tactical HUD tile (`GalacticMapPad` in `galactic_hud.hpp`; `docs/DECISIONS.md` "Fleet and ship names" / "Fleet groups: exception to the current focus" referring to "organiser pad" and "reinforcement pad").
   - "Slot" is overloaded across 7 distinct concepts: skirmish player slot (`SkirmishSlot`), hotkey slot, formation slot (`formation.hpp`), structure slot (`campaign.hpp`), HUD bar slot (`tactical_hud.hpp`), animation blend slot (`anim_state.hpp`), and machine test slot (`README.md` "Test slots").

7. **Layer vs Stack**
   - `vfs::Layer` (`vfs.hpp`, line 93) is a VFS file-resolution tier, `UnitLayer` (`galactic_perception.hpp`, line 75) is Space vs Ground, and `danger_layers` (`docs/SIMULATION.md` "AI lane boundary rules") are AI threat grids.
   - `ModStack` (`mod_registry.hpp`, line 157) is resolved mod load order, while `GalacticPlanetStack` / `GalacticUnitStack` (`galactic_hud.hpp`, lines 64 & 501) are stacked HUD unit icons.

8. **Host vs Bridge**
   - "Host" names executables (`BenchScenario::Host`), the simulation loop (`SimHost`), `App`, and 7 callback interfaces (`GameAudioHost`, `TacticalAiHost`, `AiScriptHost`, `ObjectScriptHost`, `HeroClashHost`, `ScriptMarkupHost`, `ScriptWrapperHost`), while equivalent adapter seams use "Bridge" (`ObjectBridge`, `hud_sim_bridge.hpp`, `ai_bridge.hpp`).

9. **Player / Faction / Participant**
   - `Player` spans 3 integer widths (`int32_t` `PlayerId`, `uint8_t` sim id, `uint16_t` wire slot); `Participant` means both a battle force deployment entry (`TacticalBattle::Participant` in `tactical_battle.hpp`) and a save-file serializer (`SaveParticipant` in `save_session.hpp`).

10. **Snapshot vs Capture**
    - "Snapshot" means both the AI lane's frozen tick view (`docs/SIMULATION.md` "Snapshot (frozen read view)") and render interpolation state (`docs/DECISIONS.md` "Graphics and display").
    - "Capture" means `BattleFacts` (`docs/SIMULATION.md` "AI lane boundary rules"), retail trace recordings (`README.md` "Game data"), and CRC recording (`docs/SIMULATION.md` "Checksums").

---

## 2. Proposed Root Glossary Draft

Pure domain vocabulary (zero implementation details), formatted for the root glossary file once approved:

```markdown
# Empire at War Vulkan

A single-player Forces of Corruption engine covering galactic conquest, tactical battles, deterministic simulation, and mod compatibility.

## Language

### Simulation & Time

**Tick**:
One fixed deterministic simulation step running at 30 steps per second.
_Avoid_: Sim frame, logic frame

**Render Frame**:
One image presented to the display, interpolated between consecutive ticks.
_Avoid_: Tick, frame (unqualified)

**Session**:
A single campaign or skirmish playthrough from start or load until exit, sharing one seed and command history.
_Avoid_: Game, run, world

**Mode**:
One active gameplay layer—galactic conquest, land battle, or space battle—where a battle pauses the galactic layer beneath it.
_Avoid_: Scene, world, state

### Forces & Units

**Game Object**:
Any simulated entity in a mode—planet, fleet, ship, infantry squad, structure, hardpoint, projectile, or prop.
_Avoid_: Entity, actor

**Galactic Fleet**:
A strategic collection of ships or heroes orbiting or moving between planets on the galactic map.
_Avoid_: Fleet group, task force, stack

**Fleet Group**:
A persistent, player-managed tactical grouping of battle units that can lock formation, merge, split, and receive reinforcements.
_Avoid_: Tactical fleet, battle fleet, squad

**Squadron**:
A tactical group of fighters or bombers defined as one buildable unit and deployed together.
_Avoid_: Wing, fleet group, team

**Wing**:
All of a player's active fighter squadrons, or all bomber squadrons, selectable together in a space battle.
_Avoid_: Squadron, fleet group

**Formation**:
A transient spatial arrangement of moving units computed for a single movement order.
_Avoid_: Fleet group, task force

**Task Force**:
A group of units allocated by an AI plan to execute a tactical or galactic goal.
_Avoid_: Fleet, fleet group, formation

### Orders & Ownership

**Faction**:
A playable or neutral side defined by game data, with its own roster, technology, and AI defaults.
_Avoid_: Player, team

**Player**:
A single human or AI participant controlling a faction within a session.
_Avoid_: Faction, slot, side

**Command**:
A timestamped, player- or AI-issued gameplay instruction scheduled to execute at a fixed tick and recorded for replays.
_Avoid_: Order (for wire inputs), event

**Build Pad**:
A fixed map location where structures or turrets can be constructed during a tactical battle.
_Avoid_: Slot, tile

### Mods & Content

**Mod Stack**:
An ordered list of mods and their resolved dependencies where earlier entries override later ones.
_Avoid_: Layer list, load list

**Data Layer**:
One file-resolution source in priority order: a mod folder, base game loose files, a MEG archive, or a fallback folder.
_Avoid_: Mod (when including base/MEG tiers), stack
```

---

## 3. Undocumented Trade-offs Passing All 3 ADR Gates

Each item below is **hard to reverse**, **surprising without context**, and the **result of a real trade-off**, and is not yet recorded as a section of `docs/DECISIONS.md` (offer to Gabriel before adding):

1. **D3D9 SM1–3 shader bytecode translation (`shaderxlat` + runtime DXC) instead of native Vulkan shaders** (`engine/CMakeLists.txt` lines 15 & 41; `docs/MODS.md` "Effects and shaders in mods"):
   - Translating shipped `.fxo` bytecode to HLSL and compiling to SPIR-V at load time via `dxcompiler.dll` is deeply baked into `materials`/`render` and surprising for a greenfield Vulkan engine. Chosen so arbitrary mod shaders run without per-mod hand ports, at the cost of shipping DXC runtime DLLs and maintaining a D3D9 bytecode translator.

2. **Zero link-time GPU or shader-compiler libraries (`VK_NO_PROTOTYPES` + runtime DLL loading)** (`engine/CMakeLists.txt` lines 33–58):
   - Dynamically loading `vulkan-1.dll` and `dxcompiler.dll` at runtime adds dispatch boilerplate across `engine/rhi` and `engine/shaderxlat`. Chosen so headless tools and hosted synthetic CI tests build and run identically on machines with no Vulkan driver or GPU SDK installed.

3. **Retaining custom `alamo::dmath` and the CRT math ban after retiring clang/GCC** (`engine/core/include/alamo/core/dmath.hpp`; `tools/lint/check_sim_math.cmake`):
   - Maintaining hand-rolled polynomial transcendentals and a CTest ban on `<cmath>` looks obsolete now that MSVC is the sole compiler — and currently contradicts `docs/DECISIONS.md` "Side goals deferral lifted". Worth recording explicitly as a standing determinism rule protecting bit-identical CRCs against future MSVC CRT updates and CPU-dependent SIMD math dispatch across Windows machines (or explicitly retiring if undesired).

4. **Dual object identity (`ObjectHandle` slot+generation + monotonic `ObjectId`) with deferred-flush SoA `ObjectStore`** (`engine/objects/include/alamo/objects/object_store.hpp` lines 4–33):
   - Maintaining two identity spaces plus `kFlagDead`/`kFlagDying`/`kFlagRemoving` deferred deletion permeates every sim, save, and Lua seam. Chosen to combine O(1) ABA-safe internal handles with retail's never-reused creation-order IDs and mid-tick validity semantics.
