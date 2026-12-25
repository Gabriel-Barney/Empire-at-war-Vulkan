# Frame pacing on screen (#2009)

RX 9070 XT, 3840x2160 desktop, FIFO V-sync, `alamo_game --benchmark realtime` on a generated `live_space` scene (Kuat, 4 ships a side,
1860 ticks = 62 s, preset `bm-low`) with `--present-latency-out`, validation off, one run per case. *Before* is this branch with
the new report but main's render clock and limiter; *after* is the merged branch.

`interval` is the time between frames on screen, `motion` how far each step of the drawn sim time was from it (both in ms).

| Hz | Sim thread | Cap | interval p99 before / after | refreshes repeated before / after | motion p99 before / after |
| --- | --- | --- | --- | --- | --- |
| 60 | inline | none | 17.18 / 17.35 | 0 / 0 | 2.31 / 1.72 |
| 60 | dedicated | none | 17.16 / 17.29 | 0 / 0 | 15.82 / 1.21 |
| 60 | inline | 60 | 26.02 / 17.09 | 393 / 0 | 9.16 / 1.26 |
| 60 | dedicated | 60 | 17.67 / 17.27 | 2 / 1 | 1.33 / 1.28 |
| 144 | inline | none | 7.94 / 8.48 | 1 / 1 | 1.55 / 1.99 |
| 144 | dedicated | none | 7.92 / 8.44 | 1 / 4 | 6.22 / 1.73 |
| 144 | inline | 144 | 7.95 / 8.44 | 0 / 0 | 1.61 / 1.91 |
| 144 | dedicated | 144 | 7.94 / 8.44 | 1 / 2 | 5.97 / 1.58 |

An interim build with only the render clock changed measured 7.91 to 7.95 ms interval p99 at 144 Hz, so the half millisecond there is
either variation between runs or the later changes; one run per case cannot tell.

- **Limiter against V-sync: found and fixed.** It comes and goes with the phase the two clocks start at. In six 16 s runs with the 60 fps
  cap at 60 Hz the old limiter repeated 0, 288, 0, 0, 0 and 2 refreshes; the new rule repeated none in six.
- **Render clock: found and fixed.** Interpolation read the time after the wait for the display, past what the pinned ticks could reach.
- **Tick gate: found, left for a decision.** In the inline 60 Hz run after the fixes, 8 ticks in 62 s waited one refresh too long because the gate
  counts whole milliseconds (#2115).
- **Inline ticks longer than a frame: not seen.** The longest tick in this scene was a few milliseconds.
