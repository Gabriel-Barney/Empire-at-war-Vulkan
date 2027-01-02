# Mods

How the port loads Forces of Corruption mods: the rule that keeps `engine/` free of mod-specific code, how mods are
found and their files resolved, which data mechanisms a mod may use, what the loader reports, and how compatibility is
measured. Build and test commands are in `docs/DEVELOPMENT.md`. Determinism, CRC and parallel-sim rules are in
`docs/SIMULATION.md`; mod data obeys them exactly as base data does. Other product decisions are in `docs/DECISIONS.md`.

Retail reverse-engineering notes and other documents that are not in this repository are cited as `legacy docs/...`;
`docs/LEGACY_DOCS.md` links each one at the old checkout's pinned commit.

## Comparing retail and the port

Run one game at a time with the same installed data. For a previously captured scenario, start with
`dev.cmd ab verify menu --both-threads --build`. Pass multiple scenario IDs or recipe paths
(`dev.cmd ab verify menu kuat --both-threads`), or `--all` to verify every promoted retail reference that has a
matching recipe, to run a multi-scenario suite in one unified HTML and Markdown report. Scenarios sharing the same
mod stack and resolution share one `alamo_game` boot per simulation thread mode; differing mod stacks or resolutions
automatically run in separate boots.
Omit `--build` if the game is current. This runs the development port hidden with audio off and a fixed
seed (default 1). It compares the retail reference to each simulation mode and the modes to one another
in a single HTML and Markdown report. With no thread option it runs inline only. Select dedicated only
with `--sim-thread dedicated`. Use the same ROI, probe and failure thresholds as `compare` below.

For a new reference, use the Windows desktop with Steam. Choose a monitor with `dev.cmd ab list-monitors`.
Record the scenario, faction, difficulty and inputs so you can match the same event in the port.

```powershell
dev.cmd ab start retail --mod tr --monitor 1
dev.cmd ab snap --label menu --bring-to-front
dev.cmd ab stop
dev.cmd ab refs promote <checked-retail-session-dir> menu
dev.cmd ab verify menu --both-threads --build
```

Live launches default to Thrawn's Revenge. Use `--mod vanilla` for base FoC, a corpus alias (`tr`, `fotr`, `remake`, `aol`),
a Workshop ID or a folder. Repeat in load order, submod first, for example `--mod MODPATH=Mods/Patch --mod tr`.
Build the catalog with `dev.cmd build alamo_mod_check` for mod versions and reference promotion.
Use `--build` for a missing or stale port and `--preset fast|package|debug` to choose the tree. Pass
`--seed N` to repeat a port run or find its generated seed in `session.json`. The port skips
intros unless you add `--with-intro`. Its isolated borderless video profile uses 100% UI and render scales,
neutral gamma (slider 50), and disables upscaling, antialiasing and ambient occlusion. Check warnings against
the retail registry settings. Use `--inherit-video-options` to start from your personal settings.

`dev.cmd ab status` shows running games and the local session directory. The desktop slot stays with that
checkout until the game exits. Use `start retail --attach` or `start port --attach` to place an existing game.
Save progress before `stop` or `start ... --restart`. Only a game launched here can be closed.
`stop --force` can discard unsaved progress if the game ignores the close request.

Keep the game unobstructed. Use `snap --every 1 --count 5 --dedup` to keep changed frames and `--keep-cursor`
for hover states. Inspect the PNGs under `build\ab\<session>\shots` alongside `snaps.jsonl`, `session.json`
and, for the port, `port.log`. After checking an owned retail capture set, run
`dev.cmd ab refs promote <session-dir> <scenario-id>`. Use `dev.cmd ab refs list` or
`dev.cmd ab refs show <scenario-id>` in any worktree to find it. The store defaults to
`%LOCALAPPDATA%\alamo-dev\ab-refs` and accepts an `ALAMO_AB_REF_DIR` override. Keep all captures local.

`dev.cmd retail-tr` and `dev.cmd port-tr` still accept `-Monitor`, `-ModId`, `-List`, `-Status`, `-Attach`,
`-Snap -SnapLabel menu`, `-Stop` and the other legacy flags. Use `dev.cmd ab start --help` for details.

### Compare stills and motion

Build the native capture and comparison helper with `dev.cmd build ab_tool`. Bursts use it when available.
For a ten-frame burst at 10 Hz, watch a rectangle in game-window pixels and record the frames whose
mean absolute RGB change from the preceding sample exceeds 3.

```powershell
dev.cmd ab snap --label arrival --count 10 --every 0.1 --preview-width 1280 --watch-roi 100,200,64,32 --change-threshold 3
dev.cmd ab compare <retail-dir-or-scenario-id> <port-dir> --roi radar:100,200,64,32 --probe center:0.5,0.5
```

The native path tries DXGI desktop duplication, then PrintWindow and GDI. `--native` requests it for
a single shot. Check `snaps.jsonl` for acquisition timestamps, the selected backend, preview paths,
`roi_mae` and `roi_changed`. Use `--dedup` to omit consecutive identical frames.

For recordings set the anchor independently on each side to the same event. Pass the same labels
and offsets in seconds. For example, take three frames starting 12.4 seconds into a retail video.

```powershell
dev.cmd ab extract-video retail.mp4 --side retail --mod fotr --anchor 12.4 --offsets 0,31,46 --labels t0,wide,close --width 2560
```

Use the printed session directory with `compare` or `refs promote`. Check that the installed mod stack
still matches the recording before promotion. Extraction records the current content fingerprint, source
dimensions, output dimensions, requested times and decoded frame times. Settings from a recording are unknown.

`compare` pairs labels in occurrence order and lists unmatched frames and settings differences.
Integer probe coordinates are pixels. Use decimals for normalized positions from 0.0 to 1.0.
Open `report.html` under `build\ab\reports\<stamp>` for the top-level summary matrix, interactive
wipe/flicker/1:1 zoom comparator, contact sheets, heatmaps and native crops. `report.md` summarizes the
results for issues, and `report.json` (`alamo.ab_report` v1) records machine-readable per-shot metrics and
warnings. Pass `--compare-report <prev/report.json>` to `compare` or `verify` to compute per-shot
regression deltas against a previous run. `--fail-mae N` limits mean absolute error in RGB byte values.
`--fail-ssim S` sets a minimum structural similarity on 8×8 luma windows. Both apply per full frame.

### Hidden recipes and live GPU capture

`verify` accepts one or more JSON paths or scenario IDs (looking for `<id>.json` in `build/ab/recipes/`, then
`tools/ab_recipes/`), or `--all` to discover every promoted retail reference with a matching recipe.
Use [menu](../tools/ab_recipes/menu.json) or the [base FoC skirmish](../tools/ab_recipes/kuat.json) as a template.
The optional `scenario` defaults to the filename stem. Reference selection checks the installed content
fingerprint, reuses the recorded mod order and sets the parity profile to the reference dimensions. If
several references match, pass `--mod` and/or `--resolution 3840x2160`. Multi-scenario runs group scenarios
with the same mod stack and resolution into one composite `alamo.ab-script` (`composite_recipe.json`) per
simulation mode, inserting `return_to_menu` between scenarios and scaling `--timeout-sec` per scenario.

```json
{
  "schema": "alamo.ab-script",
  "version": 1,
  "scenario": "menu",
  "steps": [
    {"action": "menu_wait"},
    {"action": "shot", "label": "menu"}
  ]
}
```

Run a recipe directly without a reference using
`build\bin\alamo_game.exe --developer --hidden --no-intro --audio off --ab-script tools/ab_recipes/menu.json --png-dir build/ab/trial`.
Omit `--hidden` to watch. Use trusted recipes as they can send input and developer commands.
Scripts and loopback sessions keep saves under `<png-dir>/saves` unless you supply `--saves-dir`.
Dedicated loads require a supported campaign save. Use inline for skirmish saves. The runner reports
an unsupported dedicated load at its step so an inline fallback cannot pass as a dedicated capture.
Each step accepts a wall-clock `timeout_seconds` (default 120). Errors identify the step, screen and dialog.

| Action | Fields |
|---|---|
| `menu_wait` | Wait for the menu dialog |
| `return_to_menu` | End any active session or dialog and return to the main menu dialog |
| `start_skirmish` | `map` and optional `human`, `ai`, `difficulty` (0–2), `credits`, `env` (name or zero-based index) |
| `start_campaign` | `campaign` or `set`, optional `faction` and `difficulty` (0–2) |
| `load_save` | `path` |
| `click_control`, `select_row` | `dialog`, `control`, plus zero-based `row` for selection in a list or combo box |
| `click_hud`, `hover_hud` | `component` |
| `key`, `console` | Windows virtual key code `vk` or console `command`, respectively |
| `hotkey` | `name` of a slot from the key settings, for example `SelectAll` or `Pause` |
| `click_unit` | `id` or `type` of a drawn unit. Bring it on screen with `focus_unit` first |
| `galactic_attack` | Optional `planet` and `unit` (a type in the fleet, which then takes every fleet in orbit along), inline only. Default: nearest defended hostile planet |
| `fight_battle` | Wait for the local player's battle prompt and choose to fight, inline only. Both galactic steps auto-resolve AI attacks |
| `log_battle` | Log credits, shots, hits, movable units with owner and position, and who is at war |
| `set_camera` | `x`, `y`, optional `z`, `fov` and tactical `yaw`, `pitch`, `distance`. Input angles in degrees |
| `focus_unit`, `focus_planet` | `id` or `type`. Units also take a camera `distance` |
| `wait_screen` | `screen` from `menu`, `movie`, `session-load`, `galactic`, `battle-load`, `battle` |
| `wait_ticks`, `wait_seconds` | Positive `ticks` or wall-clock `seconds` |
| `shot` | Unique `label` matching retail (1–100 ASCII letters, digits, hyphens or underscores). Include at least one shot |

For a live port run, use `dev.cmd ab start port --mod vanilla --audio off --ab-control-port 0`.
This enables `--developer` and prints a free loopback port. `dev.cmd ab snap --label menu` now reads
the next Vulkan frame directly. The listener on 127.0.0.1 accepts one line such as `snap menu.png` and
replies with `ok menu.meta.json` or an error. Use a new filename in the configured PNG directory
(`build/ab/live` if invoking `alamo_game --developer --ab-control-port 0` directly without `--png-dir`).
Sessions without a listener use desktop capture. `--native`, preview and ROI options also select desktop capture.

Check the render channel in `%LOCALAPPDATA%\alamo\logs\engine-*.log` for the map's environment count,
selection, lighting and weather. Pin one with
`--env <name-or-index>` on `start port` or `verify`. A skirmish step's `env` takes precedence for that session.
In a developer battle, console `env` lists choices and
`env <name-or-index>` switches live as a cheat, which can change weather. Packaged builds reject the A/B hooks.
Each developer-build GPU shot has a sibling `.meta.json`. Recipes write `<label>_port.png`. Compare the
simulation tick, scene, environment, fog, camera (angles in radians), dialogs, selection, draw counts, build,
mods and video options before treating a visual mismatch as a rendering bug.

## The agnostic-loading rule

A mod works in the port when it uses the same data mechanisms as base Forces of Corruption. Thrawn's Revenge was the
first and hardest test case; it is a test case, not a target the engine is shaped around.

1. **No mod-specific code paths in `engine/`.** No mod name, workshop id, or faction, unit, planet, campaign or map name
   changes behaviour, and there is no branch of the form "if this is mod X". Behaviour comes from the data files through
   the mechanisms below.
2. **No fixed faction lists or player counts.** Factions come from `FactionFiles.xml` in file order; players come from
   the campaign, the skirmish setup or the map. The only fixed limits are those the original executable has, cited from
   a `docs/re` spec (see "Limits policy").
3. **Names the original itself hard-codes are allowed**, with a comment citing the spec and address (a GameConstants
   field, a Lua global, an engine effect name). A base-game content name (`Empire`, `Rebel`, `TIE_Fighter`, `Kuat`, ...)
   never qualifies unless the spec shows the executable looks it up.
4. **Mechanism, not identity.** A port rule may depend on "a mod layer is loaded", "the faction has no
   `Space_Skirmish_AI_Default_Forces`" or "the type has no `Hyperspace`", never on "the faction is called Empire" or
   "the mod folder is 1125571106".
5. **Base FoC does not move.** Loader, Lua and mod fixes leave base-FoC behaviour unchanged: the base-FoC goldens stay
   byte-identical, and with no mod loaded the port behaves exactly as base FoC. A golden move is a retail question
   first and then needs Gabriel's approval.
6. **Fixes are general.** A gap a mod exposes is fixed as a general mechanism (a tag the loader did not read, a Lua
   function not bound, a fallback the original has). A fix that only makes sense for one mod is not made; the gap is
   reported.

Mod and faction names may appear in tests and their fixtures, docs, `tools/probe_mod/`, and comments that cite where a
behaviour was observed. `tools/lint/check_mod_names.py` enforces rule 1 on the sim modules, the game host
(`engine/apps/game/app`) and `engine/ui`: string literals containing a name from `tools/lint/mod_names.txt` or a
workshop id fail unless marked `[name-ok: reason]`.

## What a mod is

