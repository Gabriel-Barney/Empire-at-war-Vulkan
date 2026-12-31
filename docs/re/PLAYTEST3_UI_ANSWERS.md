# Playtest-3 UI guesses: auto-resolve results, fleet organiser panes, and graphics detail (#425)

Retail FoC x64 `StarWarsG.exe`, read in the disassembly (#425, part of #73 t04, 2026-12-03), alongside the 2026-12-02/03
retail captures (`docs/evidence/ui-retail-2026-12-02/` and `docs/evidence/ui-retail-2026-12-03/`).
Tiers: **[H]** read directly in the binary, **[M]** inferred with good support. Addresses are image offsets from
`0x140000000`.

Follow-ups: #1022 (landed), #1023 (landed), #1150 (battle end dialog), #1151 (galactic organiser), #1152 (ShaderDetail
technique selection).

## 1. Battle end dialog (`IDD_BATTLE_END_DIALOG`): time, salvage, and efficiency [H]

Both tactical battle end (`0x878e2`) and galactic auto-resolve end (`0x88050`, registered at `0x85381`) open
`IDD_BATTLE_END_DIALOG` and fill it through the same function **`0x88fe0`**.

| Opener | Sets `[0xa61c90]` | Initial control hides |
|---|---|---|
| Tactical (`0x878e2`) | `0` (`0x87923`) | `IDC_DIALOG_CLOSE_BUTTON`, `IDC_LAND_INVADE_BUTTON`, `IDC_STATIC_BOUNTY` |
| Auto-resolve (`0x88050`) | conflict pointer `rcx` (non-null, `0x880d0`) | `IDC_SAVE_REPLAY_BUTTON`, `IDC_DIALOG_CLOSE_BUTTON`, `IDC_LAND_INVADE_BUTTON`, `IDC_STATIC_BOUNTY` |

### 1.0 Keys, and Esc on the other dialogs that end something (#2272) [H]

A dialog's input function `0x1e2190` closes an open combo box on Esc, else it calls the dialog's callback with event 0. A
button click is event 1, and another key is event 0xe. The callback decides:

| Dialog | Callback | Esc |
|---|---|---|
| `IDD_BATTLE_END_DIALOG` | `0x88af0` | event 0 runs the Continue button's code; Enter and Space (0xe) do too |
| `IDD_CAMPAIGN_SCORE_DIALOG` | `0x93fc0` | as `IDC_QUIT_BUTTON` |
| `IDD_RETRY_DIALOG` | `0xdcc40` | nothing: it takes only event 1 |
| `IDD_RETREAT_DIALOG` | `0xdc5d0` | closes it, no retreat |
| message boxes (`0x99d90`) | `0x9acf0` | closes with result 0 (the buttons are 1 to 3) |

### 1.1 Battle time (`IDC_TIME_STATIC`, `0x89cca..0x89f70`)

- `0x89cca` compares `qword ptr [0xa61c90]` with `0`, reads elapsed battle milliseconds from `dword ptr [0xb155cc]`
  (`0x89cd4`), converts `ms / 1000.0f / 3600.0f`, and then at `0x89d16..0x89d18`:
  - if `[0xa61c90] == 0` (played tactical battle): keeps the real elapsed time and formats `TEXT_BATTLE_TIME` +
    `" %02d:%02d:%02d"` (`0x89d82`);
  - if `[0xa61c90] != 0` (any auto-resolve): executes `xorps xmm6, xmm6`, forcing **`00:00:00`**.
- **Rule:** every auto-resolve battle — won or lost, small or large — displays `00:00:00`. There is no simulated duration
  formula.

### 1.2 Salvage collected / bounty (`IDC_STATIC_BOUNTY`, `0x895c5..0x89870`)

- **`player + 0x454`** accumulates the bounty credits awarded to that player during the battle:
  - zeroed for all players at land battle start (`0x3b8686`), space battle start (`0x4d7c96`), and auto-resolve start
    (`0x60cc13`, immediately before `0x60b0d0`);
  - incremented only inside the object death handler `0x392600` right beside `Add_Credits` (`0x27f370`):
    - galactic / auto-resolve branch (`0x3927be..0x3927da`): only when the killer's faction has `Benefits_From_Corruption`
      on a Racketeering-corrupted planet (`+0x2f4 == 3`), or the victim's faction has `Benefits_From_Corruption` and the
      killer owns `NalHutta` / `NalHutta_Story`;
    - tactical branch (`0x39290c..0x392a1c`): only when an ally of the killer holds a `Bounty_On_Faction` ability
      (`0x527260` > 0).
