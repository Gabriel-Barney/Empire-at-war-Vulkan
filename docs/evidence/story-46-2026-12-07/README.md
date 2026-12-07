# #46 story presentation and text crawls, by eye (2026-12-07)

Scripted port captures for #46, taken in the unattended issue run. Retail side-by-side captures were not possible this
run: retail can't be launched (StarWarsG can't reach Steam).

How they were taken (`alamo_game` at the PR's head, `--hidden --audio null --png-dir DIR`):

```text
FoC intro crawl:  --game <FoC> --smoke skirmish --movie Star_Wars_Intro_Underworld
                  ALAMO_SMOKE_MOVIE_SHOTS=10,150,300,600,1000,1500
FoC story:        --game <FoC> --smoke campaign
                  ALAMO_SMOKE_CAMPAIGN_SET=Full_Story_Campaign_Underworld ALAMO_SMOKE_STORY_SHOTS=60,...,9000
EaW story:        --game <EaW GameData> --smoke campaign
                  ALAMO_SMOKE_CAMPAIGN_SET=Full_Story_Campaign_Empire | Full_Story_Campaign_Rebel ALAMO_SMOKE_STORY_SHOTS=60,...,4500
Tutorial:         --game <EaW GameData> | <FoC> --smoke campaign
                  ALAMO_SMOKE_CAMPAIGN_SET=Tutorial_One ALAMO_SMOKE_STORY_SHOTS=60,600,1500,3000
```

Frame numbers count presented frames: from the movie's start for the intro, and from Begin for a story mission.

| file | what it shows |
|---|---|
| foc-intro-crawl-300.jpg | The FoC intro crawl entering: the Star Wars logo shrinking away, and the title at the bottom edge. |
| foc-intro-crawl-1000.jpg | The crawl at full run. The lines recede into the plane and shrink towards the top; one centred column. |
| foc-um01-load.jpg | The first FoC mission's load screen (Land Battle at Kessel), Begin shown. |
| foc-um01-prolog-crawl-900.jpg | The mission's prologue crawl over the starfield, after "A long time ago..." and the logo. |
| foc-um01-cinematic-3000.jpg | The opening cinematic: letterbox bars, the speaker subtitle typing in at the top, and Jabba's hologram. |
| foc-um01-mission-4500.jpg | Control handed back: the HUD, the Kessel minimap and the Mission Objectives panel. |
| eaw-empire-crawl-700.jpg | The EaW Empire crawl over the opening movie. |
| eaw-empire-mission-3000.jpg | Thyferra: the task line typing in at the top left, the objectives panel, and Vader's hover tooltip. |
| eaw-rebel-crawl-700.jpg | The EaW Rebel crawl. |
| eaw-rebel-cinematic-3000.jpg | The Rebel opening space cinematic, letterboxed. |
| eaw-tutorial-one-1500.jpg | `Tutorial_One` (`ALAMO_SMOKE_CAMPAIGN_SET=Tutorial_One`; it opens on the galaxy map, so frames count from the map). The days run, with no hint, camera move or lock: the tutorial story doesn't run. Filed as #1385. FoC data looks the same. |

Observation, not filed: in the two EaW crawls the bottom crawl lines draw over the black bars. The bars look baked into
the letterboxed opening movie (the crawl draws over the movie quad and before the cinematic letterbox), so retail may look
the same. It needs a retail frame to call either way.
