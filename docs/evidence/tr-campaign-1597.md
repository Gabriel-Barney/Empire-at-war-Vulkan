# Thrawn's Revenge campaign checks, 2026-12-12

Retail and port ran separately on monitor 1 at 2560 × 1440 with TR 3.5.1
(1125571106). Use `dev.cmd retail-tr`, stop retail and then use
`dev.cmd port-tr -UiScale 100`. The local images below live under
`build/ab/`. They are excluded from Git. The observations here describe
what could be compared. Open playtest criteria still need paired evidence.

## Known Galaxy Large, 4 ABY, Empire, Captain

| Observation | Retail | Port |
| --- | --- | --- |
| Opening map (#1609) | `shots/20261212-090853-892_EmpireStart_retail.png` shows other owners in color, including red Doornik 319 | `shots/20261212-091251-174_EmpireStart_port.png` has gray foreign systems. After 19c1809e the Empire, Pentastar and Rebel campaign smoke runs used the revealed map's owner colors. Only Empire has a retail comparison. |
| Text (#1597) | The Empire opening puts notices at the upper left. | In `verify-Empire-396877531/game_campaign_galactic.png` a white mission line covers the bottom commands. In `events-Empire-396877531/game_campaign_galactic.png` it follows the wrapped transmission on the left. The specific notification and its wrapping still need a matched retail frame. |
| First two cycles (#1613, #1616, #1617) | The 36 EmpireTime samples show rollovers around 09:09:45 and 09:10:33, 48 seconds apart with three-second sampling. No opening solo attack at Moorja. | The first live run stopped for a battle at Moorja in cycle one. The game log gives seed 396877531. A replay reproduces the interruption at frame 941. |

Retail strategic speed was 2 and the port slider was at 50 (step 2).
The port campaign has 1200 ticks per cycle. A headless run measures ticks,
not elapsed play time. One measured retail interval cannot establish a
range, so this change leaves the clock and hyperspace speeds alone.

## Diagnosing the Moorja battle

Run `build/bin/alamo_session_run.exe` with a FoC game root, the TR MODPATH
and these options, redirecting the output to a file.

```text
--campaign KnownLarge_Era_1_Empire --faction Empire --difficulty 1 --seed 396877531 --ticks 2400 --trace-galactic
```

Both traces begin this order with the same plan and destination.

```text
decision 899 p7 plan 32 CONQUERPIRATEPLAN for Conquer_Pirate @Nkllon MainForce(6+0) net 0 gross 8030 eta 0.0
depart 899 day=1 p7 fleet=392 from=YagDhul to=Eiattu owner=7 units=1 ground=0
```

| Route used during assembly | Stop |
| --- | --- |
| Unrestricted | `stop 941 p7 fleet=392 at=Moorja elapsed=42 reached=0` |
| Staging waypoints | `stop 1253 p7 fleet=392 at=Eiattu elapsed=354 reached=1` |

The fleet was joining a force at a friendly system. Its old route
triggered combat at an intermediate enemy planet. The new route reaches
Eiattu without triggering that battle. The synthetic A2mStage case also
checks the case with no safe route. Deliberate attacks and hidden fleets
retain their own routing rules.

The corrected trace recorded 83 departures on day 1 and 302 on day 2.
These count observed transitions to moving, including friendly transfers.
Eight day 2 orders targeted a different owner. They carried 5, 23, 13, 5,
15, 9, 16 and 15 units, including 2, 10, 4, 2, 7, 4, 5 and 7 ground units
respectively. TR's `ConquerPiratePlan.lua` moves MainForce before calling
`Invade`. Transport departures alone do not establish a ground invasion.
Comparable retail counts, travel times, ground arrival times and repeated
matched openings remain outstanding.

## HUD regression coverage

The organizer tests check garrison portrait bounds inside the pick area
(#1598), visible hover frames (#1601) and transparent empty drop targets
(#1602). The radar test retains the fallback fill while removing the square
behind the model-backed faceplate (#1599). The earlier comparison is
`1465-live-2026-12-11/1470-retail-settled.jpg` and `1470-port-settled.png`.
Fleet feed and screen tests check the shared orbit preview (#1600), selected
destination zone (#1610) and reachable slots (#1614). The notification
test checks remote victory suppression (#1615). TR's GalacticEventsNewsSource
is responsible for reporting conquests. A live ownership change still needs
verification, as do paired pointer interactions on the same fleet.
