# Galactic close-up station spin (#1245)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [L] guess, [port] a port choice. Read by lane-b, 2026-12-06 run.

## GameConstants

| Tag | FoC XML | Meaning |
|---|---|---|
| `Galactic_Zoom_In_Station_Rotation` | 0.04 | how fast the zoomed planet's space station turns |

## Reader (0x3e7840) [H]

This runs in the galactic camera / planet update. While the camera is in zoom state 3 (zoomed in on a planet) and that planet has a starbase, it adds elapsed × `Galactic_Zoom_In_Station_Rotation` to the angle at +0x10c8. The station is then drawn turned by that angle about the up axis.

The angle is only ever added to [H]. Nothing resets it when the zoom ends, so the next close-up starts where the last one stopped.

- [M] The elapsed time is in seconds, which makes the rate radians per second. At FoC's 0.04 rad/s, one turn takes about 2.6 minutes, which matches a slow drift.

## Port

`render/galactic`:

- `GalacticStationSpin::advance(dt, zoomed_in)` grows the angle by dt × rate only while zoomed in.
- `GalacticSceneBuilder::set_station_spin(planet, yaw)` turns that planet's starbase about +Z: facing (sin y, −cos y, 0) instead of the identity (0, −1, 0).
- The game app passes the planet of the last zoom (`set_zoom_planet`) and calls advance each frame. [port] dt is clamped to 0.1 s.

Tests: `render/galactic/tests/test_render_galactic.cpp`.
