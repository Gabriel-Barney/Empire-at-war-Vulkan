# Hyperspace in: the space arrival motion

Asked in #1171 (audit F6). Read from the retail FoC Ghidra export. The addresses are RVAs of that binary.

The port already had the arrival's timer (the state-4 timer, its synced draw, the hold, the finish at frame 150). This
page adds what the timer drives: the start point, the motion, the hiding and the effect.

## Start: vf82 0x6251d0 (SimpleSpace) [H]

`vf82(a)` on a ship's locomotor, with the hyperspace record `R` at object +0xa8:

```text
R.timer (+0x4c) = 0
a == 0 (the start fleet, cu8l t03):   R.state (+0x48) = 5
a == 1 (a reinforcement, 0x2bf2d0):   R.invulnerable (+0x2b2) = 1, the INVULNERABLE flag on the object
                                     R.target (+0x2c) = position
                                     vf 0x2a0(position, orientation) -> start, dir
                                     position := start (0x3a8f90)
                                     R.dir (+0x14) = dir, R.+0x5c = 0
                                     hide the model (0x264c80(model, 1), +0x3a2 |= 1)
                                     R.state = 4
```

State 5 (the start fleet) does the same set-up on its first service (0x627590): target = position, vf 0x2a0, position
:= start, dir stored, model hidden. Then it goes to state 4 with the timer at -1, so the state-4 draw runs.

vf 0x2a0, 0x42c1c0 [H]:

```text
dir   = (1, 0, 0) turned about z by the yaw (orientation +8, degrees)
start = target - D * dir
```

`D` is the global at 0x140b27b7c (table object 0x140b27a10 + 0x16c). It is the sum of the speed table below.

## State 4: 0x626c80 [H]

```text
timer == -1:  timer = clamp(int(1, 4) + 5 * trunc(4 f), 0, 24)          (one synced draw; f: the port's 0.5)
hold (0x140b27d5f, LINK_TACTICAL P9 == 2):  model hidden; nothing else (timer frozen)
timer += 1
timer > 149:  finish 0x624dc0
timer < 25:   model hidden; the effect 0x18 is started (vf 0xc0) once
else:
  invulnerable and timer < 35: model hidden
  timer == 35: the arrival sound (0x2d5320); the model is shown unless fogged for the local player;
               if invulnerable: flag 6 cleared, an engine kick (115 / (4 FPS)) and effect 0x4b
  timer == 120: the effect 0x18 is stopped (vf 0xb8)
  position += dir * speed[timer]                                           (0x14049d400; 0 past 149)
  not invulnerable and the model hidden and |position - target| < 7000: the model is shown
```

## The speed table, 0x49b680 [H]

150 floats per frame (`speed[t]`, 0x140b31440), filled once:

| frames | speed per frame |
|---|---|
| 0 .. 24 | 0 |
| 25 .. 34 | 750 |
| 35 .. 44 | 750 - 741.875 ease(i / 10), i = 1 .. 10: 651.08, 552.17, 453.25, 354.33, 255.42, 166.39, 97.15, 47.69, 18.02, 8.125 |
| 45 .. 119 | 8.125 |
| 120 .. 149 | 8.125 - 8.125 ease(i / 30), i = 1 .. 30: 7.76 .. 0.012, 0 |

`ease(x)` = 4/3 x for x <= 0.5, else 2/3 + (x - x^2 / 2 - 0.5 + 0.125) * 4/3 / 0.5. So ease(1) = 1.

D = 2603.62 + 7500 + 609.375 + 90.76 = 10803.76. A ship starts 10803.76 behind its spot along its facing. It moves
from frame 25 and covers exactly D by frame 149, so the finish lands where the motion ends. The start-fleet ship comes
into view at frame 30, when it is 6303.76 from its spot. A reinforcement comes into view at frame 35.

## Finish: 0x624dc0 [H]

position := target, R.invulnerable = 0, R.state = 0, the movement lock released, a new coordinator holding there, and
signal 0x19 (the AI's reinforce block). This is the port's `arrival_service` finish.

## Fighters

FIGHTER_LOCOMOTOR's state 4 (0x6269f0) is the same motion without the draw, the hold test or the invulnerable branch: hidden
below 25, the sound at 45, the effect stopped at 120, the move by the same table, shown within 7000.

## Port

- `TacticalBattle::ArrivalRec` keeps the target and the direction. The start moves the ship to `target - D * dir`, and
  each state-4 frame from 25 adds `dir * speed[timer]`. The finish puts it on the target.
- `TacticalBattle::arrival_hidden(id)` is the hide switch. The snapshot fill adds it to the script-hide switch, so the
  renderer does not draw the ship, its particles, its blip or its pick. [port] the fog test at 35 is the fog pass's.
- The effect 0x18 is the locomotor's hyperspace effect object (vf 0x10(0x18)). [L] which particle it plays was not traced.
  The port does not draw it.
- [port] f stays 0.5. Retail's f comes from the camera's distance to each arrival line (`CLD` / `IHyperD` debug
  text), which a headless sim does not have.
