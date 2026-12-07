# Space hyperspace-in: port captures for the #1171 by-eye check (2026-12-07)

These are port captures of a campaign space battle's opening fleet arriving from hyperspace, compared by eye against
`docs/re/HYPERSPACE_IN.md`. There is no retail capture here, so the reference is that RE page.

They were taken from branch `claude/1171-arrival-shots`, which adds the opt-in `ALAMO_SMOKE_ARRIVAL` shots to the smoke
script. They are 1280x720 JPGs converted from the smoke's PNGs.

```
ALAMO_SMOKE_ARRIVAL=1 dev.cmd test -R "^alamo_game_smoke_campaign$"
```

The campaign smoke's battle is the Kashyyyk space battle with one StarViper squadron (FIGHTER_LOCOMOTOR). Its fleet
starts the arrival through `bt_fleet_arrival` (vf82(0)), so the motion begins on the arrival's first service. A
skirmish places its start units, so the space skirmish smoke shows no arrival.

Each file name is the battle frame when the shot was taken. The arrival timer starts at that service with a synced
draw of 11 to 14 (HYPERSPACE_IN.md, state 4), so arrival frame t is about battle frame t - 12.

| File | Battle frame | What it shows | Matches the RE page |
|---|---|---|---|
| port-1171-arrival-10.jpg | 10 | No ships drawn. The camera is on the fleet's spot. | Yes: the model is hidden below timer 25. |
| port-1171-arrival-36.jpg | 36 | Still none on screen. | Yes: the ships are back along the entry facing, about 6,000 from their spot, at 750 a frame. |
| port-1171-arrival-42.jpg | 42 | Still none on screen. | Yes: they are still off screen, slowing over timer 35 to 44. |
| port-1171-arrival-60.jpg | 60 | The squadron enters at the lower left, flying in along its facing. | Yes: the glide at 8.125 a frame after the fast stretch. |
| port-1171-arrival-100.jpg | 100 | The squadron is near its spot, still closing. | Yes. |
| port-1171-arrival-160.jpg | 160 | The squadron is in formation at its spot, selectable, with its health bar. | Yes: the finish lands where the motion ends (timer > 149). |

Not checked here:
- the reinforcement arrival. The smoke's drop is refused because the space unit cap is full.
- a capital ship's arrival.

Both use the same state-4 path and are covered by `alamo_sim_battle_fighter_tests` cu8l t03.