- `IDD_BATTLE_END_DIALOG` moves **no credits** of its own; the credits were already paid in `0x392600`.
- **Visibility and value (`0x895c5..0x89870`):**
  - Shown iff `local_player->+0x454 > 0` **or** `local_player->faction->Benefits_From_Corruption (+0x10b) != 0`.
  - Otherwise `IDC_STATIC_BOUNTY` is explicitly hidden (`0x89622`).
  - When shown, formats `TEXT_SUMMARY_BOUNTY_COLLECTED` with `local_player->+0x454`.
- Matches both 2026-12-03 retail captures: Empire winning at Byss (`retail-425-byss-win.jpg`) has no salvage line; Zann
  Consortium losing at Polus (`retail-425-autoresolve-results.jpg`) shows `Salvage collected: 0`.

### 1.3 Combat efficiency (`IDC_EFFICIENCY_STATIC` / `IDC_EFFICIENCY_STATIC2`, `0x8a0e6..0x8a0fe`, `0x8b345..0x8b424`)

- For each killed unit with `Score_Cost_Credits (+0x878) > 0`, `0x8a0e9` sums `0x370e60(type)` (type combat power `+0xdf0`,
  scaled by member fraction for tactical holders) per side (`xmm8` local, `xmm9` enemy), then multiplies both by
  `0x28aaf0` (`0x8a5cf..0x8a5f8`).
- `total = xmm8 + xmm9`. If `total > 0.0f`, `eff_you = clamp(100.0f * xmm9 / total, 0.0f, 100.0f)`; else
  **`eff_you = 0.0f`** (`0x8b349..0x8b36e`, giving `0%` / `100%` even on a zero-loss victory).
- Formatted as `floor(eff_you + 0.5f)` and `floor((100.0f - eff_you) + 0.5f)`.

### 1.4 Loss rows and layout (`0x88fe0`, `0x8b840`, #1818)

- `0x88fe0` writes text, images and visibility only. No control is moved, so the rows stay under the divider with or
  without heroes, and the loss values and efficiencies appear only in their own controls (FoC's and TR's templates have
  none). The loss headings keep their caption.
- `0x8b840` fills 12 rows a side from the scroll offset: the icon, the bare type name, and for a count above 1 `x%d` as
  the icon's own text (`0x1c3b00` -> `0x1eb600`: right edge on the icon's right edge, bottom on its bottom [M: y down]).
- Which units: `0x485b50` reads one of the scoring script's two battle tables, by the type of the running mode (vf `+0xe0`).
  - **Galactic mode:** `TacticalTeamKillStatsTable`, which the script fills only in `Galactic_Unit_Destroyed_Event`. A campaign
    battle ends here: `0x3639d0` gives the result to the parent mode, ends the battle mode, then opens the dialog with the
    parent mode. So the lists hold lost companies, ships, stations and orbital structures, not single soldiers or a carrier's
    squadrons. A company that keeps survivors is not listed.
  - Ground buildings: on a win of the attacker `0x2bff60` clears the planet's list before the losses are signalled, with killer
    -1 (`0x4b7350`), and `0x4bb4a0` signals no death without a killer. So buildings are listed only when the defender holds
    [H by reading, not seen live].
  - [port] `battle_losses` lists what the battle itself destroyed. Not modelled: units that the write-back removes from a
    non-playable loser (`0x2a6710`) and a fleet squadron left below its refill threshold (`0x2b4660`), which retail counts
    too [M].
  - **Tactical mode** (no parent mode, a skirmish): `TacticalKillStatsTable`, filled by `Tactical_Unit_Destroyed_Event`. A team
    container sends that event when its last member leaves (`0x4058c0`). [port] Not modelled: a skirmish lists the units.
  - Retail TR, 2026-12-26: a lost infantry company is one row with the company's name. In a won space battle the enemy's TIE
    squadrons, launched from ships and stations, were wiped out and had no row; its ships, both Golans and its shipyard had.
- `0x88fe0` skips a type whose `Score_Cost_Credits` (`+0x878`) is below 1, before it looks at the named-hero flag. Each table
  entry is one `Get_Game_Scoring_Type` (`0x57d0c0`).
- Order: the lists are maps keyed by the type's display name (`0x8c550`, `+0x140`), ascending; equal names share a row.
  Named heroes (`+0x13`) go to the portrait line only.