A mod is a folder with a `Data\` tree laid out like FoC's `corruption\Data\`. Anything under that `Data\` replaces or
adds to the game's files by path. A mod needs nothing else: no manifest, no registration, no port-specific file. A
folder without `Data\` mounts nothing and the VFS warns `mod path has no Data folder`. A mod runs on top of an installed
FoC, which in turn needs EaW's `GameData` beside it, as in retail. The port only reads; it never writes into a mod
folder.

## Finding mods and resolving files

### Command line switches

The port takes the original's switches (legacy `docs/re/PHASE2_ANSWERS.md` §14). Keys are case-insensitive and values
may be quoted; `alamo_game`, `alamo_headless` and `alamo_mod_check` pass every `KEY=value` argument to
`vfs::parse_command_line`.

| Switch | Meaning |
|---|---|
| `MODPATH=<dir>` | Adds `<dir>` to the mod search list. A relative path resolves against the FoC folder (`MODPATH=Mods\<Name>` finds `corruption\Mods\<Name>`); an absolute path, including a workshop item folder, works too |
| `STEAMMOD=<id>` | Adds workshop item `<id>` at its command-line position. Not found: `STEAMMOD=<id>: workshop item not found; nothing mounted` (a `Vfs` built without `VfsConfig::steam_resolver` says `no workshop resolver`) |
| `FALLBACKPATH=<dir>` | Adds `<dir>` to the fallback chain, below the MEGs and above EaW `GameData` |

`MODPATH=` and `STEAMMOD=` go into one search list in command-line order (retail mounts each as it parses it, so they
interleave). The earliest entry wins. A submod is just an earlier entry. The game never reorders or completes a command
line; only the tools that build one resolve a stack first ("Stack resolution").

### Steam library discovery

The port does not use the Steam API (`engine/vfs/include/alamo/vfs/steam_workshop.hpp`). A workshop item counts as
installed when `<library>\steamapps\workshop\content\32470\<id>\` exists (32470 is the FoC app id; an id that is not
all digits is never found). Libraries, first match wins: the library holding the FoC folder (the parent of its nearest
`steamapps` ancestor), then for each Steam client folder the folder itself and every `path` of its
`steamapps\libraryfolders.vdf` and `config\libraryfolders.vdf` (file order; the pre-2021 numeric-key form too). Client
folders: `ALAMO_STEAM_ROOT` (`;`-separated; when set, nothing else), else the registry's `SteamPath` / `InstallPath`
(read only), else the default Steam install folder. Local mods are the subfolders of `<FoC>\Mods\` that have `Data\`.

### Mod descriptors and modinfo.json

Every installed mod gets one `vfs::ModDescriptor` per (folder, variant), built before anything is read from it
(`engine/vfs/include/alamo/vfs/mod_registry.hpp`): kind (workshop / `Mods\` / path), id (workshop id or folder name),
name, version, summary, icon, languages, dependencies, Steam game tag, and a content hash (FNV-1a 64 over the sorted
relative path and size of every file under `Data`, plus each MEG's header and tables; write times are not hashed, so a
copied or re-downloaded mod with the same bytes keeps its hash, and a same-size edit is not seen). `modinfo.json`
follows the AlamoEngine-Tools `eaw.modinfo` spec and is read leniently: comments, trailing commas, a missing comma
(warning), and `<variant>-modinfo.json` files (one descriptor each, the main file's values as defaults). Missing `languages` means
English; `description` stands in for a missing `summary`. A malformed file is a warning and the folder name is used.

Retail never opens `modinfo.json`, so nothing in gameplay reads a descriptor: they feed names, languages, dependencies,
reports, the picker and saves. Only the mod catalog (`engine/vfs/src/mod_registry.cpp`) reads the file;
`tools/lint/check_mod_system.py` (ctest `alamo_core_mod_system_lint`) enforces that.

### Stack resolution

Before launch, the tools (`vfs::resolve`, `alamo_mod_check --resolve`, the in-game picker, `alamo_play`, the Command
Center) turn the picked mods into a stack:

1. Start from the picked mods, in the user's order.
2. Add each mod's declared dependencies (breadth-first, the spec's layouts `ResolveRecursive` / `ResolveLastItem` /
   `FullResolved`); for a mod that declares none, add the submod hint's likely parent (`game::submod_hint`: the
   installed mods that have the `Data\XML` files its own list files name and no layer has).
3. A cycle is an error naming it; a parent that is not installed is a warning; two total conversions (each with its own
   `GameObjectFiles.xml` and `FactionFiles.xml`, neither depending on the other) are a warning.
4. Order: every mod before the mods it depends on (submod first); ties keep the order found.
5. Emit the launch arguments and the stack fingerprint (FNV-1a 64 over the ordered content hashes).

`alamo_mod_check --resolve <mod args>` checks the resolved stack (the report's `stack` section); `--resolve-only`
prints it and stops. When a parent is missing the game still starts if the user insists, as retail does. Downloading a
parent is outside the port.

### Base-EaW mods

A mod whose `modinfo.json` Steam tags say `EAW` and not `FOC` is refused before anything loads: retail runs it with
`sweaw.exe`, and the port supports FoC mods only. `alamo_game`, `alamo_headless` and the picker refuse it; the report
sets `base_eaw` and grade G0. A mod without tags whose own `GameObjectFiles.xml` names none of the files FoC's list has
and EaW's lacks is only a warning (`base_eaw_suspect`), so a real FoC mod is never refused on a guess.

### One catalog and one resolver

Every launch surface reads the same data and starts the same list:

- **Install locations** (`vfs::InstallLocations`): the FoC folder, EaW `GameData` beside it, the Steam roots and
  libraries, the user's named folders (`game_path.txt`, `ALAMO_FOC_DATA`) and extra mod folders.
- **Catalog** (`vfs::ModCatalog`): one row per (folder, variant). The catalog key is unique across kinds
  (`1125571106`, `2083545253:subA`, `Mods\AOW`, or an extra folder's host path); `ModDescriptor::key()` is the key of
  save headers and the corpus. A folder with only variant files shows one row per variant. Order: workshop items by
  numeric id, then `Mods\` folders by name, then extra folders. Folders compare by `lexical_folder_key` (normalised, any
  case or separator) and `folder_key` (also follows junctions, symbolic links and `subst` drives). A workshop item and
  a `Mods\` folder that a junction makes one folder keep two rows, so saved arguments keep their meaning.
- **Launch list** (`vfs::ModStack::launch_args`): the resolved stack's arguments, each folder once; empty for a refused
  base-EaW stack. [port] A cycle still launches in its fallback order with the error shown, and an argument naming no
  installed mod is left out with an error: retail would mount either command line, so the port refuses no more than
  retail. The picker, `alamo_play` and `alamo_mod_check --resolve` give the same list.
- **Resolver library**: `game::resolve_mod_stack`, `launch_args_for` and `play_launch_args` live in `alamo_mod_resolve`
  (`mod_resolve.hpp`), which needs only the VFS and the XML list reader. The resolver also hints a parent for a stack
  whose data does not load; the load report's `submod` section gives the same answer for stacks that load.
- **Command Center** (`launcher/`): reads only `alamo_mod_check` JSON. `catalog.rs` runs `--list` (rows gained
  `dependency_roots` and `modinfo_numbers` for the mod hunt), `conflicts.rs` runs `--conflicts`, `stack.rs` runs
  `--resolve`. The launcher keeps no mod scanner, Steam walk or file-resolution rule of its own; `unitdb.rs` keeps its
  own XML / MEG readers only for the Units page and definition counts. Without `alamo_mod_check.exe` next to the game
  or the launcher nothing is detected and a toast says why.

### File resolution order

From `engine/vfs/include/alamo/vfs/vfs.hpp`. First match wins:

1. **Mod search list**, earliest entry first: `<mod>\Data\<rest>` (only paths starting with `Data\`).
2. **FoC loose** `corruption\Data\<rest>`.
3. **MEG archives**, newest-mounted first: FoC `64Patch` > `patch2` > `Patch` > FoC `MegaFiles.xml` entries
   (later-listed wins) > EaW `64Patch` > `patch2` > `Patch` > EaW `MegaFiles.xml` entries.
4. **Fallback chain**: `FALLBACKPATH=` folders in order, then EaW `GameData\Data`.

Consequences:

- **Whole files.** A mod replaces whole files, never parts; two copies are never merged. Shipping
  `GameObjectFiles.xml` replaces the whole list.
- **Loose beats archived.** A mod's loose files beat every MEG, `64Patch.meg` included.
- **Mod archives.** `Data\MegaFiles.xml` and `Data\Patch*.meg` are opened through the search list: a mod's
  `MegaFiles.xml` replaces FoC's list, and a mod MEG with a base MEG's name is mounted instead of it. EaW-side archives
  always come from EaW.
- **Paths** are ASCII case-insensitive and `/` equals `\`.
- **MEG lookup.** Inside one MEG, retail binary-searches the record table by the CRC of the normalised name and never
  compares the stored name (legacy `docs/re/MCX3_MEG_LOOKUP.md`). `meg::Archive::lookup` does the same, so a malformed
  mod MEG loses what retail loses: entries an unsorted table hides, all but one record per CRC, a record whose CRC is
  another name's. Each case is a VFS warning and a retail-equivalent issue (`meg_unsorted`, `meg_duplicate`,
  `meg_name_mismatch`, `meg_index`). Encrypted MEGs stay a warning.
- **Directory scans are not lookups.** Listings (skirmish maps, AI plan folders, scripts) follow the spec that defines
  them; mod-folder maps go to the custom map list.

### Layers and provenance

- **Every resolution names one layer.** `Vfs::layers()` lists them in the order above; `Vfs::layer_of(resolution)`
  gives a `vfs::Layer`: kind, index within the kind, host root, and owning mod (`Layer::mod`: the position in the
  search list, or -1 for the base game).
- **A MEG belongs to the folder it was opened from.** A MEG a mod's `MegaFiles.xml` names, or a mod's `Patch*.meg`, is
  that mod's; a base archive a mod's list names stays base-owned.
- **Ask the layer, not the path.** "Is this file from a mod, and which one" reads `Layer::mod`, never a comparison of
  host paths. No code outside `engine/vfs` calls `Vfs::mod_dirs()` (`check_mod_system.py`, which also refuses the
  removed names `list_installed_mods`, `resolve_stack`, `scan_installed_mods`, `ModRegistry`, `ResolvedStack`).
- **One walk for every copy.** `Vfs::resolve_all(path)` returns every copy in resolution order (`[0]` is what `read`
  returns); code that needs lower copies (the SFX archives, a GUI file's next copy) takes them from there.
- **Findings carry their layer.** `Vfs::create` takes an optional `IssueSink`; each VFS finding goes there with
  `Layer::issue_layer()` (the owning mod's index, `kBaseLayer`, or `kNoLayer`) as well as into `warnings()`.

### One mod environment per process

`vfs::ModEnvironment::open(game, args, issues, error)` (`engine/vfs/include/alamo/vfs/mod_environment.hpp`) is the one
object that opens a game's files: the mount plan from the command line (nothing reordered or added), the `Vfs`, one
`ModDescriptor` per mounted mod (`mounted()`, search-list order, so `Layer::mod` indexes it), the base-EaW refusal
(`refused()`: the environment stays open so a report can name the mod; a host that runs the game stops) and
`owner(layer)` / `owner_of(path)`. `alamo_game`, `alamo_headless`, `alamo_mod_check` and `alamo_session_run` open
through it. The data, text and GUI load once per process and retail takes mods only on its command line, so switching
mods needs a new process.

### What a save remembers

A save stores its VFS command line (`SessionDescriptor::data_args`), a fingerprint of the loaded definitions
(`data_fingerprint`) and, when a mod is loaded, the stack's mods (`SessionDescriptor::mods`: key, name, version, content
hash; a base-game save keeps its earlier bytes). Loading rebuilds the session from those arguments; different data is
refused with the first difference, named per mod: "updated since this save (version a -> b)", "changed since this
save", "was in this save and is not loaded now", "is loaded now and was not in this save"
(`engine/apps/sim/include/alamo/sim/save_session.hpp`).

**Load anyway.** When only the data differs, `alamo_game` offers "Load anyway" and says that continuing an outdated save
on a newer mod version is not supported. Every chunk must still read (the object type list, the save's factions and
campaign, the story's plot scripts); a failure discards the session. A session loaded this way is marked
(`GameSession::loaded_with_different_data`, a log line and a screen line); bugs in it are not port bugs. Saves of the
original game are out of scope.

## Mechanisms a mod may use

Everything is reached through the VFS, so a mod uses a mechanism by shipping the file. The port implements each as the
original does, for base FoC and mods alike.

| Mechanism | Files | Rules |
|---|---|---|
| Factions | `FactionFiles.xml` and the files it names | Appended in file order, upper-cased, first definition of a name wins; a type with empty `Affiliation` gets the first `Is_Neutral` faction; map owners are indices in this order |
| AI player type | Faction `Basic_AI`; campaign `AI_Player_Control`; `Data\XML\AI\` | Skirmish slot: the faction's `Basic_AI`. Campaign: its pair; no pair = no AI. An undefined type = no AI ("Unrecognized AI player type") |
| Skirmish starting forces | `Space_` / `Land_Skirmish_AI_Default_Forces` | From the data for every faction; none or undefined names: the [port] fallback of up to three cheapest buildable units (`data_fallback_forces`) |
| Object types | `GameObjectFiles.xml` and the files it names | One list, no EaW/FoC merge, list order, first definition wins, `Variant_Of_Existing_Type`, unknown list names dropped |
| Galaxy and campaigns | `TradeRouteFiles.xml`, `CampaignFiles.xml` and what they name | One `CampaignFiles.xml`; lists de-duplicated and parsed in ascending CRC32 of the name; last definition wins as a whole |
| Story and Lua | Story XML, `Data\Scripts\` under the fixed roots (`AI\`, `Interventions\`, `Evaluators\`, `GameObject\`, `Story\`, `Library\`, `FreeStore\`, `Miscellaneous\`, ...) | Looked up by name (`.lua`, then `.lc`); a loose mod script overrides an archived one; Lua 5.0.2; object scripts via `Lua_Script` |
| AI data | `Data\XML\AI\`, `Data\Scripts\AI\` | Templates, goals, equations, difficulty, plans |
| GameConstants and boot databases | `GameConstants.xml` and the boot list (SFX, music, speech, abilities, hard points, movement classes, ...) | Loaded once at startup |
| Maps | `Data\Art\Maps\*.ted` | Official = FoC loose + every MEG; custom = `Data\CustomMaps` + each mod's `Data\Art\Maps` |
| Text, fonts, art, audio, video | DAT text, fonts, models, textures, animations, particles, SFX / music / speech, Bink movies | Loaded by name when referenced; font search includes mod layers |
| Effects | `Data\Art\Shaders\**.fx`, `.fxo` | See "Effects and shaders in mods" |

Not supported for any mod: multiplayer, the original game's save files, and retail 32-bit Lua bytecode (the x64 VM
rejects it; retail's own `64Patch.meg` ships text sources for that reason). Lua written for 5.1 or later fails to
compile on 5.0.2, as in retail.

### Effects and shaders in mods

**Original** (legacy `docs/re/RENDER.md` §6): each mod folder's `Data\Art\Shaders\` and `\Terrain\` are searched before
the base ones; a name is looked up as `<name>.fx` first, then `<name>.fxo`, so a `.fx` source wins and is compiled at
run time. The first technique (file order, LOD within Shader Detail) that validates is used. A missing effect draws the
built-in green default; a file that fails to load draws the same under its own name.

**Port**: no fixed shader set; every effect is looked up by name through the VFS, mod folders first
(`engine/materials/include/alamo/materials/effect_loader.hpp`, `effect_audit.hpp`). The renderer draws its own SPIR-V
translation (shaderxlat, HLSL, DXC) of the shipped bytecode, shader model 1-3, on background jobs, cached on disk.
Nothing crashes and nothing is skipped silently: every case but the first row is a `materials::ShaderIssue` (kind,
effect, path, `in_mod`, detail).

| Case | What the port does | Issue kind |
|---|---|---|
| Mod `.fxo` replaces or adds an effect, or a `.fx` the prebuild compiled | Loaded and translated like a shipped effect | none |
| `.fx` beside a `.fxo`, the `.fx` not compiled | The `.fxo` loads (the original compiles the `.fx`) | `source_shadowed` |
| `.fx` without a `.fxo`, not compiled | Green default under its name | `source_only` |
| `.fxo` that does not parse or load | Green default under its name | `load_failed` |
| No selectable technique | Shared green default | `no_technique` |
| Best technique has a pass the port has no program for (VS without PS, SM3 mixed with an older stage) | [port] Skipped like a failed validation; the next drawable technique is used | `technique_skipped` |
| No technique the port can draw | Unlit (base texture, the pass's blend); Heat / Shadow submeshes not drawn | `unsupported_pass` |
| Translation or DXC fails for a pass (including an SM3 feature outside the supported list) | Same unlit fallback, logged once | `translate_failed` |

Issues are available up front through `materials::audit_effects()` / `alamo_effect_audit` (JSON `alamo.effect_audit`
v1), at run time through `Renderer::shader_issues()`, and in the load report's `shaders` section. SM3 limits:
`vs_3_0` / `ps_3_0` pairs are translated with semantic I/O by dcl usage, loops, predicates, relative constant
addressing, `texldl` / `texldd`, `vPos`, `vFace`; vertex texture fetch, non-varying output usages and relative
addressing of `v#` / `o#` are rejected with a message.

### Effect sources and the fx prebuild

