# Reinforcement system audit (2026-12-04)

The audit behind roadmap box `REINF`. It covers the reserve pool, the human Reinforce command, the tactical AI's
Reinforce, the land landing and space arrival, the Lua reinforcement calls, the HUD pad, saves and tests. It compares
the port with the retail rules in the legacy RE notes, in the old repository at `7f911b51`:
legacy docs/re/TACTICAL_GAPS.md §4.2,
legacy docs/re/A1_READINGS.md §35,
legacy docs/re/AI_GALACTIC_3.md §3,
legacy docs/re/BATTLE_TRANSITIONS.md §2.3 / §3.1a. Later sections name them without the path. Tags: [H] the
retail rule is read from the binary, [M] it is inferred, [port] it is a port-only choice.

## Summary

Most of the system is ported and faithful: the land and space force split, the land drop layout and validity
(§4.2.1, one function shared by the AI and the human), the timed TransportLanding unload, the AI Reinforcement
marshaller and `TF.Reinforce`, the land population cap with reinforcement points, `DISABLE_REINFORCEMENTS`, the
hyperspace hold flag, HIJACK reserves, fleet-group picks (#645), the HUD pad, its sounds, and save / hash coverage
(`landings_`, `arrivals_` and `reinf_off_` are saved or derived).

The gaps fall into three groups:

1. **The human path is weaker than the AI path.** The rules were written twice and have drifted. A human can call
   land reinforcements past the population cap, and a human space drop skips three of retail's tests.
2. **Story missions don't use the real system.** Lua `Reinforce_Unit` and `Spawn_From_Reinforcement_Pool` are
   stand-ins. 27 shipped story scripts call them through `ReinforceList` (115 calls), and 4 more call
   `Spawn_From_Reinforcement_Pool` directly (13 calls).
3. **Space arrivals have no hyperspace-in.** Ships appear where they are placed. Only the arrival timer is
   modelled, so the hyperspace hold has to refuse the order instead of holding the ship.

## Findings

### F1. A human land Reinforce ignores the population cap (bug) [H]

- Retail (`TACTICAL_GAPS` §4.2.2 item 5, ReinforceEvent Execute 0x403cb0): "The drop proceeds only if vf80 is true
  **and** the issuer has population room" (room test 0x2b03e0, `AI_GALACTIC_3` §3.3). Without room, the local player
  hears the faction's unit-cap line.
- Port: `TacticalBattle::reinforce_block` (`engine/apps/sim/src/tactical_battle_part2.cpp:446`) and `order_reinforce`
  (`:479`) test the cap only in space (`if (space_) ... QueueFull`). On land they go straight to the drop test. The
  comment at `:490` still says "land: no tactical cap in the S10 battle", which predates #1039.
- The AI's validation does test the land cap (`battle_ai.cpp:2961`), so only humans can go over it.
- Effect: on land the HUD pad stays enabled with the cap full, the drop goes through, and
  `SFXEvent_Tactical_Unit_Cap_Reached` never plays on land. The used/cap readout can show more used than the cap.
- Tests: `test_game_session.cpp:483` covers the space QueueFull only. No test covers a land human over the cap.

### F2. The room rule's rounding differs from retail [H]

Retail's room test is `(int)(pop(T) + 0.5) <= cap - used`, where `used` is already rounded up past
`Allow_Reinforcement_Percentage_Normalized` (§3.2–3.3). The space checks in `reinforce_block`, `order_reinforce` and
the stand-in `reinforce()` compare raw float sums (`used + p.pop > cap`). With FoC's whole-number populations the
results match. With fractional company shares, or mods that set fractional values, they can differ. Fix this together
with F1 by implementing 0x2b03e0 once.

### F3. A human space drop skips retail's box, prevention and occupancy tests [H]

- Retail (SpaceMode vf80 0x4d6fd0, `TACTICAL_GAPS` §4.2): rejected when fogged, inside a non-allied prevention
  radius, or outside the playable box. After that, the occupancy tracker must have no reservation on the type's
  `Space_Layer` (and layer 8) along `Space_Reinforcement_Collision_Check_Distance` for frames [now, now + 115].
- Port, human: `reinforce_point_ok` / `order_reinforce` call only `fog_reinforce_point_ok`
  (`tactical_battle_fog.cpp:566`). That function returns true with fog off, so in that case the prevention radius is
  skipped too. There is no box test and no occupancy sweep.
- Port, AI: `BattleAi::space_drop_ok` (`battle_ai.cpp:3374`) runs all four tests. It lives in BattleAi, while the land
  test lives in TacticalBattle and is shared by both issuers.
- Fix: move the space test into `TacticalBattle` (a `space_drop_valid` next to `land_drop_valid`), call it from the
  human path, the HUD preview and the AI, and drop the copy in BattleAi.

### F4. The empty-side auto-deploy still runs with the tactical AI on [port, needs a decision]

- `tactical_battle_services.cpp:154` calls `reinforce(..., force_empty_sides = true)` every tick.
  `campaign_battles.cpp:813` zeroes only the interval when the tactical AI is on. So when a side has no unit on the
  map, its next pool unit is deployed at once, even for a human player
  (`tactical_battle.cpp:1312`: "an empty side always gets its next pool unit"). That deploy skips the drop pick, the
  landing transport, the drop validity and the cap.
- Retail: reserves are galactic objects and never count for victory 0xb (`BATTLE_TRANSITIONS` §3.1a item 1 [H]).
  A land attacker can start with an empty start list, and then only its orbiting transports go to the reserve (§2.3
  [H]). The player then calls them in with Reinforce.
- Consequences: a human attacker whose start list is empty gets a unit placed at the entry anchor without choosing
  where. A side wiped out mid-battle gets a unit during the victory countdown.
- Decide whether to keep this as a safety net (it stops headless and stand-in battles from stalling), limit it to the
  stand-in mode (no tactical AI), or remove it for human players.

### F5. Lua `Reinforce_Unit` and `Spawn_From_Reinforcement_Pool` are stand-ins (story parity) [H binding, inferred stand-in]

- `engine/lua/src/binding_table.inc:101` and `:115` mark both bindings Partial. No host sets
  `ObjectBridge::reinforce` or `ObjectBridge::spawn_from_pool`; only `engine/lua/tests` does.
- What happens instead: `Reinforce_Unit` creates the units at the location at once, with no landing transport, no
  hyperspace-in, no reinforcement-point or `obey_zones` handling and no cap (`ignore_rules`).
  `Spawn_From_Reinforcement_Pool` spawns like `Spawn_Unit`, and no host takes the unit out of the pool. A unit a script
  brought in can therefore still be offered on the HUD pad, which looks like a duplication path. This needs a test to
  confirm.
- Reach in the shipped FoC data: `ReinforceList` (PGSpawnUnits) is used by 27 story / mission scripts (115 calls), for
  example `STORY_EMPIRE_ACTIV_M10_SPACE` (15), the Bespin piracy stories (10 each), `STORY_REBEL_ACTI_M01_SPACE` (8),
  `STORY_UNDERWORLD_ACTI_M04_LAND` (8) and the tutorial M01 land mission. `Spawn_From_Reinforcement_Pool`: 13 calls
  in 4 scripts, including Felucia land and space and Underworld M07 land and M12 space.
- This blocks STORY parity more than anything else in this box.

### F6. Space arrivals have no hyperspace-in [port]

- `space_reinforce_arrivals` (`tactical_battle_bt.cpp:2483`) and the start fleet's arrival (header comment at
  `tactical_battle.hpp:3493`): "the units are not moved, hidden or suspended". Only the timer, its synced draw, the
  movement lock and the composition at the end are modelled. No renderer code draws an arrival. The arrival sound
  plays (`game_audio_host_objects.cpp:544`).
