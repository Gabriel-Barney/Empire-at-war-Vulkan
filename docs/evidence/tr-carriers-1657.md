# Scripted space squadrons at Eiattu (#1657)

## Retail comparison

On December 14, run TR 3.5.1 on monitor 1 at 2560 × 1440. Load the existing
Eiattu save as the New Republic on Captain, put the MC80 Liberty in the lead slot
at Tibrin, build two CR90s, and attack Eiattu 6. Deploy the two corvettes on
opposite sides of the carrier without moving it.

Local captures under `build/ab/shots/` sample roughly once per second. In the
`20261214-*_EiattuArrival_retail.png` sequence the battle appeared at 05:16:35.
The H-wing icon appeared at 05:16:56 and the X-wing at 05:16:57. Both tooltips
reported twelve craft per squadron. The old port had neither group by 30 seconds.
The corrected port had both at about 21 and 22 simulation seconds respectively.

Send the X-wings alone toward the enemy station and leave the camera on the MC80.
In `20261214-*_EiattuReserve_retail.png`, the selected squadron disappeared at
05:18:50.731. A fresh X-wing group appeared at 05:19:06.906, about 16 seconds later.

After the second loss, the selection cleared by 05:20:01.907. No fresh group
appeared at the original launch point through 05:21:35.223 in the three-second
`EiattuCap` samples. Enemies were engaging the carrier by then, so the captures
alone cannot establish reserve exhaustion.

## Reproduction in the port

Run the [Eiattu 6 scenario](../re/REINFORCE_UNIT.md#eiattu-6-1604) with TR 3.5.1,
the installed scripts, and tactical AI enabled. Count living tactical members by type
from battle entry to tick 900. A squadron wrapper alone does not count as a fighter.

On the original build neither the MC80 Liberty nor the station launched fighters.
The carrier script received nil for `EvaluatePerception("Has_Hangar", owner, Object)`.
Forcing the check to succeed in a diagnostic copy of the script produced one
H-wing and one X-wing squadron object, both without members.

Three changes let the original script launch fighters.

1. Resolve the object against the battle's perception world, including for a human owner.
2. Use the numeric value of `HardPointType[Fighter_Bay]` (3). Parsing its name as a
   number fell back to 0, the engine hardpoint.
3. Deploy the members in `Squadron_Units` through the battle's company spawn path.

| Tick from battle entry | First observation with the changes |
| ---: | --- |
| 622 | 12 H-wings |
| 623 | 12 TIE bombers and 12 TIE fighters |
| 653 | 12 X-wings |

All four groups were still present at tick 900. The combined simulation checksums
matched at all 901 samples with zero and two workers.

Repeat with both CR90s deployed at ticks 300 and 480. Destroy the twelve X-wings
at tick 800. Their replacements arrived at tick 1271 (15.7 seconds later at
30 Hz). Destroy that group at 1550. No more X-wings appeared through tick 2300.
The H-wings stayed at twelve. All 2,301 checksums and counts matched across
zero and two workers.

## Second carrier and losses

In a separate run add an Imperial I Star Destroyer to the Eriadu Authority at Eiattu
before moving the fleet. The added ship was absent from the initial tactical roster
and reserves, so explicitly spawn it 600 units east of the station at battle tick 100.
Use the same CR90 drop at tick 300. Compared with the station alone, the defender
gained six Skiprays and twelve TIE fighters at tick 719, six TIE bombers at 750,
and twelve TIE interceptors at 781.

Destroy all twelve H-wings at tick 800. Twelve replacements appeared at 1271.
Destroy those at 1550. None returned through tick 2300. The cap stayed at twelve.
All 2,301 sampled checksums and unit counts matched with zero and two workers.

## Data and limits

- `Units/Units_Frigates.xml`, `MC80_Liberty`, lists one H-wing and one X-wing
  squadron each in the starting and reserve tech-zero entries.
- `Units/Units_Capitals.xml`, `Imperial_I_Star_Destroyer`, lists half squadrons of
  bombers and Skiprays and full squadrons of fighters and interceptors. Their
  respective reserves are one, one, two and two.
- Both use `GenericGameObject.lua`. The fighter plugin checks the hangar and
  schedules the launches. The engine leaves timing and reserves to that script.
- The synthetic fighter test uses two starting types and one reserve per type.
  It checks a bomber loss, delayed replacement and exhaustion, and repeats the
  run with zero and two workers with the AI lane both enabled and disabled.
  An immediate query on a new squadron must wait for the next AI snapshot
  when that lane is enabled.
- Two other object scripts, `IndigenousHandlerSpawner` and
  `ObjectScript_AttackerEntryPosition`, still report a nil argument in
  `ModContentLoader.lua` during load. No carrier thread errors were reported.

The retail defender roster differed from the reconstructed campaign in the port.
The second carrier's launches are port-only observations. Skirmish, battles
without an AI participant and sessions with tactical AI disabled remain outside
this comparison. The script needs a running tactical perception world.
