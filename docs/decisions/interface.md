# Menus, HUD and launcher

Front end, mod picker, benchmark screen, HUD and Command Center. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Command Center launcher

Gabriel, 2026-11-13.

- The Command Center launcher (Rust, egui) lives in `launcher/`, beside `engine/`, never linking engine code. It starts
  `alamo_game.exe` with profiles, mods, Workshop items, saves, graphics options and diagnostics. Build and test it with
  `dev.cmd launcher` / `dev.cmd launcher-test` (`docs/DEVELOPMENT.md`); it is not part of the engine build.
- The engine's dependency rule covers `engine/` only, but the launcher's crates are pinned by `launcher/Cargo.lock`, and
  a new direct crate needs Gabriel's OK like an engine dependency. Rust 1.100.0 via rustup-init 1.29.3 (pinned
  SHA-256) in `toolchain\rust`, set up by `toolchain\12_rust.cmd`, linking with the project-local MSVC.
- **No Valve code in the launcher.** No `steamworks` crate and no `steam_api64.dll` (its SDK agreement is for Steamworks
  partners). Subscriptions, install state and download progress come from Steam's files on this PC
  (`appworkshop_32470.acf`, `workshop\content\32470`, `workshop\downloads\32470`); item details from Steam's public web
  API (`GetPublishedFileDetails`, no key). Subscribe, unsubscribe and update open the item in the Steam client
  (`steam://`) and the launcher watches the files for the result. In-launcher Workshop search needs the user's own Steam
  Web API key (`QueryFiles` refuses without one); without a key, Browse opens the search in the Steam client.

## Menu battle transitions

Codex, 2026-12-14, implementing the requested behaviour in #1628.

Fade the outgoing battle for half a second during the regular map cycle. Load behind black and reveal the next battle
over two seconds once its camera and scene are ready and it has run at least four tactical frames. The menu keeps its
music, logo, buttons and cursor. The first menu opening retains its separate fade.

If a battle ends early on an idle menu, advance directly to the next entry behind black. TR's last battle
can end seconds before its deadline. Restarting it then briefly shows the same map before the next switch.
During active input restart the current entry and its timer. A switch already in progress keeps its chosen map.

Retail TR and FotR dim the logo with the battle. Keeping it visible makes the menu usable throughout the change.

## Modern HUD removed