- Effect: reinforcements and opening fleets appear in place. In retail they come in along the entry facing from
  hyperspace. This is one of the most visible differences in space battles.

### F7. The hyperspace hold refuses instead of holding [port]

While LINK_TACTICAL P9 == 2 (`set_arrival_hold`), retail accepts the Reinforce and freezes the arriving ship hidden in
hyperspace-in state 4 until `Resume_Hyperspace_In`. The port refuses with NotAllowed, so the unit stays in the pool
(`tactical_battle.hpp:1579`). This affects the P9 = 2 missions (Bespin UM07, Rebel M07 Atzerri). It needs F6 first.

### F8. The "battle decided" gate is not modelled [M] (settled [H] in #1172: `docs/re/REINFORCE_UNIT.md`)

Retail's Execute is skipped when the mode's victory record is set (`TACTICAL_GAPS` §4.2.2 item 5, [M] on the flag's
meaning). The port checks only `finished_`, so a Reinforce during the victory countdown (210 frames) goes through.
This needs a retail check (call a reinforcement right after the last enemy dies) before changing it.

### F9. The gate checks are written four times (code health)

The checks "may this reserve come in now" (owner, undeployed, story switch, retreat, hold, room, campaign refusals)
are in `reinforce_block`, `order_reinforce`, the stand-in `reinforce()` and `BattleAi` (`can_reinforce` +
`validate` + `population_used`). F1 and F3 both come from that drift. One gate,
`TacticalBattle::reinforce_gate(player, participant, issuer)`, used by the HUD read, the command and the AI's apply,
fixes this. The AI's validation should then read the same rule.