- Companies lost aboard their transports are listed. The port has no transport objects in a space battle: ground companies
  stay in orbit and survive (#2147).
- Names wrap down from the template's top edge: in the TR captures of 2026-12-11 and 2026-12-17 one-line and two-line
  names start level.

**Port differences:** filed in #1150 (`battle_summary.hpp`, `battle_summary.cpp`, `app_screens.cpp`, `gui_screens.cpp`).

## 2. Galactic fleet slots and fleet organiser (`q1`/`q2`/`q3`) [H]

### 2.1 Third and fourth arriving fleets (`0x3f7d70`, `0x56a1e0`)

- On final arrival (`0x56a1e0`) without a requested slot (`want_slot == -2`), `0x56a840` calls
  `0x3f7d70(planet_beh, planet, fleet, preferred_slot)` (where `preferred_slot` is fleet data `+0x4c`).
- `0x3f7d70` builds the 4-entry candidate array `{ preferred_slot, 1, 2, 0 }` (`0x3f7d96..0x3f7daa`) and returns the first
  slot in `0..2` not held by another fleet of the same owner in the planet's orbit.
  - With two own fleets in slots 0 and 1, a **3rd arriving fleet** takes slot 2 (Pane 3, `q3`).
  - When slots 0, 1, and 2 are all occupied by the same owner, all four candidates fail and `0x3f7e46` (`xor eax, eax`)
    returns **slot `0`** (shared). Arrival never merges into slot 0; only an explicit requested slot 1 or 2 (`want_slot`,
    from a map drag-drop) merges into that slot's same-owner occupant via `0x433dd0` (`0x56a87c..0x56a934`).
- In the own-orbit organiser (`0x3e2cf0` at `0x3e350e..0x3e3928`), Pane 1 (`q1`) gathers **all** local slot-0 fleets
  (`0x3f9370(..., slot=0)`) into one unit grid, and zooming into the planet consolidates them through `0x3d5050` (already
  in #1022).
- **Port status:** matches `GalacticSim::arrive` (`engine/galactic/src/campaign.cpp:1927-1935`) and #1022.

### 2.2 Enemy fleet pane, drag permission, and empty organiser pads during drag

- **Layout dispatch (`0x3e85e5..0x3e86e8`):** walks the planet's orbit (`0x395900`). If **any** visible non-empty fleet
  does not belong to the local player (`0x39a2c0 == 0`), **or** orbit owner `0x3f9270(planet) != local_player` (starbase
  owner if starbase level > 0, else first non-stealthed orbiting fleet's owner, else first stealthed fleet's owner), retail
  runs the foreign-orbit builder **`0x3e1b70`**. Otherwise it runs the own-orbit builder **`0x3e2cf0`**.
- **Enemy fleet pane (`0x3e1b70`):**
  - **Pane 0 (`q1` = `0x79`, header `q1_0000` = `0x78`):** gathers **all visible foreign fleets** (`owner != local`) across
    **all slots 0..2** (`0x3e1c40..0x3e2458`). If full fleet contents (`0x50b3f0`) are hidden but partial visibility
    (`0x50bb10`) holds, only the single unit with the highest `type + 0xdec` reveals its icon (`0x3e221e..0x3e22e2`); all
    others use `i_button_unknown.tga`.
  - **Local player's own fleets in foreign-orbit layout (`0x3e24a3..0x3e24de`):** slot `1` goes to **Pane 1 (`q2`)**;
    slots `0` and `2` both go to **Pane 2 (`q3`)** (`0x3e24c9..0x3e24d6`: `cmove r14, 2`).
- **Can an enemy fleet or its pads be dragged?** **No.** In `0x3095c0` (`0x3098cb..0x3098f1`), every unit pad compares
  `unit->owner (+0x58) != local_player_id` and calls `SetDisabled(1)` for foreign units; `0x3e1d1c` also calls
  `SetDisabled(1)` on `q1_0000`.
- **Empty organiser pads during a drag (settles the #515 carry-over question on legacy `docs/re/UI.md` §7.3):**
  - In **own-orbit layout** (`0x3e2cf0` at `0x3e2d80..0x3e2e85`): for all three panes (`0..2`, base pad table `0xa28880` =
    `{0x79, 0x9c, 0xbf}`), every pad without a unit checks `qword ptr [hud + 0x2160]` (active drag component). When 0,
    `SetHidden(1)`; when non-null, **`SetHidden(0)` (shows every empty pad of every pane)**.
  - In **foreign-orbit layout** (`0x3e1b70`): Pane 0 (`q1`, enemy pane) hides all empty pads unconditionally (`0x3e1c90..0x3e1ccd`,
    no check on `+0x2160`), and the drag-empty-pad loop (`0x3e29e0..0x3e2af3`) explicitly skips `r12d == 0` (`0x3e29e3`),
    showing empty pads **only on Panes 1 and 2 (`q2`, `q3`)**.

**Port differences:** filed in #1151 (`engine/ui/src/galactic_hud.cpp:1148` and `engine/apps/game/app/app_hud.cpp:183`).

## 3. Graphics options: sliders, `ShadowDetail`, and `ShaderDetail` [H]

### 3.1 Advanced Video Options slider mappings (`IDD_ADVANCED_VIDEO_OPTIONS_DIALOG`, `0x7ffb5..0x81150`)

User settings live at global `0xa7c230` (read/written by `0x2029d0` / `0x203330`, indexed `0..10` through `0x203ae0` /
`0x203b00` at `+0x1ac..+0x1d4`). Every slider step count (`0x1c91b0`) and apply formula (`0x80e7e..0x81134`):

| Slider | Steps | Stored setting (`0xa7c230` offset / index) | Mapping |
|---|---|---|---|
| `IDC_PARTICLE_DETAIL_SLIDER` | 4 | `ParticleDetail` (`+0x1c8`, idx 7) | float `0.4..1.0` (`s = clamp((v - 0.4)/0.6, 0, 1)`) |
| `IDC_MESH_DETAIL_SLIDER` | 4 | `MeshDetail` (`+0x1cc`, idx 8) | float `0.0..1.0` |
| `IDC_TEXTURE_MIP_DETAIL_SLIDER` | 3 | `TextureMipLevel` (`+0x1ac`, idx 0) | `mip = 2 - round(s * 2)` (`2, 1, 0`) |
| `IDC_WATER_DETAIL_SLIDER` | 3 | `WaterDetail` (`+0x1b4`, idx 2) | `round(s * 2)` (`0, 1, 2`) |
| `IDC_SHADER_DETAIL_SLIDER` | 4 | `ShaderDetail` (`+0x1b0`, idx 1) | `round(s * 3)` (`0..3`: `FIXEDFUNCTION`, `DX8`, `DX8ATI`, `DX9`) |
| `IDC_SHADOW_DETAIL_SLIDER` | 4 | `ShadowDetail` (`+0x1d0`, idx 9) | `round(s * 3)` (`0..3`) |
| `IDC_ENVIRONMENT_DETAIL_SLIDER` | 8 | `EnvironmentDetail` (`+0x1d4`, idx 10) | 8 steps |

`docs/DECISIONS.md` ("Detail lists") keeps named lists in the port; #1023 aligned Shadow Detail to 4 levels (`0..3`).

### 3.2 `ShadowDetail` (`0..3`) has only one render consumer (`0x373ac0`)

- `0x203ae0` has exactly one caller in the binary (`0x25e500`, `GetGraphicsSettings`).
- Across all eight callers of `0x25e500`, the **only** render/gameplay reader of `ShadowDetail` (`+0x1c`) is `0x373ac0`:
  - `ShadowDetail == 0` -> returns `0` (no shadow);
  - `ShadowDetail < type->Blob_Shadow_Below_Detail_Level (+0x17bc)` -> returns `1` (blob shadow);
  - else if `ShadowVolumes` enabled (`0x25de50`) -> returns `2` (stencil shadow volume), else `1` (blob shadow).
- `ShadowDetail` controls nothing else (no shadow count cap, distance cutoff, or shadow resolution).
- **Port status:** matches (`engine/render/src/blob_shadows.cpp`, #1023).

### 3.3 `ShaderDetail` (`0..3`) consumers (`0x13f100` -> `0x1789f0`)

Applied through `0x25d8e0` -> `0x13f0f0` -> `0x178990` (clamped by GPU shader version `[0xa6d55c]` into global
`[0xa12678]`). Its callers across the binary:

1. **Effect technique selection (`0x1aead0`, called at `0x1ae617`, `0x1ae977`, `0x1aeaa3`, `0x1b0519`):** walks techniques
   in declaration order, skips `"MAX_VIEWPORT"`, maps string annotation `"LOD"` via `0x13f120` (`FIXEDFUNCTION=0`,
   `DX8=1`, `DX8ATI=2`, `DX9`/absent`=3`), skips any technique with `lod > shader_detail` or integer annotation
   `"WaterDetail" > GetWaterDetail()` (`0x13f200`), skips `BadVendor0..9` matches, and picks the first passing
   `ValidateTechnique`.
2. **Water detail clamp (`0x17f182..0x17f1b9`):** `ShaderDetail < 3` clamps `WaterDetail <= 1`; `ShaderDetail < 1` clamps
   `WaterDetail == 0`. (**Port matches**, `engine/render/src/world.cpp:906-907`.)
3. **Shadow volume & soft shadow gating (`0x18109f`, `0x182ff9`, `0x18333c`):** `ShaderDetail == 0` disables the shadow
   volume pass (clears pass bit `0x40`); `SoftShadows` requires `ShaderDetail >= 1`. (**Port matches**,
   `engine/render/src/renderer_graph.cpp:730-731`.)
4. **Special particle / distortion emitters (`0x12fde0`, `0x12fe50`, `0x14fd40`, `0x14ff60`, `0x1501c0`, `0x1503c0`):**
   emitter kind `0xc` requires `ShaderDetail > 0` (`>= 3` at `0x14ff86`).

**Port difference:** `pick_best_technique` (`engine/materials/src/effect_loader.cpp:91`) always picks the highest LOD and
ignores `shader_detail` / `water_detail`. Filed for triage in #1152.