Gabriel, 2026-11-28. Replaces "Modern HUD: exception to the current focus" (2026-11-24, issue #520).

The second HUD style is removed, not kept on disk: the Modern tactical and galactic views, the Modern / Classic switch
(its F9 hotkey and the `hud_style` profile key), the alert jump key (F4), the Interface options page with the Modern options, and the HUD
feeds and read-only sim queries only Modern read (the alert strip, drop zones, idle units, lagging fleet members, group
and wing health, hero slots). The retail HUD is the only HUD. Click and draw rules that were pulled into shared functions
while Modern was built stay, because the retail HUD calls them. A video profile that still has `hud_style` or `hud_*`
Modern keys loads; the keys are ignored and dropped on the next save.

## Galactic ability rows

Lane-3 run, 2026-11-25, #455 (docs/re/GALACTIC_ABILITY_ROWS.md); ratified by Gabriel, 2026-12-01.
Retail's row placement is not read. Its valid-move test `0x3f0010` is the route search that `fleet_drag_route` ports
(#2219). While an own map fleet is dragged:
- each planet's one `g_special_ability` row sits at the planet centre plus the component's Offset;
- another planet shows its row when `fleet_drag_route` reaches it;
- the fleet's own planet shows its row when the fleet is not moving, and never shows the raid row there (a raid is a
  move).

## Front-end and skirmish choices

- **New Campaign by data** (lane-3 run, 2026-11-25, #452; ratified by Gabriel, 2026-12-01): New Campaign opens FoC's
  `IDD_MAIN_CAMPAIGN_DIALOG`, with the first-click tutorial question, only when the data has both that dialog and the
  campaign its Start plays (`Full_Story_Campaign_Underworld`). Other data keeps the story-set list
  `IDD_CAMPAIGN_SELECTION_DIALOG`, with no question. This covers EaW, whose GUIDialogs.rc also has an
  `IDD_MAIN_CAMPAIGN_DIALOG`, and mods. EaW's own New Campaign handler is not reverse-engineered, and the list starts
  every story campaign the data has. Esc on the question closes it, and the tutorial list it opens goes back to the
  main menu as it does from there; retail's answers for both are not traced.
- **EaW main-menu attract demo** (Gabriel, 2026-10-28): the port does not replay `.rec` recordings. For EaW's
  `Front_end_demo_attract.rec` it reads only the map path from the header and runs the same live AI-vs-AI battle as the
  FoC attract path. Replay would need tick-exact parity with the EaW exe and an undecoded command format.
- **No startup splash screen** (Gabriel, 2026-12-01, #80): the port opens on the main menu and does not play
  `Splash_E3_Music_Event`. `GameAudio::splash_screen`, which nothing called, is removed. `AudioSystem` keeps retail's
  music mode 11 and its rule (unforced mode music does not replace it), which a test still covers. Whether retail plays
  that event at startup is not traced. The per-language splash rows are already out of scope (`docs/xml-scope.md`).
- **Pre-battle skirmish buy screen kept** (Gabriel, 2026-11-04): the port keeps its buy-units screen between skirmish
  staging and Start Game, although retail single-player skirmish has none (its buy dialog opens only inside a battle).
  Its list follows retail's filter. Revisit if the in-battle buy dialog is built. Vanilla only (Gabriel, 2026-12-08): with
  a mod loaded the screen is skipped and the slots start with the mod's default forces, as in retail (Thrawn's Revenge
  playtest finding 5).
- **Screenshot files** (lane-3 run, 2026-11-24, #466; ratified by Gabriel, 2026-12-01): the screenshot key keeps
  retail's name `EAW_<YYYYMMDD>_<HHMMSScc>` and `ScreenShots` folder, but writes a PNG (the port's capture path
  already encodes PNG; retail writes TGA) into a folder beside the saves, not under the game's working folder (the
  port's executable folder can be read-only).
- **Credits logos** (lane-3 run, 2026-11-24, #458; ratified by Gabriel, 2026-12-01): retail loads the three logo
  textures when the roll starts; the port loads them through the GUI image pages over the next frames, so a logo is
  drawn and counted by the end test from the frame its texture first resolves (long before it reaches the screen), and
  keeps that size afterwards.

## Mod picker load report stays in-process

Gabriel, 2026-11-23 standing rule for the three-lane issue run (take the recommended option and record why), applied
2026-11-24; #136.

The mod picker's load report (`App::check_mod`, `app_mods.cpp`) keeps running `game::check_picked_mod` on a worker thread
inside `alamo_game`. It is not moved to an `alamo_mod_check --json` child process.

Why:

- **Memory:** a child process does not lower what the machine uses. The checker's second copy of the mod's data exists
  either way; only the process that holds it changes, and a child adds its own start-up baseline. The issue measured
  Thrawn's Revenge at 576 MB peak working set (modc t38 b). A standalone `alamo_mod_check --no-dxc` run, without the
  runtime DXC compile as in the picker, measured on 2026-11-24 gives 447 MB for the base game (1 s) and 888 MB for
  Thrawn's Revenge (281 s). That figure is the whole checker process, start-up included. The game's own peak is not
  the limit: x64 has no address-space pressure, and the copy is freed when the report ends.
- **Cost:** a child process needs a JSON reader for the whole `ModCheckReport`, kept in step with the writer.
  `alamo_mod_check` now ships next to `alamo_game` ("Command Center ships"), but the game would still have to find it
  at run time and would need process-spawn and timeout plumbing.
- **Responsiveness:** the menu already stays responsive, because the check runs on a worker thread.

Revisit if a checker crash ever takes the game down (a child process would isolate it), or if the picker must cancel a
long check. Today a running check is not cancelled; the newest request waits for it to finish.

## The benchmark screen runs each scene as a child process

Gabriel, 2026-12-03 (#160 preplanning decisions).

The main menu's Benchmark screen (`app_bench_menu.cpp`, `game/bench_menu.hpp`) runs a scene as a child
`alamo_game --game <root> --bench-scenario <scene> --bench-report <file>`, the base game without mod arguments. The menu
window hides and stops drawing until the child ends, then reads the report back. Escape in the child cancels the run:
result `cancelled`, exit 4. The scenes come from `<exe>/../bench_scenarios` (`--bench-scenes DIR` overrides); a missing,
incomplete or stale scene shows which one and the command that makes it. Reports go to
`%LOCALAPPDATA%\alamo\Benchmarks\<scene>-<time>.json`.

Why: the benchmark is a whole-process mode. Its preset sets the window size, present mode and audio backend before the
window exists, and the CRC cadence is set for the process; an in-process run would have to undo all of that. A child
writes no options file (`live_input()` is false in benchmark mode), so the player's settings and saves stay untouched.