### F10. Smaller items to check

- `BattleAi::can_reinforce` (`battle_ai.cpp:3125`) gives a side only to the request's attacker or defender. A
  skirmish map with more than two slots (`side_count() > 2`) leaves the other slots' AI unable to reinforce. Confirm
  whether multi-slot skirmish reaches this.
- Human space drop fallback: rows of 6 when a member's model is not loaded (`tactical_battle_part2.cpp:621`,
  headless only). Low priority.
- By-eye checks for QAFULL: the land landing transport's descent and leave, the drop shadow blob colours, and the
  space fog overlay during a pick, against retail captures.

## Issues filed under `roadmap:REINF`

| # | Title | Tier | State | Depends on |
|---|---|---|---|---|
| #1168 | Reinforce: one room rule (0x2b03e0) and gate for the human, HUD and AI paths; land cap for humans (F1, F2, F9) | T1 | ready-for-agent | – |
| #1169 | Space Reinforce: one drop test with box, prevention and occupancy sweep for every issuer (F3) | T1 | ready-for-agent | – |
| #1170 | Empty-side auto-deploy: keep, limit to stand-in mode, or remove for humans (F4) | T1 | ready-for-human | – |
| #1174 | Lua `Reinforce_Unit` host: transports, hyperspace, reinforcement points, `obey_zones` / `ignore_rules` (F5) | T1 | ready-for-agent | #1168, #1169 |
| #1175 | Lua `Spawn_From_Reinforcement_Pool` host: take the unit out of the pool (F5) | T1 | ready-for-agent | #1168 |
| #1171 | Space hyperspace-in: move, hide and suspend arriving ships; render the arrival (F6) | T2 | ready-for-agent | – |
| #1176 | Hyperspace hold: accept the Reinforce and hold the ship in state 4 (F7) | T2 | ready-for-agent | #1171 |
| #1172 | RE: the "battle decided" gate of ReinforceEvent Execute (F8) | T3 | needs-info | – |
| #1173 | Multi-slot skirmish: AI reinforcement for slots past attacker / defender (F10) | T3 | needs-triage | – |

Order: #1168 and #1169 first (bugs, small, they shrink the code), then #1175 and #1174 (story parity, connects to STORY),
then #1171 and #1176 (space look). #1170 needs a decision before anything else touches `reinforce()`.
