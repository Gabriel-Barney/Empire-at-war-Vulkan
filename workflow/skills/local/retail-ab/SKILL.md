---
name: retail-ab
description: Compare retail Forces of Corruption and the port in separate runs of the same mod. Use for visual parity checks, footage and screenshots.
---

# Retail A/B

Follow the separate capture runs decision in `docs/DECISIONS.md`. Keep one game running at a time.
Use `docs/MODS.md` "Comparing retail and the port" for the recipe fields and report metrics.

1. Run `dev.cmd ab status` and `dev.cmd ab refs list`. Leave a user's existing game intact.
   Match the scenario, mod stack and resolution. Record the faction, difficulty, seed, environment and event.
2. With a matching reference, run `dev.cmd ab verify <scenario-or-recipe>... --both-threads --build`
   (or `--all` to verify every promoted retail reference that has a matching recipe, filtered by `--mod`
   and `--resolution`). Omit `--build` when the port is current. Scenarios sharing the same mod stack and
   resolution run in one hidden boot per simulation mode and produce one unified report comparing retail
   against each simulation mode and the modes against each other. Use `tools/ab_recipes/menu.json` as a
   template for local recipes in `build/ab/recipes/`. Give each shot the same label as its retail event.
3. If a reference is missing or stale, choose the display with `dev.cmd ab list-monitors`, then run
   `dev.cmd ab start retail --mod <alias-or-id> --monitor 1` with Steam running. Use `--mod vanilla` for base FoC.
   Reach the event and use `dev.cmd ab snap --label menu --bring-to-front`. Keep the window unobstructed.
   For motion, add `--every 0.1 --count 10` or use `dev.cmd ab extract-video --help` for local footage.
   Inspect each PNG in `build/ab/<session>/shots` and its time in `snaps.jsonl`. End your own run with
   `dev.cmd ab stop`. Promote only checked retail sets with `dev.cmd ab refs promote <session-dir> <scenario>`.
   Return to step 2.
4. For live investigation, use `dev.cmd ab start port --mod <same-mod> --monitor 1 --audio off --ab-control-port 0`.
   Use the isolated parity profile. Check the render channel in the engine log for lighting and weather
   (`docs/DEVELOPMENT.md` "Game logs"). Use `--env` to pin an environment.
   `dev.cmd ab snap --label menu` reads the GPU directly. Stop your run and use
   `dev.cmd ab compare <scenario> <port-session-dir>`.
5. Inspect `report.html` under `build/ab/reports`, including settings warnings, crops and heatmaps.
   Check each `.meta.json` for the scene, tick, fog and camera before attributing differences to rendering.
   Report the first visible difference, both filenames, timing and settings differences, and any inconclusive checks.
   Keep captures and reports local.
