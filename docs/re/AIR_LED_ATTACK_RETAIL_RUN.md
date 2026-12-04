# Air-led land attack: retail probe and port comparison (#651, #482)

#651 asked for a retail capture of two Snowspeeders ordered onto a standing AT-ST, compared with the port running
`MovementConfig::air_formation_approach` (#648, #482 slice 1). If they agreed, the flag's default would flip on.

**Verdict: they do not agree, and the flag stays off.** Turning the flag on changes nothing in a real battle: the type-2
branch is never reached. The port differs from retail after the approach, not in it. Retail Snowspeeders never stop:
they fly continuous strafing passes over the target. The port's stop short and hover.

Confidence: [H] measured in the run, [M] inferred. [port] marks where the port differs.

## The run (2026-11-30)

- **Kit.** `tools/probe_mod/air651_speeders/` in the legacy checkout. It is a sibling of the legacy `mov2_t07_stops` kit and
  reuses its corridor search, launcher, record scan and object tracker.
- **Retail run.** `out/20261130-151702`: retail FoC 1.121 (Steam x64), `_MP_LAND_GEONOSIS` land skirmish, human Empire
  (idle) against an Easy Rebel AI.
- **Trials.** The probe Lua runs in the AI's free store. Each trial spawns, for the human player, two `Snowspeeder` at
  local (0, 35) and (0, 85). Local u runs along the checked corridor, from (880, 1040) at heading 345°; v runs across it.
  - An `AT_ST_Walker` is placed for the `Hostile` player at (900, 60), or at (600, 60) for one trial.
  - All three units are invulnerable, and the AT-ST cannot fire.
  - After a 90-frame settle, one `Attack_Target({s1, s2}, atst)` makes one formation of both speeders (legacy docs/re/LUA_API.md,
    0x5730f0 step 7).
  - Five trials ran; all orders returned ok, with no Lua errors.
- **Data used.** The Lua position samples, every 15 mode frames from the order on. The per-frame memory tracker found the
  objects only about 400 frames after each order: records are scanned every 2 s, so its trace misses the approach. It is
  not used below.
- **Port run.** The same mod (`MODPATH=`), map and slots in
  `alamo_headless --skirmish-ai skirmish --map _MP_LAND_GEONOSIS --human Empire`, once with the flag off and once on.
  Positions were dumped every battle frame by a local, uncommitted trace.

## Retail [H]

Three trials with the AT-ST 900 away, sampled every 15 frames:

| trial | first pass over the AT-ST (frames after the order, distance a / b) | out to before turning back (a / b) | at rest |
|---|---|---|---|
| far900 | 165, 47 / 33 | 295 / 346 | never |
| far900_2 | 165, 17 / 41 | 270 / 325 | never |
| far900_3 | 165, 6 / 56 | 290 / 269 | never |

- **Take-off.** Both speeders lift off and loop out first: about 60 frames, out to v ≈ −130.
- **Approach.** They then fly straight at 7.80 per frame, 45 to 95 apart.
- **Where each one aims.** In far900, b's straight leg points at the AT-ST (v 57.8 at u 900). a's points about 110 to the
  side (v −51) and bends in only over the last 150.
- **After the first pass.** Each speeder runs on 270 to 346 past the target, turns at 5.3 to 7.0 per frame, and comes
  back for the next pass. The passes recur about every 90 frames. Speed stays above 5 throughout; it is below 1.5 only
  during the take-off.
- **Before the order.** Both speeders hold their spawn points through the settle.

## Port [H for what was seen]

The first three trials, with the same sampling. Flag off and flag on are the same run frame for frame (final CRC
`9fa8f030d35ee586` both times).

| trial | approach | at the target | samples at rest (a / b, of ~22) |
|---|---|---|---|
| far900 | straight, 7.80 per frame | b stops 103 short at t 90, a 133 short at t 120; then hops of ~43 (3.12 per frame) between stops | 7 / 8 |
| far900_2 | straight, 7.80 per frame | both stop 167 / 250 short at t 90 and hold 60 frames; then hops | 12 / 8 |
| far900_3 | straight, 7.80 per frame | stops 63 to 111 short, then hops | 8 / 11 |

Where the port differs from retail:

1. **The attack run [port].** Retail flies continuous passes over the target and never stops. The port's speeders stop
   15 to 250 short, hold for 30 to 150 frames, and creep in short hops. None makes a full pass and turns back. The
   approach speed (7.80) and the straight approach line do match.
2. **The type-2 approach is unreachable [port, H read].** `MovementSystem::attack_plan` applies the type-2 goal only when
   `MoveOrder::attack.replan` is set. In the battle, only `TacticalBattle::attack_approach` passes `replan`, and only for
   a single unit (the TEAM re-pick and the stage A re-plans). The formation update `land_replan` passes `false`.
   - In these trials `land_replan` was not called at all: forcing its `replan` to `true` left the CRC unchanged.
   - So no battle formation can reach the #648 branch. Flipping the flag would not move the port toward retail.
3. **Idle drift [port].** During the 90-frame settle, retail's speeders hover at their spawn points. The port's fly off at
   3.12 per frame and drift 250 to 300 before the order. Their positions also change only on some frames: steps of 0 and
   3.12 alternate.
4. **Service rate [port, M].** The probe sets the free-store `ServiceRate` to 0.05 s at arming. Retail picks the new rate up
   (235 position samples). The port reads `ServiceRate` only before the script's main thread starts, so it keeps the
   shipped rate (31 samples).

## What follows

(Superseded by #905: see "The strafing run" below.)

- The flag stays off (the default since #648); goldens are unchanged.
- Making port land flyers match retail means porting the flying locomotor's attack run: the strafing pass, the run-on
  past the target, the turn and the next pass (states around FlyCircling 0x26; legacy docs/re/FIGHTER_FLYING.md). The
  formation's approach goal is not the gap.
- The type-2 branch (`air_formation_goal`, `air_speed_fit`) and its flag can stay until that work shows whether retail's
  formation updates ever reach it for land flyers.

## The strafing run (#905, 2026-12-04)

The attack run is not a separate state. It comes from two retail rules the port had wrong. Both were read in the Ghidra
export and the FoC 1.121 vtable of FLYING_LOCOMOTOR (vtable RVA 0x8b2738) [H].

1. **A flyer's stop keeps its speed.** The attack update's land stop (0x4192b0, legacy docs/re/FIGHTER_FLYING.md §4.11 E)
   stops each member through locomotor vf +0x138. For Flying that is 0x63d040. It clears the path stack
   (0x42cfc0 → 0x554480) and, with no path left, enters the loiter 0x27. It never writes the speed (pack +0xec). The loiter
   then flies straight on at that speed, over the target and past it: this is the pass and the run-on. [port] The port's
   stop zeroed the speed of every unit, so its speeders hung in the air short of the target.
2. **The loiter's attack re-issue keeps the formation speed.** In 0x63e2b0 only the no-target branch calls 0x4205a0
   (formation speed := Min_Speed). The attack-target branch issues its move (0x41fd30) and nothing else, so the next pass
   flies at the formation's speed. [port] The port set Min_Speed in both branches (the 3.12 hops).

The loiter's re-issue gate in retail is the formation's state alone: +0x1dc is written only by the FormationClass
constructor (0x40d0d0: now − 500), so `+0x1dc + 2·FPS + 1 < now` always holds. The formation is not busy once the state-1
handler 0x423760 sets state 3. The port keeps its 61-frame idle counter [port]: its air planner ends a path at speed 0,
so re-issuing at once leaves the flyer hanging over the target.

**The type-2 hook is reached.** 0x4192b0's re-path calls 0x417520(…, 2) for any formation type, and with the strafing run the
port's flying formations re-plan at their updates (`TacticalBattle` passes `replan`). `MovementConfig::air_formation_approach`
is now on by default. The battle option of the same name was never passed to the movement world, so it is gone.

**Measured** (`alamo_sim_r3g_tests`, `test_flyer_strafe_battle`: two Snowspeeder-valued flyers ordered with one attack onto a
standing walker 900 away, airborne at the order):

| | retail (far900 trials) | port |
|---|---|---|
| first pass | +165, after a ~60-frame take-off | +103 (no take-off: they start airborne) |
| run-on past the target | 270–346 | 330–490 |
| repeat passes | about every 90 frames | about every 110 frames |
| at rest | never (speed > 5) | never (7.79 or more) |

Still open:

- **Run-on and pass period.** Retail turns at 5.3–7.0 per frame; the port's air plan turns at full speed (7.80), so its
  turns are wider. The port's 61-frame counter also differs from retail's state gate.
- **Take-off and idle drift.** Retail speeders hover at their spawn points before an order and loop out on take-off. The
  port's drift at 3.12 per frame before any order (item 3 above).