The port compiles `.fx` sources ahead of time, never at run time (no D3DCompiler in the engine).
`alamo_fx_prebuild <FoC dir> [MODPATH=..]... [--cache DIR] [--fxc EXE] [--force] [--json FILE|-]` finds every `.fx`
the loader would take (same VFS order), reads it and its `#include`s (own folder first, then `Data\Art\Shaders\`; a
port choice), and runs `fxc.exe /T fx_2_0` on a copy in a fresh temporary folder. The result (compiled effect, or the
fxc log) goes to an `FxCache` entry keyed by a hash of the source and its includes (`$ALAMO_FX_CACHE`, else
`%LOCALAPPDATA%\alamo\fx`; never the game install; written to a temporary name and renamed). The loader
(`LoadOptions::use_fx_sources`, on by default) loads a compiled entry in place of the `.fxo`; no entry or a failed
compile keeps the fallback above, and the issue detail gives the fxc error or says the prebuild has not run.

Whenever a mod is mounted the prebuild runs by itself (`game::prebuild_mod_effects`): `alamo_game` before the renderer
loads its first effect, `alamo_mod_check` before the shader audit (`--no-fx-prebuild` skips it). fxc is `$ALAMO_FXC`,
else `fxc\fxc.exe` beside the exe, else the toolchain's. `fxc.exe` and `d3dcompiler_47.dll` are never packaged
(`docs/DECISIONS.md` "fxc is never packaged"). Without fxc, cached results still load and other sources report
"fxc.exe not found".

## Fallbacks and report levels

The original loads with most data problems and only logs them; the port does the same and reports them. Nothing is
guessed from a mod's name. **Error**: the data cannot be played; `alamo_game` refuses the session and `alamo_mod_check`
exits 1. **Warning**: the original loads and runs on; so does the port, and the report lists it. **Info**: listed, not
counted.

| Situation | Port | Level |
|---|---|---|
| FoC folder missing | VFS create fails, message names the folder | Error |
| EaW install not found | EaW MEGs and `GameData` skipped | Warning |
| Mod folder without `Data\`; `STEAMMOD=` not installed; `MegaFiles.xml` names a missing or unreadable MEG | Nothing mounted from it | Warning |
| A list file or an object type's model tag names a file no layer has | Skipped; listed under missing files | Warning |
| A loader step throws | Step reported failed with its name | Error |
| A campaign has no planets | Listed as a menu entry that cannot start (retail lists it) | Warning; Error if no campaign has planets |
| Campaign row names an unknown planet / route / faction | Row skipped, diagnostic | Warning |
| `Basic_AI` / `AI_Player_Control` names an undefined AI type | No AI for that player | Warning |
| No skirmish default forces | [port] cheapest-units fallback | Warning |
| Lua does not compile (also a UTF-8 BOM, which retail does not skip) | Listed with the compiler message | Warning |
| A main chunk fails on a `require` no layer has | Listed with the missing name and what loads the script (`named_by`); a mod script nothing names is an unused-script lead | Warning; lead Info |
| A main chunk fails after reading a `GlobalValue` another script sets | Listed as session-dependent with the key and setter | Info |
| XML not well-formed | Lenient reader (digit-led element names parse); recoveries listed as diagnostics | Warning |
| A tag neither retail's table nor the port's loader reads | Listed per database with counts | Warning |
| A submod checked without its parent | Missing files, plus a submod hint naming the installed parent | Info |
| Effect issues | See "Effects and shaders in mods" | Warning (none when compiled) |

`alamo_mod_check [--game DIR] [MODPATH=..] [STEAMMOD=..] [FALLBACKPATH=..] [--out FILE] [--json FILE|-] [--verbose]`
loads the data exactly as `alamo_game` does (`engine/apps/game/src/mod_check.cpp`; exit 0 without errors, 1 with, 2
usage). Each check can be turned off (`--no-campaigns`, `--no-lua`, `--no-lua-run`, `--no-files`, `--no-xml-tags`,
`--no-submod`, `--no-shaders`, `--no-dxc`, `--no-assets`, `--no-fx-prebuild`); `--strict` counts every asset salvage
as a rejection; `--corpus-cache DIR` caches asset verdicts by content hash. Findings from a mod's files are marked
`[mod]` (`in_mod` in JSON), since base FoC itself has some (missing cinematic models, tags the original does not read
either).

### Load report (alamo.mod_report)

`--json` writes one UTF-8 object (non-UTF-8 data bytes become the Latin-1 character of that value), keys in a fixed
order, every list complete (`format_mod_report_json`, `engine/apps/game/src/mod_report_json.cpp`). The current version
is **5**. **Versioning rule:** a new key may be added within a version; a key is never removed or changed in meaning
without raising `version`. Paths are game-relative and upper case unless noted.

| Key | Content |
|---|---|
| `schema`, `version` | `"alamo.mod_report"`, `5` |
| `result`, `errors`, `warnings` | `"ok"` / `"errors"` and the counts (levels above) |
| `game`, `args` | FoC folder; the VFS command line as given |
| `loaded`, `load_error` | Whether the data loaded; why not |
| `mods` | Mounted descriptors: `key`, `name`, `version`, `root`, `game_tag`, `content_hash` |
| `base_eaw`, `base_eaw_suspect` | Refused as a base-EaW mod; the heuristic's reason (warning only) |
| `stack` | `resolved`, `args`, `launch_args`, `mods` [{`key`, `arg`, `name`, `reason`}], `errors`, `warnings`, `fingerprint` |
| `files` | `mod_dirs`, `added`, `replaced`, `folders` [{`folder`, `added`, `replaced`}] |
| `loaders` | Per step in load order: `name`, `ok`, `ms` (wall clock), `diagnostics` |
| `content` | Counts (campaigns, planets, routes, types, factions, AI plans, maps), `ai`, `skirmish_maps` [{`map`, `kind`, `players`, `in_mod`, `custom`}] in menu order |
| `campaigns` | `checked`, `without_planets`, `startable`, `skipped_rows`, `warnings` |
| `missing_files` | `path`, `referenced_by`, `references`, `in_mod` |
| `unknown_xml_tags` | `database`, `tag`, `occurrences`, `types`, `first_file`, `in_mod` |
| `lua` | `scripts`, `compile_errors`, `chunks_run`, `run_errors` (with `missing_require`, `named_by`), `session_errors` (with `global_value`, `set_by`; info), `unused_scripts` (info), `unbound_calls` |
| `shaders` | Audit counts, `fx_sources`, `fx_sources_compiled`, `fx_prebuild` {`ran`, `fxc`, `sources`}, `models_read`, `issues` [{`kind`, `effect`, `path`, `in_mod`, `detail`, `drawn_by`, `models`, `first_model`}] |
| `submod` | `likely`, `missing_list_entries`, `parents` [{`id`, `kind`, `path`, `arg`, `provides`, `mentioned`}], `stacked_args` |
| `check_errors` | Checks that threw (errors) |
| `honour_gaps` | Tags of retail's tables the data sets to a non-default value that the port does not act on: `class`, `tag`, `state`, `uses`, `entries`, `first_file`, `in_mod`, `tier`, `base_uses`, `spec` |
| `retail_equivalent` | `count`, `items` [{`kind`, `subject`, `uses`, `first_file`, `in_mod`, `detail`}]: findings retail shares |
| `bindings` | `called`, `unconsumed` [{`name`, `effect`, `detail`, `call_sites`, `scripts`, `first_script`, `in_mod`}] |
| `story` | `files`, `rewards_used`, `rewards_missing`, `events_used`, `events_partial` |
| `ai` | `token_coverage` {`checked`, `equations`, `leaves`, `missing` [{`token`, `equations`, `first_equation`, `first_file`, `in_mod`}]} |
| `limits` | `limit`, `value`, `needed`: data that hits a guard or a cited retail limit |
| `assets` | Only with a mod mounted and data loaded: `checked`, `decoded`, `salvaged_count`, `rejected_count`, `retail_equivalent`, `salvaged`, `rejected`, `by_family` |
| `grade` | `grade` (`"G0"` / `"G1"`), `g3_static`, `blocking`, `check_errors` |
| `audit` | `ran` (a mod is mounted and `--no-audit` was not given), `files_scanned`, `quirk_comments` [{`file`, `line`, `kind`, `phrase`, `text`}], `value_census` [{`class`, `tag`, `kind`, `state`, `values`, `base_values`, `base_numbers`, `base_min`, `base_max`, `base_shapes`, `base_max_items`, `mod_value`, `mod_items`, `factor`, `element`, `type`, `file`, `line`}], `tags_set` [{`class`, `tag`, `state`, `uses`, `entries`, `first_file`}], `call_shapes` {`ran`, `scripts`, `engine_calls`, `findings` [{`file`, `line`, `kind`, `binding`, `args`, `retail`, `use`, `text`}]}, `run_inventory` {`ran`, `scripts` [{`file`, `functions` [{`line`, `name`, `lines`}]}], `calls` [{`name`, `method`, `sites`, `file`, `line`}], `types` [{`name`, `element`, `kind`, `file`, `line`, `refs`, `abilities`, `hardpoints`}], `story_events` [{`plot`, `event`, `file`, `line`}]}, `check_errors` (an audit family that threw): see "Audit" |
| `issues` | Every `alamo::CompatIssue` in first-add order: `kind`, `severity`, `subject`, `source`, `layer` (mod index, `"base"` or `"none"`), `retail_equivalent`, `count`, `detail` |

The keys from `honour_gaps` on never count as errors or warnings; `audit` is also never part of the grade. `issues` also holds the VFS's findings and one
`loader_diagnostic` record per distinct loader diagnostic line (its layer is that of the first game file the line
names). Those two kinds are added after the grade is set and change no `grade`, `blocking`, `result`, `errors` or
`warnings`: they stay informational. The synthetic mods of `engine/apps/game/testdata/mod_fixture` and
`testdata/conformance/` are checked through this report in ctest.

### Every JSON document the tools write

One writer (`mod_report_json.cpp`: two-space indent, fixed key order, every list complete) makes each document of the
C++ tools; each starts with `schema` and `version`, and the versioning rule above applies to all.

| Schema | Version | Written by | Read by |
|---|---|---|---|
| `alamo.ab_capture` | 1 | `ab_tool capture` (one record per saved frame) | `dev.cmd ab snap` |
| `alamo.ab_diff` | 1 | `ab_tool diff` | `dev.cmd ab compare` |
| `alamo.ab_report` | 1 | `dev.cmd ab compare` and `verify` (`report.json`) | `dev.cmd ab compare` / `verify --compare-report`, scripts |
| `alamo.ab_shot` | 1 | Development `alamo_game` GPU readback | `dev.cmd ab compare` and `verify` |
| `alamo.mod_report` | 5 | `alamo_mod_check [--resolve] --json` | corpus runner, Command Center (`stack.rs`) |
| `alamo.mod_list` | 1 | `alamo_mod_check --list-mods` | corpus runner (discovery) |
| `alamo.mod_catalog` | 1 | `alamo_mod_check --list [--mod-dir DIR] [--no-hash]` | Command Center (`catalog.rs`) |
| `alamo.mod_conflicts` | 1 | `alamo_mod_check --conflicts <mod args>`: the winner of each file two mods share, by `Vfs::resolve`; findings `list_ignored`, `submod_order`, `no_effect`, `no_data` | Command Center (`conflicts.rs`) |
| `alamo.game_flags` | 1 | `alamo_game --list-flags --json` (`print_flag_list` over `kGameFlags`, then the benchmark parsers' `benchmark_flags()` and `bench_new_flags()`): `flags` [{`flag`, `value`, `one_of`, `positive`}] | Command Center (`launch.rs`) |
| `alamo.video_options` | 1 | `alamo_game --list-video-options --json` lists each profile key, group, kind, default and levels in file order, then the quality presets. Defaults and level values are profile strings. A detail level's `from` is its inclusive threshold. A preset writes its value to every detail row. | Command Center (`video.rs`), with the recorded document for older games |
| `alamo.effect_audit` | 1 | `alamo_effect_audit --json` | tools |
| `alamo.mod_audit` | 1 | `tools/modaudit/run_audit.py` ("Audit") | a reader; `audit.md` beside it is its summary |
| `alamo.run_coverage` | 1 | `alamo_headless --skirmish-ai ... --audit-out FILE`, `--economy --galactic-ai ... --audit-out FILE` or `--sweep ... --audit-out FILE` (`alamo/core/run_coverage.hpp`, its own writer; "Run coverage") | tools |
| `alamo.skirmish` | 1 | `alamo_headless --skirmish-ai ... --skirmish-result FILE` writes counters, Lua diagnostics and fielded units. `battle` is null until settlement and `battle.winner` is null without a winner. `--expect-battle-end` adds `ended`. | `tools/skirmish_result.py` for outcome sweeps and the mod corpus |
| `alamo.sweep` | 4 | `alamo_headless --sweep space\|land\|synthetic\|story\|story-synthetic\|galactic\|perception [--sweep-scripts] --sweep-out FILE` (`headless/sweep_run.cpp`, `sweep_story.cpp`; "Directed sweep") | the audit's `sweep` family |

### The mod picker

`alamo_game`'s main menu has a **Mods** button (dialog `IDD_PORT_MODS_DIALOG`; host `engine/apps/game/app/app_mods.cpp`,
data side `alamo/game/mod_picker.hpp`), shown in live play only. Rows are "Base game (no mod)" and the catalog's rows;
the label is the `modinfo.json` name (else the folder name) and the running mod's row says "(running)". Selecting a row
resolves its stack and runs `check_mod_data` on a worker thread, one at a time, without the runtime DXC compile; the
pane shows the stack, its errors and warnings, the grade badge, the base-EaW refusal or guess, load counts, missing
files, Lua and shader findings, the submod hint, a line per mod with no text in the game's language
(`ui::retail_language_for_langid`), and the launch arguments. **Launch** restarts the executable with its mod arguments
replaced by the row's launch list (a likely submod stacked on its parent); a refused base-EaW mod has no Launch.
The check stays in this process rather than an `alamo_mod_check --json` child process: docs/DECISIONS.md "Mod picker
load report stays in-process".

## Port rules that apply only when a mod layer is loaded

Each is keyed on "a mod layer is loaded" (`vfs::has_mod_layer`), never on which mod. With no mod loaded the port
behaves as base FoC. Add a row in the same change that adds such a rule.

| Rule | Where | Why |
|---|---|---|
| The skirmish buy list also requires a type to be named in some type's `Tactical_Buildable_Objects_Multiplayer` (`SkirmishBuyOptions::multiplayer_list_only`) | `engine/apps/game/rules/skirmish_rules.cpp`, set in `app_screens.cpp` | Mods list option, marker and layer types as buildable; this interim rule drops them |
| The skirmish buy screen is skipped: the slots start with the mod's default forces | `app_screens.cpp` (`App::open_buy_units`) | The buy screen is a vanilla-only port feature (the buy screen entry of docs/DECISIONS.md); retail and Thrawn's Revenge have none |

Both rules are in `alamo_game`'s front end; no headless run reaches them, so the vanilla-as-mod check below sees neither.

## Compatibility target

The goal is near-full compatibility with Forces of Corruption mods: a mod that uses the original's data mechanisms
(XML, Lua 5.0 scripts, MEG and asset formats, effects, maps, text, video) loads, looks, sounds and plays in the port as
in retail. Where it does not, the port says why and names the mechanism, and the gap is fixed once as a general
mechanism. Compatibility is measured, not assumed: a grade per mod and stack over the installed corpus, and a coverage
ledger per mechanism.

### The plays checklist

A mod plays when all of these hold:

1. **Load.** `alamo_mod_check` reports no errors; every warning is retail-equivalent or a filed gap.
2. **Front end.** `alamo_game` reaches the mod's main menu, skirmish staging and campaign selection; the hidden smokes
   (`alamo_game --smoke skirmish|campaign --hidden --audio null <mod args>`) reach a running skirmish and campaign.
3. **Skirmish.** A space and a land skirmish on the mod's maps run 3000 ticks AI against AI in `alamo_headless` with AI
   orders and decisions and no port-caused Lua error.
4. **Galactic conquest.** Every campaign the menus offer starts (menu-only entries excepted); one runs 9000 ticks with
   `--story --scoring --object-scripts` with AI decisions and orders and no port-caused Lua error.
5. **Story.** A story campaign reaches its first story events.
6. **Stable and deterministic.** No crash or hang; the same mod and command line give the same per-tick CRC on every
   worker count; the base-FoC goldens do not move.

Speed is not in the checklist while tier-3 work is paused; a mod too slow to play is filed.

### What may still fail

- What retail also rejects or fails on: copied 32-bit Lua bytecode, a script with a UTF-8 BOM, an error in the mod's
  own script, a listed file the mod does not ship.
- What is out of scope for every mod: multiplayer, the original game's save files, matching retail's crashes or hangs.
- Mods that patch the executable or load native code instead of data.
- Mods made for base Empire at War only (refused, see "Base-EaW mods").

Anything else a mod needs is a port gap.

### Compatibility grades

One grade per mod and per stack; each includes the ones below it. The rules live once in `tools/modcorpus/grade.py`.

| Grade | Name | Meaning |
|---|---|---|
| G0 | Refused | The load report has errors (data does not load, base-EaW mod, stack cycle, check error) or the check failed. Only allowed reasons: out of scope, or data retail cannot play either |
| G1 | Loads | 0 errors |
| G2 | Runs | Space and land skirmish (3000 ticks, workers 0 and 4, CRC logs equal) and one galactic campaign (9000 ticks): exit 0, no timeout, AI orders and decisions, no Lua error beyond documented retail ones. A mod with no map of a kind has that run "n/a" |
| G3 | Plays | G2, the hidden smokes pass, and the report's `grade.g3_static` holds: no honour gap, binding gap, missing reward or token, asset reject or unconfirmed salvage in the mod's own content |
| G4 | Matches | G3, and retail differential checks agree (tier-1 rules exact, tier-2 metrics within the distribution): the mod's parity harness scenario passes against that mod's retail probe runs. Given only by a sweep with the opt-in `parity` stage |

What lowers a grade: an error gives G0; an honour gap, `asset_rejected`, `binding_unconsumed`, `reward_missing` or
`token_missing` in content the mod uses keeps it below G3; a retail-equivalent finding never lowers it. The load report
supplies G0 / G1 and the static G3 part; the corpus runner adds the runs (G2), smokes (G3) and parity (G4). A sweep
that skipped runs gives at most G1, one that skipped smokes at most G2, one without the `parity` stage at most G3.
`tools/modcorpus/corpus.json` may list per-setup accepted blockers (a regex with a `why` and a reference) that are
retail-equivalent or by the mod's design; they are reported under `accepted` and do not lower the grade. A parity
blocker is never accepted: G4 is the retail agreement itself.

G4 comes from the corpus runner's `parity` stage (`--stages check,runs,smokes,parity`). For a setup that is G3 without
it and has a `parity_scenario` in `corpus.json`, the stage runs `tools/parity/parity_harness.py run --scenario <id>`
with the mod's mount as `--port-arg` and the retail runs from `--parity-refs` (default `ALAMO_Q2_TRACES`). Exit 0 gives
G4. Anything else keeps the setup at G3 with the reason as its blocker: metrics out of tolerance, the scenario's retail
references missing (exit 77), or no scenario. Each reference mod has one scenario, a space skirmish on its corpus
space map: `tr_space`, `fotr_space`, `remake_space` and `aol_space` (#704). The harness mounts the scenario's mod
(`STEAMMOD=<id>`) unless the corpus runner passes the setup's own mount. Their retail runs come from
`tools/parity/mod_refs.py` (#703): `plan` prints the legacy probe kit's command for one run, with the mod mounted and the
menus set by hand; `run` repeats it and writes `add_refs.cmd`, which records the complete runs on the scenario. Until
those runs are recorded, the scenarios skip (exit 77). `parity_harness.py run --port-only --seeds N --scenario <id>`
runs the port side alone and needs no retail runs. It checks that every seed finishes and that both slot factions report
every metric family. It also checks that the first seed's final CRC matches the same seed run with `--workers 1`. It
reports each metric's spread over the seeds. The harness reads the slot factions from the trace's own human and AI
flags, so a mod's factions are reported under the names the scenario gives them (Age of Legends: `New_Republic` and
`Galactic_Empire`, set with the scenario's `ai`).

### Reference set

The mods that must reach G4: Thrawn's Revenge (1125571106: largest, heavy Lua framework), Fall of the Republic
(1976399102: same framework, other content), EAW-Remake 5.0 (3689306867: total conversion replacing base MEGs, own
effects), and Star Wars: Age of Legends (1463042552: mostly loose XML, own root tags, planet variants). A submod is
checked with its parent; a second copy of a mod is not a separate entry. The fixture mod keeps the agnostic route
covered in ctest without game data; it does not replace the set.

## The compatibility system

Not a new module but a set of contracts and generated ledgers across the existing ones, plus three parts: the mod
catalog (`engine/vfs`), the issue record (`engine/core/include/alamo/core/compat_issue.hpp`) and the corpus runner
(`tools/modcorpus/`). Every finding flows through one record type into the load report, the picker and the corpus.

### Principles of the compatibility system

These add to the agnostic-loading rule:

- **Retail is the oracle.** Every behaviour a mod can reach is settled by a `docs/re` spec or a probe kit, never by
  guessing. A port choice where retail is unknown is marked `[port]`.
- **Nothing silent.** Every case where the port does less than retail is a recorded issue with a kind, a source file,
  a layer and a detail. An issue that does not reach the load report is a bug.
- **Coverage is a number, kept by tools.** Each mechanism has a ledger generated from the code and `docs/re`, never
  typed by hand, and a lint keeps it true.
- **Tolerant at run time, strict in tools.** Run-time parsers salvage what retail would survive and record an issue;
  `formats_validate` and `alamo_mod_check --strict` report every inconsistency.
- **No port limit below retail** (see "Limits policy").
- **Do not copy retail's failures, but report them.** Where retail crashes or hangs on a mod's data, the port may stop
  the script or skip the object, reported, with the outcome for a correct mod unchanged. Where retail rejects data
  (BOM scripts, 32-bit bytecode, an undefined function), the port rejects it the same way, so a mod tested in the port
  does not break in retail.
- **Determinism holds for mod data**: every salvage and fallback is a pure function of the bytes and the command line.

### Tag ledger and value semantics

**Values.** XML readers convert by retail's type codes (`engine/data/include/alamo/data/xml_values.hpp`;
`docs/re/xml_field_tables.md` "Type codes"): booleans are true for `1` or a first character `Y` / `T` (any case);
integers and floats are C prefix parses with trailing junk ignored; enums match case-insensitively (unknown: field
unchanged); masks and lists split on space, comma, tab, CR / LF (masks also `|`), unknown type names dropped later;
`TBD` and empty are skipped; duplicate tags follow retail's rule for the class. Element tags carry no behaviour: planets
are any type with the `PLANET` behaviour, galactic roles come from behaviours and categories. An XML file with more
than one root element is read or reported (`xml_extra_root`), never silently truncated. Tags no retail table lists
(`Autoresolve_Health`, `DPS_is`, ...) are retail-equivalent: the binary does not read them either.

**Ledger.** `engine/objects/generated/tag_ledger.inc`, generated by `engine/objects/tools/gen_tag_ledger.py` (human
view with consumer counts in `build/tag-ledger.md`), has one row per (class, tag) of retail's descriptor tables with its
type code, state (`unread`, `stored`, `consumed`, `verified`, or settled as retail-unused / out of scope), spec, use
counts and tier. Reads go through typed accessors so the generator finds consumers; `// ledger: consumes <Tag>` is only
for indirect reads. `tools/lint/check_tag_ledger.py` checks that the ledger matches the code and fails a tag moving
from `consumed` back to `stored`. The load report's `honour_gaps` lists the `unread` / `stored` tags a mod actually sets
to a non-default value. Tags base FoC uses but the port ignores are base-FoC parity bugs first.

### Out-of-scope tag-ledger rows

A third settled table, `OUT_OF_SCOPE` in `gen_tag_ledger.py` beside `RETAIL_UNUSED`: its rows get state
`out_of_scope` and are not honour gaps (`alamo_mod_check` does not count them). Each row names one reason, and
`check_tag_ledger.py` checks the reason is one of these, that nothing in the engine reads the row, and that it is not
also retail-unused:

- **multiplayer**: online-only and MP-only data. A `_MP` row a skirmish or single-player game reads
  (`Override_Bounty_MP`, `Create_Player_In_Multiplayer_Games`, `Campaign.Is_Multiplayer`, ...) is not out of scope.
- **hardware detection**: `HardwareConfiguration` fields; the port uses its own Video options.
- **graphic detail levels**: `GraphicDetailLevel` presets; the renderer has its own settings.
- **debug keys**: debug hot keys and debug displays.
- **localised splash / credits**: per-language splash screens and `Localized_*` overlays (the credits logos are read
  since #458).

### Limits policy

No fixed size in `engine/` sim code may be smaller than retail's. Every integer `constexpr` / `#define` whose name says
it bounds something carries one tag, checked by `tools/lint/check_limits.py` (ctest `alamo_core_limits_lint`):

| Tag | Meaning |
|---|---|
| `// limit: retail <docs/re section / address>` | A size retail has; the citation is required |
| `// limit: data <where>` | Read from data (GameConstants, the type); the constant is a default |
| `// limit: dynamic <why>` | The container grows with the data |
| `// limit: guard <what>` | A sanity bound far above any real data; records `limit_hit` and refuses, never clamps silently |

Deliberate exceptions (a guard that clamps; #143): `kRocketArcMaxDepth` (12, `tactical/combat/rocket.hpp`) stops the
rocket arc subdivision at 2^12 − 1 midpoints. Refusing would leave the rocket without a flight path; the cap only bounds a
recursion that a degenerate radius / threshold pair would not end (retail's never ends on a NaN dot), and the arc it
gives is deterministic.

Retail has no player cap, so per-player state is sized from the session; `sim::kMaxPlayers` = 256 is a guard (the sim's
player ids are `uint8_t`) and `alamo_mod_check` reports `limit_hit` past it. AI level maxima and fleet distance are read
from GameConstants. Squadrons use retail's `Squadron_Units` lists and prices for base FoC and mods. Conformance mods:
`engine/apps/game/testdata/conformance/limits/`.

### Binding effect ledger

All retail Lua bindings exist; the question is whether each has an effect. `engine/lua/tools/gen_bindings.py` derives
an effect state per binding from the code (`engine/lua/include/alamo/lua/bindings.hpp`):

| State | Meaning |
|---|---|
| `full` | Does what retail does (spec cited) |
| `recorded` | Appends a presentation request; its consumer is named |
| `noop-retail` | A no-op in retail too |
| `noop-gap` | A no-op where retail acts |
| `partial` | Some arguments or paths missing |

A test asserts that every `recorded` binding has a consumer in `alamo_game` (an allowed exception says it is
headless-invisible), and the list of gaps may only shrink. The report's `bindings.unconsumed` lists calls a mod makes
to `recorded`-without-consumer, `noop-gap` or `partial` bindings.

Each row also carries its call shape, for the audit's call shapes: the argument counts the port accepts, the highest
argument it reads and whether it returns a value, found from the implementing function and the `Call&` helpers it passes
its call to (an `if` that tests only the count and starts with a script error, a warning or `return 0` rejects the
counts it holds for); a count check that comes from a table or a macro is stated by an annotation `// binding-args:
<Name or Class.Name> <min> <max or any>`. Retail's range comes from the count messages of `docs/re/lua_api.json`'s
`arg_contract` ("Expected 2, got %d", "Expected 1 or 2", "at least 3"), or from an entry's `arg_count` {`min`, `max`
(null: no bound), `check`} where the count test was read in the decompile because the message is stale ("Expected 8
parameters" over a test `count < 8`). Retail's return count is each entry's `returns` in `docs/re/lua_api.json`: the
values the implementing function's fullest path pushes into its result table, read from the decompile by
`engine/lua/tools/gen_retail_returns.py --export DIR` (its docstring states the rules; `--selftest` runs in the
synthetic suite), or `null` with `returns_note` saying why it is not recovered (no implementing function, or a returned
value the reading does not follow). A verified override can raise the count. For `Withdraw_Units`, `returns_note`
records why tactical task forces return one boolean even though the base method returns nothing.
`gen_bindings.py` refuses an entry with neither, so the table and the binding
ledger stay in step (`BindingInfo::retail_returns`, 127 = unknown). `alamo_lua_binding_arity_tests` (synthetic suite)
asserts that every implemented binding with a retail count has the same range in the port or an entry in an
allowed-difference list that may only shrink (empty since #1710 gave the port retail's count checks). It also checks
that traced bindings return no values when retail returns none. `tools/lint/check_tag_ledger.py` keeps the table
in step with the code.

### Story ledger

Story event and reward types have the same kind of table (`retail_story_rewards()` in
`engine/apps/sim/include/alamo/sim/story_rewards.hpp`, `story_event_types()` in
`engine/lua/include/alamo/lua/story_events.hpp`), including a row for every name of retail's reward enum. A reward
name not in retail's enum is skipped and reported retail-equivalent (retail ignores it too); a retail reward the port
lacks is `reward_missing`; an event type dispatched with a documented gap is listed in `story.events_partial`.

### AI token coverage

Perception token handlers register their paths at start-up (`engine/ai/include/alamo/ai/galactic_ai_tokens.hpp`), so
coverage is what the code evaluates, and a test checks the registry and the handlers agree. The report's
`ai.token_coverage` parses every perception equation the mod's AI data defines and lists the leaves the resolver of
that equation's mode does not evaluate. Retail fails a whole equation on an unknown leaf, so a missing leaf silently
turns an AI decision into nil; this report is the only place it shows (`token_missing`). `Variable_Target.Location.Force`
fails the equation in retail too: retail registers `Force` only on the unit and player evaluators, not on the location
evaluators (TacticalLocation 0x72ef80, LandLocation 0x6d5b70). The report lists it as a retail-equivalent
`unregistered_token`, not as `token_missing` (#692).

### Fault containment and the no-abort rule

- **Issue records.** `alamo::CompatIssue` (kind, severity, `retail_equivalent`, subject, source, layer, count, detail)
  is the one record type for every finding. The sink de-duplicates by (kind, subject, source) and counts repeats; it
  is thread-safe and merges in a fixed order. It is diagnostics only: sim logic never reads it and it never enters the
  CRC.
- **No abort.** Data, asset and script errors never abort the process; Lua panics, state-creation failures and
  wrong-thread asserts stay because they are programming errors. A sim invariant broken by data (an object without a
  required behaviour, a null hardpoint target) skips the object or command and records an issue, identically on every
  worker count.
- **Runaway scripts.** [port] `LuaVmOptions::script_budget` caps the Lua instructions of one resume of a script thread
  (or one host call), far above any normal script. Retail hangs on a script that never yields; the port stops it and
  reports `script_runaway`. The budget is a pure count, so it is deterministic.
- **Fuzzing.** `tools/fuzz` (`alamo_fuzz_smoke`, a `slow`-labelled ctest entry) covers the formats a mod ships: TED
  maps, DAT text, MTD atlases, `GUIDialogs.rc`, animation clips, particle data, Lua chunks (loaded, not run), WAV and MP3,
  Bink headers, ALO models, MEG archives, textures (DDS, TGA, BMP, PNG) and XML, plus save files, which players share.
  Each target runs a fixed number of mutated inputs (`tools/fuzz/CMakeLists.txt`), the same ones on every machine; the
  nightly AddressSanitizer build runs more. Run the program by hand with `ALAMO_FOC_DATA` set to add seeds from the game
  and the installed Workshop mods.

### Asset salvage and GUI fallback

Broken mod art matches retail: where retail still draws a defective file the port salvages and draws it, where retail
shows nothing the port shows nothing, and either way it reports it. Each salvage rule is settled against retail with a
probe kit. Run-time decoders salvage (an ALA block shorter than declared repeats the last pose, a broken collision tree
is dropped, a mesh without its info chunk gets defaults, a chunk overrunning its parent is truncated) and record
`asset_salvaged` with the rule; tools stay strict. Texture formats retail's D3D9 samples (bump formats, BC4 / BC5,
16-bit and float, P8, colour-mapped TGA) are converted on load to values D3D9 gave; a DX10-header DDS, which retail's
d3dx9 cannot read, is refused the same way. Retail plays Bink 1 and Bink 2; the port plays Bink 1 only and skips a
Bink 2 movie with a reason (an honour gap, `engine/video/include/alamo/video/bink_header.hpp`). A DAT text file with one bad record
keeps the entries before it (`text_salvaged`). When a mod's GUI file fails to load, the next layer's copy is read
(`Vfs::read_nth`) and `gui_fallback` is recorded. The report's `assets` section decodes every model, particle,
animation, texture, map, sound and movie a mod layer serves with the runtime decoders; a rejection retail shares never
blocks G3.

### Compatibility corpus and its runner

- **Corpus**: every installed workshop mod and its local `Mods\` submods, with their stacks; no extra subscriptions. A
  mod installed later joins automatically. Mods not installed are listed in `corpus.json` as not installed and are not
  graded. The target is G3 on every installed setup, lower only for retail-equivalent or out-of-scope reasons, and G4
  on the reference set.
- **Conformance mods**: small generated mods, one per mechanism, under `engine/apps/game/testdata/conformance/`
  (`stacks`, `limits`, `values`; the `StackTop` stack covers the three-level submod shape). They run in ctest, so a
  regression shows in every build, not only in a sweep.
- **Runner**: `tools/modcorpus/run_corpus.py` (Python, standard library, `-I`) discovers setups through
  `alamo_mod_check --list-mods`, and per setup (cached while the content hash and build are unchanged) runs the load
  report, the space and land skirmishes on workers 0 and 4 with `--compare`, one galactic campaign, and the hidden
  smokes (`--stages check,runs,smokes`; `--asan` adds sanitizer runs; the opt-in `parity` stage adds the G4 check).
  Results go to `logs/modcorpus/<date>/`. Every normal run is given `--audit-out` and leaves its run coverage document
  (`<run>.coverage.json`, "Run coverage") in the setup's folder; a cached result keeps a copy beside it in `cache\`,
  copies it into the new day's folder on a hit, and counts as a miss when the copy is gone. It exits non-zero when a grade drops against the baseline and names the first
  new blocker. `--list` prints the detected set.

### Audit

The load report proves existence: every tag has a reader, every script call a binding. The audit (#1662) looks for
places where the port may still differ from retail in meaning, without a retail run. Its findings are leads for a
reader, ranked; they are never errors or warnings and never part of a grade.

`python -I tools/modaudit/run_audit.py --setup <corpus key>` (or the mod arguments, `MODPATH=` / `STEAMMOD=`) runs
`alamo_mod_check` on the setup and writes `build/modaudit/<name>/audit.json` (`alamo.mod_audit`: `name`, `game`,
`args`, `mods`, `finding_count`, `subject_count`, `settled_count`, `stale_verdicts`, `check_errors`, `families`
[{`family`, `title`, `measured`, `summary`, `subject_count`, `findings` [{`weight`, `file`, `line`, `kind`, `text`,
`count`, `subjects`, `settled`, ...}], `settled`}]) and `audit.md`, beside the load report it read. `<name>` is
`--name`, the setup's corpus name or the first mounted mod's. A family whose input is missing has `measured: false`,
never an empty list that reads as "nothing found". `--report FILE` audits an existing load report.

**Correlated leads.** The top of `audit.md` and `correlated_leads` in `audit.json` show subjects shared by
at least two sources. Names and paths are case-insensitive. Sources include ranked findings, runtime telemetry when available, honour gaps,
unconsumed bindings, missing rewards, partial events and missing AI tokens. The strongest finding per source
contributes its weight. Live counts add one point per doubling, starting with the first hit. For a tag the
count uses creations of its census example types as a proxy. Check file matches manually when a file defines several types.

**Compare audits.** Add `--diff previous/audit.json` to an audit, or `--diff previous/corpus.json` to `--all`.
For saved reports use `run_audit.py --report current/corpus.json --diff previous/corpus.json --out build/delta`
(the same works for two audit files). `diff.json` (`alamo.mod_audit_diff` version 1) and `diff.md` list new and
resolved family/kind/subject signatures, changes in reached and total counts per kind, measured sweep shifts
including passing values, and newly stale ledger entries. Only paired successful setups and common measurements
are compared. When both documents include `sweep_scope`, the comparison skips resolutions for omitted cases
and requires a full rerun to confirm that a grouped sweep error disappeared. Old corpus files carry signatures only. The Markdown view shows up to 40 entries per section.
Differences a restarted sweep or another `--sweep-batch` can explain are in `not_comparable`, each with its `change`
(`new`, `resolved` or `shift`), and never among the new findings, resolutions and shifts ("Restarted sweeps").

| Family | Source | Finding |
|---|---|---|
| `quirk_comments` | The load report's `audit.quirk_comments` (`mod_check_quirks.cpp`) | A comment in the mod's own XML or Lua (loose, or in a MEG the mod mounts; only the copy the game reads) that describes engine behaviour the mod relies on |
| `value_census` | The load report's `audit.value_census` (`mod_check_values.cpp`) | A field in the mod's object types or other XML databases with values or tokens outside base-game usage |
| `reader_sites` | The load report's `audit.tags_set`, `docs/re/field_reader_sites.tsv`, the port's consumer sites | A tag the mod sets whose retail readers and the port's disagree |
| `call_shapes` | The load report's `audit.call_shapes` (`mod_check_call_shapes.cpp`) | A call of an engine binding in the mod's own Lua whose argument count, literal type, `.` / `:` or use of the value conflicts with the port or retail contract |
| `run_coverage` | The load report's `audit.run_inventory` (`mod_check_inventory.cpp`), the `alamo.run_coverage` documents of the corpus runs and the directed sweeps | The mod's own content no run reached: a script never loaded, a function or a run of code lines never executed, a binding the scripts call never called, a unit type never fielded, a projectile never spawned, an ability never used (switched on, a targeted one issued or applied, or its effect on), a hardpoint never fired, a story event never fired |
| `runtime_telemetry` | Coverage documents and standalone sweeps | Live compatibility issues and rejected operations, ranked by severity and number of occurrences |
| `sweep` | The `alamo.sweep` documents of a directed sweep (`--sweep FILE\|DIR`; `--setup`: `*.sweep.json` in the setup's newest corpus folder that has one) | A unit type that failed an invariant of the sweep; an object-script error the scripted-object sweep raised, once per distinct text with the scripts and types that raised it; a story sweep's Lua and reward errors, campaigns whose story did not start and the events it could not drive ("Directed sweep") |

**Order and grouping** (#1860). `audit.json` and `audit.md` list the families in the order of the table above, read
bottom up: the families that run the mod first, the directed sweep (`sweep`), `runtime_telemetry` and `run_coverage`, then the static ones,
`call_shapes`, `value_census`, `reader_sites` and `quirk_comments`, by how often their findings have been the port's
bug (on Thrawn's Revenge, 2026-12-17, the one port bug came from the sweep, and no static finding was one). Within a
family findings are ranked by `weight`, 1 to 5, set per kind in the family's paragraph below. Within the sweep the
tiers lead whatever the weight: Lua and load errors (`lua`, the object-script errors of a swept unit type, and
`script`) first, then a type that crashed, threw, was not created or left the map, then the other invariants, each
tier by weight, then the larger group. Findings of one family that share a root-cause signature become one finding:
the heaviest stands where it ranked, with `count` (the findings it stands for; 1 alone) and `subjects` (what each
names: its type or binding, else its file and line; a sweep `script` finding its types), and when `count` is above 1
its text ends with the count and the first 8 subjects. The signatures: the same error text with addresses folded,
without the script and stage that raised it (a sweep's Lua and load errors, the error message of any other failed
invariant that has one); the same binding, kind and retail result (`call_shapes`); the runs of code lines one function
of one file never ran (`run_coverage`; same-named functions of different scripts stay apart); the same comment text and
kind (`quirk_comments`); the same (class, tag) (`value_census`, `reader_sites`, already one finding each). A swept
type with Lua errors and other failed invariants gives one finding per Lua error (weighted by its stage, as a `script`
finding is) and one for the rest. `subject_count` sums `count` (the findings before grouping); `audit.md` shows it beside a family's count when
the two differ.

**Settled verdicts** (#1868). `tools/modaudit/settled.json` (`alamo.audit_settled` version 1, `entries`) records
findings someone has checked against the port and docs/re, so no audit of any mod ranks them again. An entry:
`family`, `kind` (optional: any kind), `subject`, `match` (`exact`, the default, or `contains`), `verdict`
(`matches_retail`, `mod_side` or `port_bug`), `issue` (a port bug's issue number, and only a port bug's), `evidence`
(an RVA, a docs/re section, a file and line: why the verdict holds), `types` (optional: the entry settles a finding only when it names no other type, for an error text many scripts can raise), `date` and `setups` (the corpus keys the verdict
was reached on). The subject is compared, case ignored, with the finding's (class, tag) as `Class.Tag` (`value_census`,
`reader_sites`), its binding (`call_shapes`), the unreached content's name (`run_coverage`), its error text, else its
type (`sweep`), or its comment text (`quirk_comments`, as the mod wrote it: without a group's count or the unloaded
prefix); `contains` matches a part of it, spacing folded, for error and comment text. A `matches_retail` or `port_bug`
verdict is about the port and applies to every mod; a `mod_side` verdict is about the mods it was reached on and
settles findings only in the audit of a setup it names. A finding a `matches_retail` or `mod_side` entry matches leaves
the ranked list for its family's
`settled` list and the "Settled" section at the end of `audit.md`, with the entry's verdict, date and evidence. A
`port_bug` finding keeps its rank and gains "(port bug #N)". An entry that names the audited setup (`--setup`) in
`setups` and matches no finding of a family the audit measured is listed in `stale_verdicts` and "Stale ledger
entries": the cause is gone (the bug is fixed, the mod changed) or the entry needs updating. Add an entry when a
finding has been checked and the check would hold for any mod that sets the same thing; leave it out while a verdict
needs a retail run. A malformed entry stops the audit (exit 2) naming it; `run_audit.py --selftest` loads the ledger.
The seed is the Thrawn's Revenge review of 2026-12-17 (#1857).

**Corpus mode** (#1870). `python -I tools/modaudit/run_audit.py --all` audits every installed setup with data, as the
corpus runner discovers them (`alamo_mod_check --list-mods`), each as `--setup` would (its run coverage and sweep
documents from its newest folder under `--corpus-root`, the ledger applied, stale entries of that setup listed), into
`build/modaudit/<name>/` (`--out` changes the root), then writes `corpus.json` (`alamo.mod_audit_corpus` version 1:
`setups` [{`key`, `name`, `status` (`ok` or `failed`), `finding_count`, `settled_count`, `stale`, or `why`}],
`signatures` [{`family`, `kind`, `subject`, `weight` (the heaviest), `findings`, `setups`, `example`}]) and
`corpus.md`. A signature is the family, the kind and the ledger's subject of a ranked finding (settled ones are left
out); the signatures several setups share come first, by how many, then the family order above, the weight and the
number of findings: a behaviour many mods rely on is a stronger lead than one mod's oddity. A setup whose audit fails
(no load report, an unreadable document) is listed under "Audits that failed" with the reason and keeps no audit of an
earlier run, and the others go on; a malformed ledger or a failed mod list stops the run (exit 2) before any setup.

**Quirk comments.** Comments are read from the raw bytes: XML comments, Lua block comments and runs of Lua line
comments that each start their line, on consecutive lines (one comment). A comment is reported once, under the first phrase of the family's table
it contains on word boundaries, so `hack` does not match `shack`. The table lists the kinds heaviest first, and the
audit ranks them in the same order: `engine` ("engine bug", "in the engine", "vanilla bug"), `workaround`,
`hardcoded`, `failure` (crash, desync, "does not work", "buggy"), `constraint` ("must be", "do not change", "or the
game ..."). Phrases that match most comments in real mods are left out ("bug", "the engine", "must have"). An XML comment whose text starts with `<` is
commented-out markup and is skipped. A comment found anywhere in the base game's XML or Lua is skipped even if the
mod renamed the file. `line` is the line of the phrase. `context` gives the enclosing XML tag, an adjacent engine
binding or the enclosing Lua function when identifiable. Within a kind, comments with context rank first. API documentation
is skipped: a Lua comment with an EmmyLua annotation (`@param`, `@return`, `@public`, `@class`, `@field`, `@type`, ...,
and the `@since` of the base game's own doc comments) is a description of a function for an editor, doc text around the
annotations included. So are definition stubs: a Lua file outside every script root (the game never loads it, like the
`eaw-*-emmyluadoc.lua` files some mods ship in `Data\Scripts`), and one the mod adds whose code only declares empty
functions (`function A.b(x) end`), empty tables (`A = {}`) and at most a final `return A` (a base script the mod empties
this way is still the game's, and its notes are scanned). `run_audit.py` ranks a comment in a script nothing loads below
every comment in a loaded file (`loaded: false`, a tenth of its weight). This includes the load report's
`lua.unused_scripts` and orphan scripts from the inventory graph, unless runtime coverage shows the script ran.

**Value census.** Compare object types and all 17 other databases in `xml_databases()` with the same fields in a
separate base-game mount. Even when a mod replaces a whole file, the comparison uses the original base copy.
The census visits leaf values from the mod's winning files (loose or in a MEG), plus the child names of
`Abilities`. The class is the descriptor owner in `docs/re/xml_field_tables.md`, such as `GameObjectType`,
`GameConstants`, `HardPoint` or `Unit_Ability`. Fields with named readers outside the tables, including
`Unit_Ability.Type` and the `SpeechEvent` fields, are compared as text. The census skips ledger states
`retail_unused`, `out_of_scope` and `misfiled` and ignores defaults for tags absent from the base game.
Each (class, tag, kind) has its own `values` count, example, entry name, file and line. A token lead can accompany
a list length or shape lead for the same value.

`class` groups the values and their base counterparts by descriptor row. An XML class without a row of its own for a
tag shares another owner's, `GameObjectType`'s first, so `class` need not be the ability that holds the example.
`element` is the XML element that does: the ability anywhere below `Abilities`, else the direct parent (for a type's
own field, the type's element such as `SpaceUnit`). The text shows it as `in <Force_Whirlwind_Ability>` when it differs
from `class`. `values` counts every element sharing the row (#2534). Signatures, settled verdicts and the shared
baseline IDs use `class` and `tag` only, so reports from before the key compare as before.

| Kind | The mod's value |
|---|---|
| `base_unused` | sets a tag the base game never sets |
| `base_unused_token` | uses a recognised behaviour, ability, enum, flag or base damage/armour token absent from that field in base FoC. Each value counts once and the example names its first new token |
| `overflow` | a number outside what retail's converter for the type code holds (`int8`, `int32`, the 0..100 clamp, `float`, the 0..1 clamp: `objects::Conv`) and outside the base range |
| `shape` | a value shape the base game never writes for the tag: number, numbers, name, names or text (a list where the base has one name, text where it has a number); one number or name where the base writes lists is a list of one |
| `sign` | a negative number where the base game has none, or a positive one where it has none |
| `zero` | zero where the base game never writes zero |
| `list_length` | more list tokens than any base value (`factor` = mod / base) |
| `range` | a number outside the base range, on the same side of zero; `factor` (> 1) = the larger magnitude of the value and the bound it passes over the smaller (3000 over a 100..300 range: 10; 10 under it: 10) |

Shape and length comparisons need two base values. Numeric ranges also need two, except for singleton
`GameConstants` fields, where the one value is the baseline. A boolean tag is only checked for `base_unused`.
`alamo_mod_check --corpus-cache DIR` reuses the base summary across runs. Its key covers the field schema, XML
lists and resolved file bytes. A missing or damaged summary triggers a fresh scan. `run_audit.py --all` shares
this cache in the output root's `.cache` folder. `run_audit.py` ranks a `base_unused` tag the port consumes (ledger
`consumed` or `verified`) first, then `overflow` and `base_unused_token`, then `shape` and `sign`, then the
other kinds by `factor`, and a `base_unused` tag the port does not consume last.

**Reader sites.** `audit.tags_set` lists every ledger tag the mod's own files set to a value other than the class
default (`class`, `tag`, ledger `state`, `uses`, `entries`, `first_file`: the same walk as the honour gaps).
`docs/re/field_reader_sites.tsv` lists, per descriptor row, the retail functions that read the field, found by its
member offset in the Ghidra disassembly; `engine/objects/tools/gen_reader_sites.py` generates it where the export is
(`--export DIR`) and defines its columns and confidence (`H`: a direct GameConstants global or
another unique offset of at least 0x400 for that class through the same register in that function, ahead of other classes; `M`: an offset of 0x1000 or more alone; `L`). `readers` counts only the
`H` functions, the ones that act on the field; `M` and `L` are listed, not counted. Parser, constructor and copy
functions (touching very many offsets, or most of a small class's) and vtable calls are left out, and so are two more
kinds, listed at the table's end as `# excluded <rva> <reason>` so the exclusions can be reviewed: a **wide** function,
which touches 6 or more attributable offsets of 2 or more classes (one function acting on one class touches that class's
fields; offsets of several classes at that breadth are displacements of a larger unrelated structure that happen to
match: UI, dump and tooltip functions, such as the galactic tooltip builder 0x2e0c20), and a **UI** function, whose RVA
the port's sources cite in more UI files (`engine/ui`, `engine/apps/game/app`, and the game's HUD, panel, presentation,
tooltip and menu files) than other engine files. Stack and frame spills, incompatible widths and scalar floating-point
operations on references are excluded. A shared offset or one below 0x100 needs high-confidence evidence.
The scan matches GameConstants at resolved addresses relative to 0x140b15800. Helpers given a field address
can hide reads. The table marks when absence counts (a scalar of a class the scan sees well). Port sites are
distinct source lines from the tag ledger scan, counting inferred concatenations once per file. Kinds, heaviest first: `re_conflict` (settled retail-unused, yet
H readers: recheck the docs/re answer), `retail_reads_more` (consumed or verified in the port, and at least 3 retail `H` readers
and twice the port's consumer sites: an effect the port may be missing), `port_reads_unread` (consumed or verified in
the port; no retail reader of any confidence or address taken, where absence counts: an effect retail may not
have), `gap_retail_unread` (an honour gap with no retail reader by the same test). A stored or unread tag that retail
reads is the honour gaps' business, not repeated here. A finding names the mod's first setting file, with no line. The
table's header counts the attributable rows; `gen_reader_sites.py --check` (synthetic suite) fails when the table no
longer matches the descriptor rows or `Ignore_For_Reoptimization` (0x22d8, retail-unused in `docs/re/unused_fields.md`)
gains a reader. The fixture runs against the hand-made `tools/modaudit/testdata/reader_sites_fixture.tsv` with pinned
port consumer sites, never the retail table.

**Call shapes.** `audit.call_shapes` (`mod_check_call_shapes.cpp`) reads every call the mod's own scripts (the copy
the game reads, under a script root, so an EmmyLua stub in `Data\Scripts` itself does not count) make of an implemented
engine binding, from the Lua static scan: the arguments written (the string and table call forms pass one; a last
argument that is a call or `...` contributes zero to the minimum count), `.` or `:` (a `:` call passes
the receiver as argument 1, in retail and in the port alike: retail's methods take dot calls) and whether the value is
dropped, used or indexed / called. A variable count is flagged only if the fixed part exceeds a known maximum.
Definitions suppress checks in the defining script and scripts that transitively require it by literal name.
The scan infers receivers from simple assignments and direct calls to `Find_Player`, `Find_First_Object` and
`Find_Object_Type`, plus `Object` in GameObject scripts. With an unknown receiver all candidate classes must agree.
`literal_type` flags a string, number, nil, table or boolean literal incompatible with a numbered parameter in
`lua_api.json`'s `arg_contract` messages. Nonliteral expressions remain unknown. The other kinds are
`rejected` (the port rejects the count; `retail` says whether retail's count `accepts` or `rejects` it, or is
`unknown`), `retail_rejects` (the port runs a count retail's test rejects: retail stops the script), `ignored` (the port
reads fewer arguments than passed where retail's count admits them), `no_result` (the value is used, the port binding
returns nothing, and retail's returns a value, `retail`: `returns`, or its count is not recovered, `unknown`),
`extra_result` (the value is used, the port binding returns one and retail's returns nothing: `retail`: `none`; retail
hands the script nil) or `range_differs` (once per binding the mod calls, at its first call: the port's range differs
from retail's). Retail's result is the binding's `returns` in `docs/re/lua_api.json` ("Binding effect ledger"); a
binding both return nothing from, such as `FogOfWar.Reveal_All` (0x6a5b00), is no finding. The audit weighs `rejected`
that retail accepts, `retail_rejects` and an indexed `no_result` retail returns most, then `ignored`, a used `no_result`
retail returns and an indexed `extra_result`, then `rejected` with no retail count and an indexed `no_result` with no
retail count, then `rejected` that retail rejects too and a used `extra_result`, then a used `no_result` with no retail
count (`use`: `dropped`, `used` or `indexed`) and `range_differs`.

**Run coverage in the audit.** The inventory and quirk scans both skip editor stubs and Lua outside the script roots.
Scripts named by XML, in enumerated AI, Evaluators and Interventions directories, or present in the base game are
roots. A literal `require` follows the game's search order transitively. Both scans mark scripts outside this graph
with `reachable: false`. The audit lists them in `orphan_scripts` and omits them from totals unless a run recorded
them. Only statically reachable scripts contribute binding sites. Qualified methods match the same class, with a
name-only method match for unresolved receivers. Unit classification uses the resolved galactic kind and behaviors.
Ability coverage compares each type's `Unit_Abilities_Data` and `Abilities` entries with that type's recorded events.

`audit.run_inventory` lists what a run of the mod can reach, from the mod's own files
(loose, or in a MEG the mod mounts; only the copy the game reads): each Lua script with its functions (the line of the
`function` keyword, the name the source gives it, the lines it has code on from the compiled chunk's line info: the
lines a line hook reports), the engine bindings its scripts call (call sites, first file and line), its unit types
(with their abilities and hardpoints), projectile types and hardpoints that fire a projectile (each with `refs`, the
values of the mod's types naming it), and its story events. The family merges the setup's coverage documents (`--setup`:
the newest corpus runs and newest directed sweeps, even on different dates under `<corpus root>/<date>/<setup>/`,
skipping check-only folders; `--coverage FILE|DIR`: those) and gives a reached / total figure per
kind (`figures`, and the summary). Unreached items are listed heaviest first, then by how much of the mod depends on
them (code lines, call sites, references, the unit types that have the ability or hardpoint): a script never loaded and
a unit type never fielded weigh 5, a function 4, an ability 4, a binding or a projectile or hardpoint 3, a run of code
lines in a function that ran 2, a story event 2. A function is judged on the lines only it has code on: Lua 5.0 puts the
closure that creates it on the line of its `end`, in the enclosing function, so a line two functions share says nothing
and a function without a line of its own is left out. A script that never loaded is one finding, not one per function.
Without an inventory, or with no coverage document (a setup swept without the `runs` stage, or never swept), the family
is "not measured", never a figure of zero. The fixture's coverage comes from the canned
`tools/modaudit/testdata/fixture.coverage.json` (the fixture has no skirmish map or AI, so no run reaches anything).

### Shared audit tracking

[Tracker #2509](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/2509) follows the
[1,052 shared signatures](../tools/modaudit/shared.csv) from 2026-12-31 at 1200c3bd1.
The baseline used five runs per setup (space and land with 0 and 4 workers, one campaign) and seven sweeps
(space, land, both scripted modes, story, galactic and perception). The content hashes were
`7353becbae5f26dc` (TR 1125571106), `3dd8a5a779511798` (FotR 1976399102) and
`89657d38d49ff920` (AoL 1463042552). The population is the intersection of the three ranked signature sets.
Its IDs are permanent. Keep new findings separate. A single defect can explain many rows.

The January 1 comparison (#2654, 7a2edef1e) keeps the December baseline (#2509). Of the 1,008
signatures shared by all three mods in January, 1,006 have December IDs. Track the two additions
(`run_coverage/function/State_Init` and `sweep/undriven_trigger/undriven_triggers`) separately.
The 46 that left the intersection can still occur in individual mods. See #2655 for the rechecks
and #2656 for gaps in the space sweeps.

Run from the checkout root. The first command prints Markdown offline. The second adds live GitHub states
and flags issue closures with work outstanding. Neither command posts to GitHub.

```powershell
python -I tools/modaudit/track_shared.py
python -I tools/modaudit/track_shared.py --github
python -I tools/modaudit/track_shared.py --corpus build/modaudit/corpus.json > build/shared-observations.csv
```

The last command takes the version 1 corpus from an audit with `--all`. It reports each ID separately for
each mod. `present` means ranked, `unseen` means absent from a measured family and `unmeasured` includes
missing or failed setups. A verified fix that appears again gets `recheck`. Inspect scope, stale inputs and
the individual audit diffs before acting. A narrower sweep, a changed mod or a settled verdict can hide a
finding. The command never closes rows. Reopen a confirmed regression under its original ID.

**Record a decision** in a reviewed change to the CSV. Preserve the ID, family, kind and normalized subject.
`issue` names the GitHub issue responsible for the next action. On handoff, move it to the defect and
retain the investigation in `related`. That column also holds previous work worth checking. A closed issue,
a name match or an identical count alone cannot establish a verdict.

- `open` needs investigation. `confirmed` needs evidence of the defect. `merged` needs the PR (e.g. `PR #123` or a pull request URL in `evidence`) and stays
  outstanding until verification.
- `verified` requires the fix PR in evidence, a post-merge reference in `run` and `pass` in each
  mod column. Record the tested scenario and build with the run. Keep a partial result open.
- `matches_retail`, `mod_side` and `expected` require the reason and results for all three mods.
  These decisions apply to this baseline. They do not suppress future findings in the general audit.
  Use the settled ledger above only for verdicts that satisfy its wider evidence rules.

**Initial reconciliation.** Two Lua return defects remain on #1881. Eight `port_reads_unread`
claims are contradicted by the retail readers and corresponding port uses cited in the register. Those
decisions cover the existence of a reader only. #2023 concerned eleven different fields. Earlier
implementations with outstanding questions about other consumers or unusual inputs remain open.
The twenty `invariant_skip` decisions were checked against the class rules in “Directed sweep” in all
three setups. For example, skipping destruction of an untargetable type says nothing about its firing
test. The ten non-English speech packs were base-layer warnings in all 15 ordinary runs. Only English
speech was installed in both base data folders. This exception covers those files on that installation
and leaves missing active-language assets visible.

### Run coverage

`alamo_headless --audit-out FILE` (with `--skirmish-ai`, `--economy --galactic-ai` or `--sweep`) writes what the run
exercised as the `alamo.run_coverage` document, version 1, when the process ends. It covers every run of the
invocation: with `--check-workers` the counts are the sums of the worker counts' runs (the corpus runner gives one
worker count per run). The sources the audit merges are the corpus runs (`run_corpus.py`, `<run>.coverage.json` beside
each run's log) and the directed sweeps (#1865): `sweep.py` gives every run of a sweep `--audit-out`, so
`<kind>[.scripts].sweep.coverage.json` lies beside the sweep document (a run resumed after an early end writes
`.resume<N>.coverage.json`). Each completed group or story event checkpoints that process's coverage by atomic replace.
If the process ends early, its checkpoint and the resumed runs' documents together cover the completed groups. A resumed
run leaves out what an earlier document has: the data load and the groups it fields again to restore a battle. A reader
that opens the file without delete sharing (Python's `open`) blocks the replace while it holds it. The sweep retries for
about 10 seconds, then ends with exit 2 and `--audit-out: cannot write`, without blaming the group. A sweep
fields every unit type and uses every ability, so "reached" then counts what the sweep exercised (`run` is
`"sweep <kind> [scripts ]<map>"`).

Sweep and coverage documents carry the load report's `build_id` (committed Git tree, empty when unavailable) and
`mods` (mounted `key` and `content_hash` in search order). Uncommitted edits do not change the tree ID. When either
differs from the report the audit lists the run and the mismatched fields in `stale_inputs` and the Markdown
**Stale inputs** section. It still includes the measurements. Older inputs without these fields remain usable.

| Key | Contents |
|---|---|
| `schema`, `version`, `run` | `"alamo.run_coverage"`, `1`, the run (`"skirmish-ai synthetic"`, `"galactic-ai <campaign>"`) |
| `scripts` | [{`path`, `lines`}]: every Lua chunk that ran (the chunk name without `@`) and its executed line numbers, ascending |
| `bindings` | [{`name`, `count`}]: calls per engine binding (`Name` or `Class.Name`, as `unbound_hits`), including unbound and extra names |
| `objects_created` | [{`mode`, `type`, `count`}]: objects created per mode (`galactic`, `land`, `space`) and type (`<none>`: no type) |
| `ability_events` | [{`type`, `ability`, `event`, `count`}]: ability events per object type, unit-ability type and event (`Activated`, `EffectOn`, ...) |
| `weapon_fires` | [{`type`, `weapon`, `count`}]: shots per object type and hardpoint (`<unit weapon>`: a WeaponBehavior shot) |
| `projectiles` | [{`type`, `count`}]: projectiles spawned per projectile type |
| `story_events` | [{`plot`, `event`, `event_type`, `count`}]: story events fired |
| `story_rewards` | [{`type`, `count`}]: story rewards applied per reward type |
| `compat_issues` | Load findings from the VFS and session loaders and live Lua errors (including runaways), in the load report's `issues` format |
| `binding_gaps` | [{`name`, `effect`, `count`}]: calls to partial, noop-gap and unconsumed recorded bindings |
| `binding_rejections` | [{`name`, `reason`, `count`}]: binding script errors and argument rejections reported as warnings |
| `perception_failures` | [{`name`, `reason`, `count`}]: `EvaluatePerception` by equation and result (`nil` or `error`) |
| `command_rejections` | [{`name`, `reason`, `ability`, `count`}]: refused commands by event, rejection reason and ability ID when applicable |
| `invariant_skips` | [{`name`, `reason`, `count`}]: sweep types and the checks their classes deliberately skip |

The last six tables also appear in a standalone `--sweep-out` document. With both switches only the coverage document
holds the tables, so an audit reading both counts each observation once. The audit ranks script failures and errors
first, then binding gaps and rejections, perception failures and other warnings, command refusals, and finally
informational and retail-equivalent findings. Within each weight the most frequent observations (`hits`) come first.
A rejected command can be an expected probe of an ability. These are leads, and change no grade. Older documents
without telemetry leave this family unmeasured.

Every list is sorted by its key fields, so equal runs give equal files. The counters are observational
(docs/SIMULATION.md "Determinism rules"): not hashed, not saved, never read by sim logic, and off without the switch
(one pointer test per counting site). Counts are sums and lines are sets, so the document is the same at every worker
count, with or without the AI lane. Line coverage shares the one Lua hook of the runaway budget
("Fault containment and the no-abort rule"): with coverage on, the hook takes line events as well as the budget's
count, which still stops a script that never yields at the same instruction. A coroutine a script makes with
`coroutine.create` or `coroutine.wrap` takes line events during each resume and keeps its existing lack of a budget.
The line hook reserves no Lua stack, preserving allocation and collection timing. `alamo_headless_audit_out` checks
the synthetic skirmish's CRCs with and without recording.

### Directed sweep

`alamo_headless --sweep galactic` probes each production candidate in a fresh three-planet galaxy.
The harness supplies tech, credits, capacity, prerequisite forces and an eligible planet. A captured base can
supply a missing faction-specific base level. It checks the build gate, queue price, population reservation,
completion time, population after completion and any build limit reached. When a planet restricts the type's
category the probe also attempts a forbidden order there. It compares fleet movement with jump capability and
checks sell offers against explicit eligibility before attempting a sale. Inspect `build_gate:N` against
step N of `GalacticSim::build_check`. An unmet prerequisite can reflect the probe setup.
A completed non-tech order without a live product reports `spawn` unless the type lacks a galactic dummy
behaviour and the probe saw no new object IDs. That case reports `no_galactic_dummy` at weight 1.
Retail creates nothing for such a type (0x400b40) and refunds the order (0x402840). A tactical type can
have queue prerequisites without declaring a galactic product.
The probe adds temporary units to reach the current limit and repeats production to reach the lifetime
limit. `current_limit_checked` and `lifetime_limit_checked` indicate which thresholds it could exercise.
The probe stops after 128 copies or 108,000 galactic updates per type. The `limit_hit` array lists exhausted budgets separately from failed production checks.

`--sweep perception` evaluates each loaded AI equation against a live galaxy and live space and land battle
snapshots. Each equation appears under `types` once per context with its source, value or error. Parse failures,
missing tokens, unresolved references, evaluator errors and non-finite values are leads. Equations designed for
one mode or a particular target may legitimately fail in another context. The audit reports which other modes
passed without dropping failures. On a failed token the optional `context_hint` names the other resolver
(`galactic` or `tactical`) when only that resolver supports the path. A `location` hint means the tactical
probe needs a zone or cell for `Variable_Target` or the unbound `Variable_Location`. Within tactical modes, a path supported
only in the other battle mode gets a `land` or `space` hint. These hints describe the first failing token,
including inside a called equation. They do not guarantee that the whole equation can pass.

The fixture gives each side a home planet, supplies a galactic AI with an empty goal list and places
defender and attacker markers on the battle maps. After the unit probes, a `location` failure gets a
second evaluation on the first live land zone or space cell when available. Its `location_probe` records
a separate value or error. The audit lists successful location contexts alongside passing modes and
retains the original failures. The synthetic zone has no authored hints. A missing `Parameter_Type`
means the name was absent from the loaded rules. Check the mod's definitions and callers before inferring
a gameplay defect.

Each mode runs Script_ evaluators through its AI Lua runtime. A missing
file, Lua error or nonnumeric result can still fail the equation. The galaxy has no campaign hint map or
story progression. Script fallbacks such as a default year measure this fixture only.

Tactical probes use the battle frame after warmup and try to field the same positive-power UNIT_AI type on
both sides. They prefer units with an evaluator for that mode so Lua can access the enemy through Target.
A player with no plans, goals or free-store script registers the AI targets. The log reports when no pair
can be placed. Without an eligible target, object tokens can work while Lua Target is unavailable.

Unit and scripted-object sweeps let Lua query a read-only perception snapshot without starting AI controllers.
The first query each frame refreshes the snapshot, as does a query for a newly spawned target. Unresolved
queries still return nil and the log records each distinct equation and failure reason once. Land sweeps include
the data's multiplayer extra factions for native players. Demo and instant-action scripts with known map
anchors run in separate batches with faction slots and temporary markers. The two combatants stay the same.

For FOTR skirmish comparisons use the corpus setting `--human Rebel`. Keep AI-only results separate.
The retail player lookup (0x294a00) can return no human and the unbound root fails (0x4dd1d0).
The FOTR land and space defender scripts can then compare a number with nil. Inspect `lua_errors` and
`lua_texts` in the skirmish document even when the process exits successfully.

Use `python -I tools/modaudit/sweep.py --kind galactic --setup KEY` (or `--kind perception`) and read the
results with `run_audit.py --setup KEY` or `--sweep FILE`. Both modes write one complete document at the end,
without a resume journal. `--limit N` bounds types or equations per context. `galactic-synthetic` and
`perception-synthetic` include planted failures and require no game data.

`alamo_headless --sweep space|land` fields every unit type of the data for one battle kind, a group at a time, in a
map battle held open (a victory hold, no time limit) with no tactical AI and no stand-in orders. The battle moves its
ships as live play does (planned paths, steered only from `kLiveSteeringShips` ships on) and player 0 is human; the sweep gives every
order through the battle's own script spawn, order, command and damage paths (`alamo/sim/battle_sweep.hpp`). Space
sweeps the galactic `SpaceUnit`, `Squadron`, `StarBase` and orbital structure types. Land takes `GroundUnit` and ground
structures. This includes `SpecialStructure` through the ground or orbital structure behaviour. A company or squadron is one group,
any other type three units. `--game` (or `ALAMO_FOC_DATA`) with the mod arguments, `--map` (default `_MP_SPACE_KUAT` /
`_MP_LAND_UTAPAU`), the first two playable factions or `--factions A,B`; `--sweep-types NAME,PREFIX*,*SUFFIX,*INFIX*`
(case-insensitive; a pattern that names no type of the sweep is an error, exit 2) and `--sweep-limit N` narrow it. A battle fields `--sweep-batch N` groups (default 25), then the next group starts a new one
(a battle that has fielded thousands of units slows down); the map's own units of both sides are removed first and the battle runs 300 frames before the first group (a land group ordered to move in a battle's first frames keeps its goal without moving). Per group the sweep:

1. spawns it for player 0 left of the playable box's middle, waits for a hyperspace arrival its script gives it, and
   orders a short move: to the first of the four sides whose order sends a member at least half the way off (a large
   walker's order can resolve to the spot it stands on);
2. spawns a group of the same type for player 1 in front of it at 0.7 of its range, orders an attack on it, and uses
   every unit ability the group's types have on separate ticks (switched on, or used on the target when it cannot be switched on), for up
   to 900 frames: less once every weapon fired and dealt damage and every ability was used, 300 once only abilities
   are missing;
3. while a weapon has not fired (a hardpoint whose fire cone faces another way), moves the target group behind the
   group, then to its left and right, with a new target group when the last one is dead;
4. when a weapon still has not fired or the group dealt no damage, fields the group anew (the fight before may have cost
   it members, and locked S-foils hold their fire) and attacks a plain target on its left instead, so that it has to turn
   or aim. The sweep keeps the toughest candidate per `CategoryMask` with `Collidable_By_Projectile_Living`,
   `Is_Valid_Target`, no damage immunity, no hero and no ability. Each silent weapon tries the toughest target
   its unit and hardpoint category exclusions allow. The sweep places it between `Fire_Min_Range_Distance` and
   `Fire_Range_Distance`, trying the other side and two far forward positions (one offset) for nose guns.
   Each retry clears both sides first, including the squadrons and troops they spawned.
   Forward retries also exercise weapon modes such as `DEPLOY` and `ROCKET_ATTACK`.
   For a silent land gun with a firing cone under 360 degrees and a fire bone instead of a hardpoint turret,
   the last attempt projects the midpoint of its range onto the ground along the muzzle's bind-pose axis.
   A type that passes only here is listed in the audit's
   `plain_target` figure: its pass says less;
5. waits (up to 1800 frames) for an ability that lets a member take no damage to run out, deals every member and target
   damage it cannot survive (a survivor with `Redirect_Damage_To_Teammates`, which passed that hit on, once more), then removes
   every live unit of both sides (what the group spawned or left behind included).

If a space ability remains unused and a member would otherwise pass activation during a nebula lockout,
`nebula_blocked` is true on that ability. The sweep fields the group once more in a separate empty space arena.
Only a successful use there clears the corresponding `ability` failure and rejection. The original map supplies
all combat measurements. Coverage includes both attempts.

| Invariant | Fails when |
|---|---|
| `created` | the spawn made no battle unit |
| `moved` | a member the order sent off did not leave its spot within 1800 frames, or no order sent one off (a member the order left where it stood is not judged) |
| `stuck` | a member kept its move goal for 150 frames without changing place or turning (a walker turns on the spot before it walks: one full turn counts) |
| `speed` | the group moved too fast, or cruised too slowly over a long straight run (below) |
| `fired:<type>/<weapon>` | a weapon of a member never fired (the hardpoint, or `<unit weapon>`, as `alamo.run_coverage` names it) |
| `shot_damage:<type>/<weapon>` | a hit of the weapon's projectile was above what its data and multipliers allow, or none reached half the least (below) |
| `fire_rate:<type>/<weapon>` | shots came too close together, or a weapon with a clear shot recharged too slowly (below) |
| `range:<type>/<weapon>` | the weapon fired beyond its range (below) |
| `damage` | the group has weapons and dealt no damage to an enemy, a plain target included |
| `destroyed` | a member survived the kill step |
| `finite` | a member's position was not finite after a tick |
| `lua` | an object script raised a Lua error while the group was fielded |
| `ability:<name>` | an ability was neither accepted as a command nor raised a use event (one with `Active_By_Default` counts as used: the battle switches it on at spawn) |
| `ability_effect:<name>/<stat>` | an ability that went on changed a member's multiplier of that kind by other than its bonus (below) |
| `ability_duration:<name>` / `ability_recharge:<name>` | an ability lasted, or recharged, more than a frame off its data (below) |
| `exception` | the step threw; the next group starts a new battle |
| `crash` | the process ended while the group was fielded (below) |

Before it judges a group, the sweep sorts it by what its member types are meant to do, from their data (the battle's
combat, ability and movement tables, never the type's name), and skips the invariants that do not fit. A group can be
in several classes; one in none is an ordinary unit and gets every check.

| Class | The members' data | Skipped |
|---|---|---|
| `self_destruct` | no weapon, and SELF_DESTRUCT is the only unit ability (dummies and spawners such as Thrawn's Revenge's GroundWar formations) | `moved`, `stuck` |
| `immobile` | a structure without a locomotor, or a locomotor with zero max speed | `moved`, `stuck` |
| `unarmed` | no weapon | `fired`, `damage` |
| `untargetable` | every member has `Is_Valid_Target` No or is immune to damage | `destroyed` |
| `galactic` | no behaviour for the battle's kind (`SpaceBehavior` / `LandBehavior`) and not `SELECTABLE`: a build or hero assignment entry, which no battle fields. Retail refuses its abilities too (`0x39b480`: DEFEND needs the SHIELDED behaviour, TRACTOR_BEAM a live tractor hard point) | `ability` |

**Measured values** (#1866). The sweep also measures how fast the group moves, how hard its weapons hit, how often and
how far they fire, and holds each against what the data predicts through the port's own formula code
(`tactical/combat/formulas.hpp`, the movement system's speed chain), never a second copy of a formula. The checks are
one-sided where the battle can only lower a value (a weapon with no target fires late, cover and diminishing firepower
lower a hit), so a lead is a value the data cannot produce.

| Measure | Measured | Expected from the data | Fails when |
|---|---|---|---|
| `speed` | best 15-frame average of the movers' centre while all still have move goals, counting a squadron by its leader and excluding hyperspace deceleration | the fastest member's `Max_Speed` x the mode's speed multiplier x its current speed factor, or a land team member's team speed, the largest over the move | measured > expected x 1.05, or < expected x 0.65 on a sustained cruise |
| `shot_damage` | each recipient's `after_multipliers` before shields and armour, keeping the largest measured-to-expected ratio | The upper bound is the larger of direct damage (weapon override, else projectile) and blast damage, scaled by the recipient's team share, `CAUSE_DAMAGE`, `TAKE_DAMAGE`, `Get_Damage_Multiplier` at impact and the peak diminishing-firepower factor. The lower bound uses direct damage and the first-hit factor with the same share and multipliers. Blasts have no lower bound because of falloff and hardpoint splitting. | measured > most x 1.02, or measured < least x 0.5 |
| `fire_rate` (`interval`) | in frames, the gap between two shots of one hard point instance | the least recharge the formulas give at the earlier shot's W and F (the smaller of those before and after its tick): `hp_full_recharge` at `Fire_Min_Recharge_Seconds`, or `hp_pulse_recharge` inside a burst | measured < expected - 1 |
| `fire_rate` (`sustained_interval`) | gap or ongoing wait with the same live target continuously in range, on an enabled fixed gun with unrestricted arc | larger of pulse delay and full recharge at `Fire_Max_Recharge_Seconds`, using the earlier shot's factors | measured > expected x 1.5 + 1 |
| `range` | the XY distance from where the shot's projectile set off to the target's centre | `fire_range` (`Fire_Range_Distance` x (1 + list 8)) + 2 x the target's radius (the range test's term and an aim point on the hull) + one frame of the projectile's flight | measured > expected x 1.02 |

Cruise requires same-type movers outside teams and squadrons, enough distance for acceleration and 45 frames at
top speed, and three consecutive 15-frame windows within 5% of each other's speed along a straight path.

A charged special weapon (`HARD_POINT_WEAPON_SPECIAL`) uses its Blast ability's `Damage_Multiplier`, and a
group with `LUCKY_SHOT` lands hits at that ability's `CAUSE_DAMAGE` multiplier, so neither has `shot_damage`; a unit weapon has no range test at fire time (LOB_SOLVER section 8 item 22) and a random recharge, so
it has no `range` or `interval`; a hard point a type lists more than once has no `interval`. On Forces of Corruption
(2026-12-17, `_MP_SPACE_KUAT` and `_MP_LAND_UTAPAU`, 330 types) no measured value fails.

**Ability measurements** (#1867). After every tick the sweep reads each member's abilities by state (on, the countdown;
the battle consumes the ability events inside its tick) and holds what they did against the ability's record (the port's
reading of `Unit_Abilities_Data`) through the port's ability code:

| Measure | Measured | Expected | Fails when |
|---|---|---|---|
| `stats` (`change` per `Mod_Multiplier` kind) | when the ability goes on, the member's `Mod_Multiplier` of each kind its record gives a bonus (`SPEED`, `CAUSE_DAMAGE`, `TAKE_DAMAGE`, `FIRE_RATE`, ...), after over before | the record's bonus | more than 0.1 % off |
| `duration` | frames from going on to going off when its countdown ran to the end | `Countdown::start_active` of `Expiration_Seconds` (frames = int(FPS x seconds)) | more than one frame off |
| `recharge` | frames from running out to its countdown back at 0 | `Countdown::start_recharge` of `Recharge_Seconds` x (1 + list 9 of its own modifier set); a squadron member may instead have the recharge of an end one tick early (`0x42f460`, `0x42f320`) | more than one frame off |

The sweep also checks two `<Abilities>` effects against their XML. It compares a `Combat_Bonus_Ability` damage
modifier on a recipient in the group with `Damage_Bonus_Percentage`, matching source object and ability name.
For a distinct charged BLAST projectile it divides launch damage by the base projectile or hardpoint damage
and compares that ratio with `Damage_Multiplier`. Both use the same 0.1% tolerance.

A `Mod_Multiplier` stat is measured only when no other ability of the member switched that tick, and only for the type's first two
`Unit_Abilities_Data` entries: the game reads `Mod_Multiplier` from those alone (`AbilitySystem::sync_combat`), so a bonus
on a later entry has no effect by design, and `LUCKY_SHOT`'s bonus applies to one hit, not the multiplier. An ability
switched off early (stealth broken, the kill step) has no duration or recharge, and one whose type has no
`ABILITY_COUNTDOWN` behaviour never runs out. The attack window waits for an ability that runs out or recharges inside
its 900 frames. Modifier-list bonuses (from specials and upgrades) are not unit ability bonuses and are not measured
here. On Forces of Corruption (2026-12-17, the same maps) no ability measurement fails.

`--sweep-out FILE` writes the `alamo.sweep` document: `schema`, `version`, `run`, `kind`, `map`, `batch` (the groups per
battle, unit and scripted-object sweeps), `restarts` ("Restarted sweeps"; empty for a continuous sweep), `types`
[{`type`, `classes`, `skipped` (the invariants its classes skip, in table order), `fielded`, `moved` (`null`: nothing can move), `stuck`, `speed`, `weapons` [{`type`, `weapon`, `shots`, `silence_reason`, `shot_damage`, `interval`, `sustained_interval`, `range`}],
`abilities` [{`ability`, `used`, `reject_reason` (the last command rejection, empty when used), `duration`, `recharge`, `stats` [{`stat`, `change`}]}], `damage`, `plain_target` (the last plain target that took some, or that a weapon silent until then fired at; else empty), `survivors`, `non_finite`, `lua_errors`, `lua_texts` (all distinct error texts, object ids stripped), `error`, `failed`}], in type
order. A measured value is `null` when it was not measured, else {`measured`, `expected`} and, for `shot_damage` and `speed`,
`least` when the data gives one. It holds no timing or worker count, and the sweep is the only thing in its battle, so every worker count writes
the same bytes. `FILE.progress` records each group before it is fielded and its result after; `--sweep-resume` keeps
the finished types, records a type begun and never finished as failed `crash`, and goes on after it
("Restarted sweeps").
For silent weapons, `silence_reason` records an observed obstacle such as `no_target_in_category`,
`below_min_range`, `hardpoint_destroyed` or `disabled_or_undeployed`. Range and arc checks approximate aim
from the target centre. `no_shot_observed` means those checks could not explain the silence.

`--sweep land --flat-arena` (or `sweep.py --kind land --flat-arena`) uses an open level field without loading a
skirmish map. Compare it with a normal land sweep to separate terrain traps from locomotor failures.
The default setup output is `land.flat.sweep.json` so both runs can be audited together.

`python -I tools/modaudit/sweep.py --kind space|land --out FILE <mod args>` runs the sweep and resumes it after each
early end (a crash, or no progress for `--stall` seconds, 900 by default: the run is killed). `--setup KEY` (a corpus
setup) takes the setup's stack as `alamo_mod_check --resolve` resolves it, its map (the corpus entry's `space_map` /
`land_map` when the stack mounts it, else the first skirmish map of the kind as the corpus runner picks one: the Official
tab first, the mod's own maps first) and, without `--out`, writes `space.sweep.json` / `land.sweep.json`
(`space.scripts.sweep.json` with `--scripts`) to the setup's newest corpus folder (`<corpus root>/<date>/<setup>/`,
today's when there is none), where `run_audit.py --setup` reads it. `--sweep synthetic` sweeps 22 types on a box map.
`SWP_Artillery` requires a bomber beyond minimum range. `SWP_Dual_Frigate` measures both TURBO and POWER_TO_WEAPONS, and
`SWP_Lua_Corvette` records four distinct script errors. `SWP_Slow_Frigate` tests both lower bounds with twice the
expected speed and half the expected recharge time. `SWP_Station` carries the passive damage bonus and BLAST.
`SWP_Dud_Frigate` has a weapon that can never reach a target, `SWP_Stalled_Frigate` is too slow to leave its spot,
`SWP_Spawner_Dummy`, as slow, is a `self_destruct` dummy and the sweep reads `SWP_Misread_Corvette`'s `Max_Speed` at half
(a test-only misread, as a port that misread the tag would), so it fails `speed`; `SWP_Turbo_Corvette`'s `TURBO` (x1.5
`SPEED` for 2 s, 3 s recharge) passes its ability measurements and `SWP_Misread_Turbo_Corvette`, whose `TURBO` the
sweep reads with half its bonus and duration, fails `ability_effect` and `ability_duration`; `SWP_Ghost_Corvette` (not
collidable) and `SWP_Choosy_Corvette` (one gun does not fire at corvettes) pass only with the plain target;
`SWP_Warded_Corvette` (`INVULNERABILITY`), `SWP_Assignment` (`galactic`) and `SWP_Squadron` pass (ctest `alamo_headless_sweep`, which also crashes a sweep on
purpose with `--sweep-exit-at NAME` and resumes it). The sweep findings are leads like the other families: a weapon an ability
switches on, one that fires at a target class neither the mirror group nor the plain targets are, or one the target
never comes into the arc of (the nose guns of the Executors, about 2000 units ahead of the hull's middle), fails `fired` without a fault.

**Scripted objects.** `--sweep-scripts` (`sweep.py --scripts`) sweeps the scripted object types instead of the unit
groups (#1858, `alamo/sim/battle_script_sweep.hpp`). The load report runs each script's main chunk alone, with no
session, so a script that depends on the order in which the game's own loader runs it looks fine there; this sweep runs
every script through the session's object-script host, in a session set up as the game sets one up (the
`Game_Scoring_Script_Name` script has run, so its GlobalValues are set). Each type with a `Lua_Script` is one step:
land takes land units and ground structures and a type with a `LandBehavior` and no
`SpaceBehavior`. Space takes space units, starbases and orbital structures and a type with a `SpaceBehavior` and no
`LandBehavior`; a type that is neither (a marker, a prop, an upgrade) is swept in both. The step spawns one object of
the type for player 0 in the middle of the playable box through the battle's script spawn (a company type as a company),
so its script attaches as a spawn's does (top level, `Base_Definitions`, the `main` thread), runs 30 frames (the first
service resumes the script), adds a nearby unscripted opponent when available, orders an attack and applies nonlethal
damage. After 30 more frames the sweep applies lethal damage to survivors. On a kill, including one during combat,
it directly probes a declared `On_Death`
on the attached script before release. This probe is specific to the sweep. Live gameplay is unchanged.
It ticks 30 more frames, removes the survivors and runs one more frame (the release's
`Flush_G` and `Base_Definitions`). Every object-script error raised meanwhile is the type's, under the name of the
script that raised it (the scripts of what the object spawned included). The invariants are `created` (the spawn made
no object), `lua` (an object-script error), `exception` and `crash`. The document's `scripts` lists the steps
[{`type`, `script`, `created`, `attached` (the object holds its script), `combat` (attack ordered), `damaged`,
`killed`, `on_death` (handler probed), `errors` (each distinct error text as
`<script>: <stage>: <text>`, object ids stripped, in text order), `error`, `failed`}]; a unit sweep's `scripts` and a
scripted-object sweep's `types` are empty. The audit makes one finding per distinct error text, whichever script, stage
or sweep raised it, with its file and line, the scripts and the types (`count`): a script that does not load or whose
`Base_Definitions` fails weighs 4, a thread error or a `SCRIPT ERROR` message 3, an error of the release only 2; a type
that crashed the process or threw is one finding of its own. Nil player-variable errors retain their weight and
get the `possible_missing_player` context tag as a clue about absent factions.
`--sweep synthetic --sweep-scripts` sweeps `SWP_Lua_Corvette`, `SWP_Scripted` (an error in `On_Death`)
and five markers: `SWP_Scoring_Reader`, whose top level reads a GlobalValue the synthetic scoring script sets (#1855), two types
sharing a script whose `Base_Definitions` fails, one whose `main` fails at its first resume, and a clean one
(`alamo_headless_sweep`, `alamo_modaudit_sweep_tests`). A script that expects a player, a map
object or a story its battle does not have fails here without a fault: on Thrawn's Revenge (2026-12-17) the main-menu
battle controllers and the instant-action spawners do.

**Story.** `--sweep story` (`sweep.py --kind story`, #1869, #1886) exercises every story event of the mod's campaigns
and their referenced tactical plot sets once (`headless/sweep_story.cpp`). For each campaign in data order
(`--map CAMPAIGN` for one), unless every plots file it names was swept with an earlier one, it starts a session as
`--galactic-ai --story` does (the campaign's galaxy, its plot sets, its AI players at Normal, the scoring script,
conflicts auto-resolved, and tactical battles enabled with a box/flat fallback arena when a map is absent). Events in
each plot run in topological prerequisite order (with `STORY_VICTORY` deferred to the end of tactical plot sets). For
each active, armed, enabled non-template event whose trigger type the sweep drives, it raises the matching campaign or
tactical notification (conquest, construction, destruction, fleet arrival/bounced/land/deploy, corruption, sabotage,
battle win/loss/retreat, tech/era, credits, UI notifications, `LOAD_TACTICAL_MAP`, `SPACE_TACTICAL`/`LAND_TACTICAL`,
O(1) clock advance for `ELAPSED`/`OBJECTIVE_TIMEOUT`, `FLAG`, prereq cascades for `TRIGGER`, tactical triggers
including `VICTORY` via `end_battle`, and non-template `STORY_AI_NOTIFICATION`) and ticks 8 frames, recording the
non-sweep firing cause from `StorySession::log()`. Script-filled template events (`STORY_AI_NOTIFICATION` with a
parameterized reward whose `Reward_Param1` is blank, such as Thrawn's Revenge's `Template_*` events) are skipped cleanly
as `template_event` unless a script already fired them, rather than failing empty. Non-template events whose trigger
cannot fire (undriven trigger types, suspended plots, unmet prerequisites, missing targets) fall back to
`StorySession::sweep_fire` / `sweep_fire_tactical` so reward and Lua coverage does not regress, while recording
`triggered: false` and `trigger_reason`. Tactical plot sets referenced by `STORY_SPACE_TACTICAL`, `STORY_LAND_TACTICAL`
and `LINK_TACTICAL` (static definitions and runtime records) are deduplicated globally by plots file (persisted as
`tactical_file|<FILE>` in `.progress` for crash/resume) and swept inside a battle. The story sweep holds victory while
driving events and keeps the map's units available to plot scripts. If the tactical set ends or changes,
the sweep checks the mission's recorded triggers before reopening the requested battle once for the pending
event. A replacement set cannot receive a forced event by an index from the previous set. When driving a
trigger ends the battle normally, the sweep advances the session without replaying the ending event.
Weapon sweeps still clear both sides before fielding their test groups.
A reward that ends the campaign gives the next event a fresh session. `--sweep-limit N` stops after N events;
`--sweep-exit-at EVENT` and `--sweep-resume` work per event ("Restarted sweeps"). The `alamo.sweep` v4 document adds top-level
`undriven_triggers` (the trigger types from `story_event_types()` that the sweep cannot drive) and per-event `triggered`,
`trigger_via`, `trigger_reason` and `tactical` alongside `campaign`, `plot`, `event`, `event_type`, `reward`, `effect`
(`none`, `applied` by the story session or model, `ui` only, `other`, `ignored` as retail does, `missing` in the port,
`unknown`: `alamo/sim/story_rewards.hpp`), `fired`, `skipped`, `errors`, `error`, `failed` (`crash`, `exception`), in
campaign, plot and event name order; the unit sweeps' `campaigns` and `events` are empty. The audit makes one finding
per distinct error text: a plot script's Lua error weighs 3 (its file and line), a failed reward 2, a campaign whose
story did not (fully) load 4, an event that crashed or threw 5; at weight 1 it lists the undriven trigger types
(`undriven_trigger`), grouped template events, each other event that did not fire, and each inventory plot that no
started campaign or tactical battle loaded. `--sweep story-synthetic` sweeps a synthetic galactic plot and a synthetic
tactical plot set exercising flag, conquest, elapsed clock, prereq cascade, UI click, template skipping, undriven
trigger (`STORY_DIFFICULTY_LEVEL`), `STORY_SPACE_TACTICAL` battle launch, a tactical callback that looks up a map-placed corvette,
tactical destroy and victory, plus the planted Lua error, bad planet, unknown reward, disabled event and crash-resume cases (`alamo_headless_sweep`,
`alamo_modaudit_sweep_tests`).

### Restarted sweeps

(#2560) A group's result depends on the groups its battle fielded before it, so it is comparable
with another run's only when both battles fielded the same ones. The progress file therefore records each battle with the
build, the mod content hashes and the options it ran with (`headless/sweep_progress.hpp`), and `--sweep-resume` does this:

- **At the start of a battle** it goes on. The results and coverage are those of a continuous sweep.
- **Between two groups of a battle** it first fields the recorded groups of that battle again. When each gives its recorded
  result, the battle is restored, and the results and coverage are again those of a continuous sweep. When one gives
  another result, or ends the process, that battle is not restored again.
- **After a group that ended the process** (a crash or a stall) that group is recorded as failed `crash` and not fielded
  again. The rest of its battle runs in a fresh one, which no continuous sweep has. The next battle starts where it
  always does.

The document's `restarts` lists the results that did not come from a continuous sweep's battle: [{`reason`, `first` (the
first group of the battle that gave them), `after` (the group that ended the process), `affected` (their types or
events)}].

| `reason` | Meaning |
|---|---|
| `crash` | The rest of a battle after a group that ended the process |
| `restart` | The battle started elsewhere: it could not be restored, or `--sweep-batch` or the type list changed |
| `inputs` | Recorded with another build, mod content, map, seed, group size or factions |
| `unrecorded` | From a progress file written before battles were recorded |

The worker count is no input: every one gives the same results. A story sweep restores nothing. Its `restarts` name the
events that fired after a resume in the middle of their campaign. `galactic` and `perception` have no progress file.

The audit lists the affected results under **Restarted sweeps** and keeps them, with the groups per battle, in
`sweep_state`. A comparison takes a result as comparable when neither audit lists it, or both list the same restart
(a group that stalls every time restarts both sweeps at the same place). The other differences go to `not_comparable`.
Run coverage and runtime telemetry do not say which group they come from, so theirs go there too and coverage deltas are
marked `restarted`. A new crash stays a new finding. In a sweep document without `restarts`, everything after a crash
counts as `unrecorded`. An audit without `sweep_state` is taken as continuous.

### Determinism with mods

The runner's 0 / 4 worker comparison covers worker counts. Each reference mod also has a short headless scenario in
`tests/goldens/mods/<name>.json`, run by `tools/goldens/mod_golden.py` as ctest `alamo_headless_mod_golden_<name>`,
skipped when `ALAMO_FOC_DATA` is unset or the mod is not installed. A spec's `fingerprint` is the mod's content hash
(`vfs::mod_content_hash`, no write times), printed by `mod_golden.py --spec S --fingerprint --mod-check
alamo_mod_check.exe` from `alamo_mod_check --list-mods`; it is informational (#349). Mods set values the stock game
never uses (delays of 99999999999 seconds); sim code converts them with x86 range behaviour (`alamo/core/x86_int.hpp`,
`alamo/core/frames.hpp`; `tools/lint/check_frame_casts.py` enforces it outside `engine/core`), and
`tools/conformance/limit_mods.py` checks the CRC logs agree across worker counts on such data. All other rules are in
`docs/SIMULATION.md`.

### Vanilla as a mod

A metamorphic check of the mod layer (#1670): the base game's own data mounted as a mod must give the base game's CRC
log. `python -I tools/modaudit/vanilla_as_mod.py --headless <alamo_headless> --mod-check <alamo_mod_check> --out DIR`
runs each headless run on the base data, exports that data with `alamo_mod_check --game G --export-base DIR`
(`Data\XML` and `Data\Scripts` as the mod-less VFS reads them: FoC loose files and every mounted MEG), mounts the
export with `MODPATH=` and runs it again, then compares the CRC logs (`alamo_headless --compare`, first differing tick
and system). The runs: the synthetic space skirmish (`--skirmish-ai synthetic`, which opens its written folder through
the VFS when it is given a mod argument), and with `ALAMO_FOC_DATA` FoC's space skirmish (`_MP_SPACE_GEONOSIS`), land
skirmish (`_MP_LAND_UTAPAU`), both 3000 ticks with Empire and Rebel AI, and the Heart of the Maw galactic campaign
(9000 ticks, economy, galactic AI, story, scoring, object scripts). CTest `alamo_modaudit_vanilla_as_mod` (synthetic,
with a retail companion).

| Variant | The mod | Expected |
|---|---|---|
| `loose` | The export, loose | Equal, or the listing-order difference below |
| `unlisted` | `loose` without `Data\XML\AI\` and `Data\Scripts\AI\` | Equal |
| `meg` | The export in one mod MEG, listed last in the mod's own `MegaFiles.xml` after the base list's entries | Equal |
| `planted` | Synthetic only: `loose` with one unit's health changed | Different (the mod really mounted) |

**Listing order (legitimate).** The AI goals, goal functions, players, templates and perceptual equations
(`Data\XML\AI\...`) and the tactical plans (`Data\Scripts\AI\...`) load in the order of a directory listing, and
retail's listing (`Vfs::list`) gives a mod's loose files first, in byte order, before the base game's MEG records in
stored (CRC) order. Loose copies of those files therefore load in another order, which changes the AI's goal and plan
order: in retail as in the port. On FoC the `loose` runs differ at tick 1 or 2 (`ai.goals` in the galactic run,
`battle.ai` in the skirmishes). The check accounts for it only while `unlisted` (the same mod without those folders)
matches the same run, so every other file still has to resolve exactly; a mod MEG keeps the base order (its records come
after the base MEG's, so each name is listed where the base lists it) and must match.

### Saves, mod versions and the launcher

A save records its stack (see "What a save remembers"); a refusal names the mod and both versions, and "Load anyway" is
offered when only data differs, with outdated-save sessions unsupported. The picker and the Command Center show the
resolved stack (a submod pulls in its declared or likely parent), the grade and blockers, the mod's supported languages
against the game's, and conflict warnings (two total conversions, a submod above its parent).

### Standing mod decisions

| Decision | Rule |
|---|---|
| FoC mods only | Base-EaW mods are detected and refused with the reason (G0); the heuristic alone only warns |
| Retail squadrons | Squadrons use retail's `Squadron_Units` lists and prices for base FoC and mods; no resize or price scaling |
| Load anyway | A save from another mod version may load when its saved state still reads against the current data: in practice the type list is unchanged and every referenced faction and script exists. A save whose type list gained or reordered types is refused (a remap by name is #144). The save keeps its type names (session descriptor version 3), so the refusal names a type the save has and the current data lacks. The session is marked; continuing it is not supported (narrowed 2026-11-22 to what is built) |
| Element tags carry no behaviour | Everywhere; base-FoC golden moves are approved once the change is shown to match retail |
| Broken art matches retail | Salvage where retail draws, nothing where retail shows nothing, always reported; `--strict` lists every defect |
| Corpus and target | The installed mods and their stacks; G3 on every installed setup, G4 on the reference set |
| One mod environment | `vfs::ModEnvironment` owns discovery, descriptors, stack resolution, mount plan and provenance; picker, `alamo_play` and the Command Center keep no copies; mods and the retail load order do not change |
| One launch list | Every surface starts `ModStack::launch_args`, also for a stack with errors (base-EaW excepted) |
| Junction-joined folders | Keep two catalog rows and two argument forms |
| VFS findings and loader diagnostics | Informational: they never change a grade, `result`, `errors` or `warnings` |

## Checklist run

The checklist above, for every installed mod and stack, is automated by the corpus runner. A sweep that should name G4
adds the `parity` stage: `run_corpus.py --stages check,runs,smokes,parity --write-md --md docs/MODS.md`. The block
between the markers is generated; do not edit it by hand. Per-setup results, command output and load reports stay in
`logs/modcorpus/<date>/`.

<!-- modcorpus:begin -->
Filled by `tools/modcorpus/run_corpus.py --write-md --md docs/MODS.md`.
<!-- modcorpus:end -->
