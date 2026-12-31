# Tactical command-bar components with no port counterpart

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export and the disassembly (#296, 2026-11-24). Tiers: **[H]** read
directly, **[M]** inferred with good support, **[L]** guess. Addresses are image offsets from 0x140000000.

Follow-ups: garrison_respawn_counter #474, overhead status icons #475, st_ability_icon #476, tactical_sell #477, skirmish_upgrade #478.

## 0. Table layout (both readings are right) [H]
`FUN_140347b50(id)` returns `(&DAT_140a174e8)[id*9]`, i.e. the component pointer at **0xa174e8 + 0x48*id**; the name pointer is at
**0xa174e0 + 0x48*id** (0x347b70 scans from `PTR_s_i_main_commandbar_140a174e0`, so id 0 = i_main_commandbar). The issue's
"0xa174e8, name at +0x40, id = index + 1" is the same address (0xa174e8 + 0x48*(id-1) + 0x40); #437's "0xa174e0, name +0,
component +8" is the natural base. Other getters on the same slot: 0x347af0, 0x347b20 (vf +0x80), 0x347bf0 (vf +0x78 =
hide(1)/show(0)), 0x347c30 (vf +0x148 = set text), 0x347c70, 0x347cd0.

Ids: building_cap_text 0x2b8, building_cap_number 0x2b9, tactical_sell 0x217, skirmish_upgrade 0x232, garrison_slot_icon 0x105,
garrison_respawn_counter 0x231, st_garrison_icon 0x103, st_ability_icon 0x102, st_hero_icon 0xf8, st_hero_health 0xf9,
lt_weather_icon 0x104, remote_bomb_icon 0x380, bribe_display 0x339, bribed_icon 0x37e, surface_mod_icon 0x37f,
cs_ability_button 0x278, cs_ability_text 0x279, ds_shell 0x106.
Search: every one of the 717 `call 0x347b50` sites with an immediate ecx (s296/ecx.py), the other getters (decomp grep), rip refs
to each slot (none) and `cmp/sub reg, id` in 0x2d0000-0x3f0000 (s296/cmpscan.py).

## 1. Answers by family

### Caps: galactic, already ported [H]
building_cap_text 0x2b8 is labelled TEXT_BUILDING_CAP in 0x3c5fc0 (planet panel, next to TEXT_UNIT_CAP); building_cap_number
0x2b9 gets "%d/%d" = 0x3f8af0(planet) / 0x372740(planet type, planet) in 0x3e4cb0 (0x347c30(0x2b9) right after 0x2b7). Only
galactic code names them. Port: galactic_hud.cpp:238/245 already has both. **Drop.**

### Selected-type icons
- **st_hero_icon / st_hero_health: dead [M].** No lookup anywhere (no immediate id at any 0x347b50 / getter call, no slot ref);
  the per-unit grab icon is st_grab_bar 0xf3 + st_health_bar 0xf4 (0x3120c0 -> 0x2e9800, record at HUD +0x1ff8), which the port's
  unit icon already covers. Only trace: 0x2e1021 tooltip `cmp ecx, 0xf8` (a branch, no producer). **Drop.**
- **st_ability_icon (0x102): tactical, per-unit overhead icon [H code, M "active"].** See "Overhead status record" below: record
  [3]. Texture set in 0x2e7fd0 only for a unit allied to the local player (0x39a2c0 -> 0x2823e0, relation 0): for ability slot
  s = 0, 1, kind = 0x2f62f0(hud, obj, &type, s) (0 = none; also 0 while the record (+0xf0) cooldown timers block it, or
  0x39bbd0 refuses); state from 0x2f9870 (3 = recharging) or 0x39b480 && (0x39b950(obj,kind,1) ? 2 : 1). Only state **2** sets
  a texture: slot 0 -> vf +0xa0 (icon), slot 1 -> vf +0xa0 if slot 0 had none, else vf +0xd8 (second layer). Texture =
  0x43eaf0(&DAT_140b2f2e0, slot, type): the ability's own icon string (ability +0x200 when +0x210 != 0) else the per-kind default
  (table 0x30 per kind). Not allied: both textures cleared. Shown and placed every frame (0x31de70: vf+0x78(0)) centred above
  the health bar: y + bar_h/2 + icon_h/2 + 3, shifted left by (weather_w/2 + icon_w/2)/2 when the weather icon shows (ported, #296).

Port (#476): `ui::overhead_ability_icons` gives the unit's two icons from `abilities_from_s9` over that one unit: for slots 0
and 1, the HudAbility icon (Alternate_Icon_Name, else `ability_icon(type)`) when the ability is active and not recharging
(state 2), else none. [port] a slot is the unit's command-bar button order (ascending ability type), not the XML slot order;
the 0x2f62f0 gates (the record cooldown timers, 0x39bbd0) are not ported, and 0x39b480 (unidentified) is not mapped. app_hud.cpp fills `HudUnit::ability_icon` for
selected and hovered units. `WorldHud` draws them for allied units on st_ability_icon's Base_Layer at atlas size x Scale:
slot 0's, then slot 1's as a second layer sharing its centre (the first layer when slot 0 has none). [port] centred 3 px
above the top of the bar stack, not the health bar, because the port stacks the shield and power bars over the health bar;
the 3 is read as pixels [M]. [port] none while the health bar is hidden, and nothing (not the component's own
Icon_Texture_Name) when no slot is active: whether retail keeps the last texture then is not traced. The weather shift is ported with lt_weather_icon (#296). "Allied" is the host's diplomacy predicate (#536).

### Overhead status record (0x2ddac0 build, 0x2e7fd0 + 0x31de70 update; tactical only) [H]
0x302620 runs 0x31de70 when HUD +0x211c > 1 (2 space, 3 land: 0x28b080 maps mode type 1 (land) to 3 and type 2 (space) to 2 [H], lane-c 2026-11-26) and +0x26a5. Units: the hovered object (+0x2030) and the local
player's selection (0x2ad080). Per unit a 0x58 record at HUD +0x2018: [0] health bar, [1] shield bar, [2] st_control_group,
[3] st_ability_icon, [4] st_garrison_icon, [5] lt_weather_icon, [6] array of garrison_slot_icon (count = type +0x2360
Num_Garrison_Slots, created hidden), [7] bribed_icon, [8] remote_bomb_icon, [9] surface_mod_icon. All hidden when 0x35f470
(not visible to the player) or 0x2e7fd0's off-screen flag. Port counterpart: WorldHud (engine/ui/src/hud_world.cpp, the
bars / brackets / control group of selected-or-hovered units) fed by HudUnit (hud_world.hpp) from app_hud.cpp:950.
- **bribed_icon 0x37e [H vis, M meaning]:** shown iff obj byte +0x3cc != 0 (0x31de70); texture = own Icon (i_sa_tactical_bribe.tga)
  for an allied unit (0x2e7fd0). +0x3cc is set to 1 only by 0x5b07c0 (Tactical_Bribe apply, after the convert) [H], so "this
  unit was bribed". Placed right of the health bar: x + bar_w/2 + icon_w/2, bar y.
- **remote_bomb_icon 0x380 [H]:** shown iff 0x3972c0(obj) > 0 = obj +0x328 summed over team members; +0x328 += 1 in 0x38d320
  (attach to parent at a bone) when the attached object's type has Friendly_Damage_Amount (+0x23ec) > 0 - only
  Proj_Remote_Bomb (200) in FoC data. So "a remote bomb is stuck to it". Texture i_icon_bomb.tga. Right of the health bar, plus
  the bribed icon's width when that shows.
- **st_garrison_icon 0x103 [H]:** texture i_garrison_flag.tga iff obj +0x3a2 & 2 (else none), allied units only; always "shown",
  right of the health bar (same spot as bribed_icon). Bit 2 is set by the spawners 0x2a5a60 (param 6) and 0x2a00b0 (source
  +0x3a6, which 0x2a1eb0 sets for the start-force garrison spawn) [H]: the skirmish start-force / spawned garrison units.
  Same flag also swaps the grab-bar icon's second layer to this texture (0x311ab0 land branch).
- **garrison_slot_icon 0x105 [H]:** one per Num_Garrison_Slots; hidden if obj +0x3a0 & 0x80, else shown with alternate texture 0
  (i_dialogue_radio_on) for slot i < cap - free and its Icon (radio_off) otherwise, free = 0x3954b0 = Num_Garrison_Slots minus
  the summed Garrison_Value (+0x23ac) of the contained objects (obj +0xf8 list). So occupied slots lit, left to right. Row centred
  on the bar x, below the bar (y - (h - DAT_140b2767c)), step = icon width.
- **lt_weather_icon 0x104 [H] (#296):** status slot 5. Shown iff the gate 0x2f9950 holds for the unit, or, through behaviour 0x16, for any member of its team:
  - the weapon at obj +0x324 in the type's Projectile_Types (+0xc48) has Projectile_Category (weapon +0x1fe8) 4, 6 or 7, and the current weather's accuracy modifier 0x468750 for that category is below `Min_Accuracy_For_Icon` (DAT_140b16bbc, GC +0x13bc, FoC 0.4);
  - or the object has TURRET (behaviour 0x0b), and category 4's modifier is below that value;
  - or its sight modifier 0x468510 is below `Min_Sight_Range_For_Icon` (DAT_140b16bc0, +0x13c0, 0.5).

  The texture is the current weather record's Icon_Name (0x468860; the default record while the blend +0x448 <= 0.5) with its first 14 characters dropped and `i_pa` (0x85d670) put in front: `i_encyclopedia_weather_rain.tga` becomes `i_pa_weather_rain.tga`.

  Placement: centred above the health bar, y + bar_h/2 + icon_h/2 + 3. While the ability icon shows, the two move apart by (weather_w/2 + ability_w/2)/2: the weather icon right, the ability icon left.

  Port: `TacticalBattle::UnitHudStatus::weather_accuracy` / `weather_sight` (a Weatherproof owner reads 1.0 [M]) and `ui::weather_status_icon` give `HudUnit::weather_icon`. `WorldHud` draws it as above the port's bar stack, for any owner. [port] the team walk is the member's own check, because the HUD's units are the members.
- **surface_mod_icon 0x37f [H]:** shown iff the string at (obj +0xf0) + 0x168 (or a team member's) is non-empty; that string
  is the texture, drawn left of the health bar. The component's own Icon_Texture_Name (i_sa_tactical_bribe.tga) is a
  placeholder.
  - **The record.** obj +0xf0 is the TacticalCombatantDataPackClass (RTTI; ctor 0x380540, created on demand by 0x390fc0);
    the std::string at +0x168 is its micro-chunk 0x29.
  - **The writer.** SurfaceFXBehaviorClass's step 0x5ee820, when an instance enters a new surface. It sets the string to
    that surface's SURFACEFX.XML `Status_Icon_Name` when the surface has an effect:
    - good ground 12: Defense_Mod or Damage_Mod is not 0, and the object is not converted (obj +0x3a2 & 4);
    - high ground 13: FOW_Reveal_Range_Mod or Fire_Range_Mod is not 0 (same conversion test);
    - slow ground 14 / water 4: Speed_Mod is not 0;
    - damage ground 15 / lava 8: Terrain_Damage > 0;
    - infantry ground 16: the Status_Icon_Name is not empty.
  - Otherwise the string is cleared, unless the new surface is in mask 0xf150 = {4, 6, 8, 12, 13, 14, 15}: then it stays.
    So mud (6) keeps the previous icon (a quirk: mud's own icon is never set).
  - **Port (#296).** `SurfaceSettings::status_icon` parses Status_Icon_Name and `surface_status_icon` is the rule.
    `CombatSystem::surface_icon_step` folds a unit's SurfaceFX_Name entries (`UnitDesc::surface_fx_icons`: all of them,
    also those without a sim term) for its current surface, and `TacticalBattle::unit_hud_status` passes it on.
    [port] The sim keeps no string: `TacticalHudReader` holds it per unit and applies the step when the surface under the
    unit changes. A unit is followed only while it has the status record (selected or hovered), so a change in between
    is applied when it is next shown. The first sight applies the step too (retail's first update makes the instances
    and does not evaluate).
  - **Position [H].** 0x31de70 slot [9]: x = bar.x - bar_w/2 - icon_w/2 at the bar's point (the bribed icon's
    x + bar_w/2 + icon_w/2, mirrored), shown while the string is set.

Port (#475): `TacticalBattle::unit_hud_status(id)` reads the four inputs: bribed from `AbilitySystem::bribed` (a saved per-object
flag set at the Tactical_Bribe owner change, [port] also true for a member of a bribed team container), bombs from
`CombatSystem::stuck_bombs` summed over a team's members, the garrison flag from `flags_3a2 & 2` or [port] the SkGarrison
start-force ids (the port does not set bit 2 on the start force, so the hangar engine check is unchanged; re-delivered units are
not flagged), and the slots from GarrisonSystem capacity / used. app_hud.cpp copies it into `HudUnit` for selected and hovered
units; `WorldHud` draws the icons beside the health bar, so [port] none while the health bar is hidden. The slot row sits just
under the bar [port]; retail's offset constant is not read. Not ported: the slot row's hide test (obj +0x3a0 & 0x80, the death
clone bit, which a selectable unit does not carry), and any bribed-icon width a hostile bribed unit may reserve before the bomb
icon (retail shows bribed_icon by +0x3cc but gives it a texture only when allied; the port adds the width only when it draws the
icon). "Allied" is WorldHud's hostile predicate, which the game host sets from the battle's diplomacy (#536).

### Garrison respawn counter (0x231): tactical HUD button [H rule, M position]
Created once (0x2e9700, HUD +0x2028), texture = Icon i_button_skirmish_reinforcements.tga, Build overlay i_button_build.tga.
- Show: 0x280c50 (player) when 0x28afb0 and player +0x2f8 == 0 and +0x2e8 == 0 (start-force garrison gone): arms the timer
  (+0x2f0, duration Faction Garrison_Reinforcement_Delay_Seconds +0x2ee4) and, for the local human player (+0x60), 0x30a8b0
  shows it with fill 0.
- Value: each player tick 0x287e70 -> 0x311a60 vf +0xf0(fill) with fill = 0x4ad2a0 = elapsed / duration (0 -> 1).
- Hide: at expiry 0x287e70 -> 0x2f8d80 for the local player, with Reinforcements_Ready SFX (faction +0x22a0).
- Place: 0x318720 at (30 - W/2, H/2 - 60) in the centred GUI space -> 30 px right, 60 px down from the top-left [M]; the hero
  grab-bar icons (+0x2008) follow to its right, step = width + 5.
Port (#474): `TacticalBattle::garrison_respawn(player)` gives the fill from the SkGarrison timer (-1 = none); the host
feeds the local player's to `TacticalHudFrame::garrison_respawn`, and `TacticalHud::build_garrison_respawn` draws the
component with its dial at the [M] point above.

### Tactical sell (0x217) [H trigger/text, M click path]
Hover action 10 (0x2ad280): the object is the local player's (+0x58) and has the sell behaviour slot (+0x35d != -1), not in a
build placement (DAT_140b29fc0) -> cursor 0x1d (TacticalSell, 0x38b60). Click -> 0x41f70 case 9 "Activate command bar tactical
sell menu" -> 0x2dd250: one clone at HUD +0x20d8 (user data 0 = object), state +0x20b4 = 0, text
`L" %s %s ($ %d) "` = TEXT_BUTTON_SELL, the type's name (type +0x140), refund 0x374590(type, obj); width from the text.
0x2fcf70 keeps it at the object's projected point (+ the drag offset); it goes when the object dies / is removed (+0x3a0 & 2).
Hovering it gives cursor 0x1d (0x2f5fee).

Port (#477):
- **Offer.** `TacticalBattle::sell_refund(store, player, object)` (const) answers with the refund `tactical_sell` would credit:
  the same pad lookup and amount (`pad_sell_refund`), for a live object of the player's with the TACTICAL_SELL behaviour (the
  +0x35d test) that is also the built object of a pad ([port]: the only objects the sim's sell accepts; the sim's command
  itself does not test the behaviour). A locked pad still answers; the command is then refused.
- **Cursor.** `fill_cursor_hover` sets `CursorContext::sellable` for an own object with an offer, and `choose_pointer` gives
  POINTER_TACTICAL_SELL for it, selection or not ([port] before GARRISON_IN; the hover actions' order is not traced).
  `over_sell` gives the same pointer over the button.
- **Button.** A world right click on such an object opens the button (`App::sell_object_`) and is spent there: no order.
  This is code 4 (the right button up) dispatching action 10 to 0x41f70 case 9 (see "The right click"; #477 had the
  left click, which selects in retail). [port] Any other world click closes it (retail's close path besides death is not
  traced), and so do the sell click, the offer ending (sold, dead, changed owner) and a new battle.
- **Draw.** `TacticalSell::draw` draws tactical_sell at the projected point with the caption `sell_button_text`
  (" TEXT_BUTTON_SELL <Text_ID name> ($ <refund>) ") in the component's font, colour and outline. [port] the button is the
  Icon_Texture_Name (Mouse_Over_Texture_Name while hovered) stretched to the text's width at its atlas height x Scale; the
  drag offset is not ported.
- **Click.** A left click on it sends TacticalSell {object} (command 34), [M] as retail's click path.

### skirmish_upgrade (0x232): tactical "sidebar" column [H] (#478, #548)
**Lists `0x317480`.** The HUD update `0x30c3b0` runs it every second frame (the +0x2120 toggle), in tactical modes only.
Each slot is a clone of 0x232.
- **Mark:** every slot of list 0 (+0x1130) and list 1 (+0x1148) is marked stale.
- **Completed:** the object manager's DUMMY_UPGRADE list (+0x378: obj +0x397 != -1, the slot of behaviour 0x65), in insertion order. It keeps:
  - live objects only (obj +0x3a0 & 2 clear);
  - objects whose owner is the local player or allied to it (`0x2823e0`, diplomacy 0);
  - types with Show_In_Sidebar_When_Complete (+0xca).

  Each goes into list 0 through `0x2deba0`, at the front when Show_In_Sidebar_Tray (+0xcb) is false. The slot gets:
  - Icon_Name, or missing.tga when empty;
  - fill 1.0 and no text.

  A Tray = False slot also places a `p_icon_corrupt.alo` model.
- **In progress:** queues 2 (Tactical_Units) and 3 (Tactical_Upgrades) of the local player and its allies, the head item
  only. The item needs DUMMY_UPGRADE in its generic set (`0x370320(t, 0x65, -1)`) and Show_In_Sidebar_While_Building (+0xc9).
  - **No Previous level:** a list-1 slot.
  - **Otherwise:** the list-0 slot of the Previous level, with user[2] = the item.

  The slot gets the item's icon, the fill p and the text `"%d%%"` of (int)(p × 100).
- **Interdictor `0x2ded90`:** space (+0x211c == 2), not a skirmish (`!0x28afb0()`), and `0x282750(local) == 3`, the
  interdicted retreat refusal. The slot shows Icon_Alternate_Texture_Name[0] (i_interdictor_block) and has
  user[2] = 1. Its tooltip (`0x2e32f0`) is TEXT_ENCYCLOPEDIA_RETREAT_UNAVAILABLE. This corrects the old "land skirmish".
- **Weather:** land (+0x211c == 3), when `0x468860(weather)` names a texture. That record is the current type's above
  intensity 0.5, else the clear record. [M] The texture is the WeatherModifiers Icon_Name. This corrects the old "space".
- **Sweep:** every slot still stale is removed.
- **Chain sharing `0x2deba0(type, list, at_front)`:**
  - a slot of `type` is kept;
  - a slot of a lower level of its chain (Previous walk) takes `type` in place;
  - a slot of a higher level (Next walk) means `type` is not shown;
  - otherwise a new slot is made.

  So there is one slot per chain, showing the highest completed level.

**Placement `0x301190`** runs every frame in tactical modes.
- **The data:**
  - Offset (−19, 309) on top of x = good_hero_frame's x (HUD +0x10e8, through component 0x27d);
  - Default_Offset (50, −38), replaced by Default_Offset_Widescreen at an aspect of 1.75 or more when that is set;
  - Size.x = −5, the gap;
  - Size.y = 0.8, the icon scale [M];
  - Icons_Per_Column from GameConstants (+0x124c, 13).
- **The top set:** the specials, then the run of Tray = False slots of list 0. They go down one column with no wrap.
- **The gap:** y += Size.x.
- **The tray:** the rest of list 0, then list 1. It wraps every Icons_Per_Column rows to x + 50, and each new column starts
  back at Offset.y.
- **Frame piece (Blank_Texture_Name index):**
  - a lone tray slot: whole;
  - first: top, last: bottom, the rest: middle;
  - list 1 alone: top for every slot (a retail quirk);
  - the weather slot: whole, or top over an interdictor (bottom);
  - Tray = False slots: none.

**Port** (`engine/ui/upgrade_sidebar.hpp`, `TacticalHud::build_sidebar`, `TacticalBattle::sidebar_feed`):
- **The rules:** the list rules and the placement above, with tests (`test_upgrade_sidebar.cpp`, `test_hud_stage2.cpp`).
- **The lists** rebuild every frame instead of every second frame.
- **The specials** stay at the front. Retail reuses list0[0] / [1] for them, so it can repaint an older slot (a quirk not kept).
- **The anchor:** good_hero_frame's x is taken as the canvas's right edge, where the port pins the local hero bar [L].
  The 1024 × 768 GUI units map one to one to canvas units [M].
- **Not drawn:** the interdictor tooltip and the `p_icon_corrupt.alo` models. The sidebar has no hit boxes.
- **"Object order"** is the port's insertion order of the battle's objects [M].

### Corruption / FoC
- **cs_ability_button / cs_ability_text: tactical ability palette [H] (#296, 2026-12-02).** See "Ability palette" below.

### The right click: hover actions 10 (sell) and 11 (ability palette) [H]
- **Mouse events.** The window procedure maps WM_RBUTTONDOWN (0x204) to event 2 and WM_RBUTTONUP (0x205) to event 3 and
  passes them to 0x30fc0. With the default mouse scheme (+0x121, table 0x9cf230) event 3 becomes code 4; the other scheme
  (+0x120, table 0x9cf2a0) maps the events to 9..17.
- **Code 4 (right button up).** In tactical (mode vf +0xf0) it classifies the hovered object (0x39980 -> 0x2ad280) and, for
  action 10 or 11, calls 0x41f70 with it: case 9 (sell, 0x2dd250) or case 10 (palette, 0x307de0). The right button down
  (code 3) runs the same dispatch through 0x319ea, whose filter also lets 10 and 11 through.
- **Code 1 (left button up).** Actions 10 and 11 become action 1 (0x41f70 case 0, select the object). So a left click on
  an own sellable building or ability unit selects it, and the right click opens the button or palette.
- **Not traced:** the path at 0x30fc0 that dispatches 9..11 on a left button up while 0x35f790 (mode +0x1f0 +0x30) is
  set.
- **Action 11 (0x2ad280) [H].** The object is the local player's (or allied with type byte +0x27 set). It is in the local
  player's selection (0x20a980 on the selection at +0x1c0 + player x 0x48: the not-selected branch returns 1 / 4 / 0x20 /
  0x21 first), action 0x21 does not apply, and 0x398470 holds.
- **0x398470 [H].** It returns 1 when the object has any special ability, type 1..0x4c (its own ability pointer at +0x7c +
  2 x type). For a team object, when the registry 0x43fa90 says the type is a member's, it walks the members (behaviour
  0x16) with 0x3986b0. So: "has an ability", not a particular palette set (this corrects the earlier [M] reading).

Port: `App` (app_input.cpp) opens both on a world right click: the tactical_sell button (#477 had the left click) and the
palette for an own selected unit with an ability (`abilities_from_s9` over it). Neither is an order. [port] Only own units
(not the allied +0x27 case); the other mouse scheme and the 0x35f790 path are not ported.

### Ability palette: cs_ability_button (0x278) / cs_ability_text (0x279) [H]
The data (COMMANDBARCOMPONENTS.XML): the button is a TextButton with Mouse_Over_Texture_Name
`i_special_border_button_mouseover`, Build_Texture_Name `i_button_sa_recharge` (the dial), Base_Layer 5, Offset (40, 0) and
Default_Offset (10, -22). The text is a TextButton with Icon_Texture_Name `i_sa_blank_button` (mouse-over `_over`), Arial 8
black, Text_Offset (4, 0), Left_Justified, Base_Layer 5, Size (10, 0).

**Build `0x307de0(hud, obj)`**, tactical modes only (+0x211c is 2 or 3), for an object allied to the local player
(0x39a2c0(obj, local, 0)):
- **Slots.** kind0 = 0x2f62f0(hud, obj, &type, 0), kind1 = the same for slot 1: the type's ability in that slot (0x374b50),
  0 when the record (obj +0xf0) timers block it or 0x39bbd0 refuses. kind0 == 0: the palette is closed (+0x20ac = 0) and
  nothing is built.
- **Rows.** Row 0 is one clone of each component (+0x2070 button, +0x2080 text) with user data (kind0, state == 1, type, 0,
  ...). Row 1 (+0x2078, +0x2088) has user data (kind1, ..., type, 1, kind0) and is hidden when kind1 == 0.
- **Content.** The button icon is 0x43eaf0(slot, type): the record's Alternate_Icon_Name, else the per-kind default. Its fill
  comes from 0x3108b0. The text is 0x43f340(slot, type): the record's Alternate_Name_Text, else
  `TEXT_TOOLTIP_ABILITY_<name>_NAME`, localized.
- **Width.** w = (int)(max(text width row 0, row 1) x HUD +0x1000) + the text's Size.x. Both bars get width w and the pivot
  (w / 2, 0) (vf +0x240 / +0x248).
- **Placement.** The click pixel (+0x212c / +0x2130) is unprojected into the GUI scene (0x261a70, camera +0xfc0). Row 0's
  button is at that point + Offset (kept as +0x20a0); row 0's text at + Default_Offset.x (0x34c050, the widescreen value
  at an aspect of 1.75 or more); row 1 is Default_Offset.y lower. Each point is projected back (0x261e40) and scaled to
  pixels (+0x1008 / +0x100c).
- **0x3108b0 (state and fill).** It reads the slot's state as 0x2f6410 does: 2 = active, 3 = recharging (fill from
  0x2f9870), 4 = cannot activate. It returns the recharge fill for state 3, else 0; the button is never disabled
  (vf +0x80(0)).

**Update `0x2ff5a0`, every frame while open:**
- **Close.** The palette closes (0x2f8d00 hides all four) when the unit dies (+0x3a0 & 2), or when the cursor's GUI point
  is more than **150** from row 0's button. 0x2f8d00 is also called when the unit is removed (0x2f.., HUD +0x2098 ==
  obj) and at the HUD reset.
- **Refresh.** Otherwise the fills are refreshed: 0x3108b0's value, 1.0 when that is 0.

**The ability lists `0x31b590`.** While open, the unit is added to the command bar's user list of kind0 and kind1, so the
command bar's ability buttons for those kinds also act on it.

**Click [M].** The clones keep the user-data layout of the special ability buttons. The ability click 0x346ea0 reads kind
[0] and the list selector ([3] == 1 -> [4]), so a palette click acts as the command bar's button for that kind. 0x30edf0,
the autofire toggle, reads the same data. The clones' own click handler is not traced (vtable).

Port (`AbilityPalette::draw`, `AbilityPalette::update`, `HudAbilityPalette`, test `test_ability_palette`):
- **Rows.** The host passes the unit and the click pixel. The rows are `providers.abilities` over the unit alone, the
  first two, each with its icon, recharge dial, active (selected) look and name (`HudAbility::name_key`). [port] A slot is
  the command-bar button order (ascending ability type), as for st_ability_icon (#476); the 0x2f62f0 gates are not
  ported.
- **Placement and close.** As above. [M] GUI units are canvas units. [M] The bar's left edge is at its point (the w / 2
  pivot). Closed past kPaletteReach (150), or for a unit with no ability; the host also closes it when the unit is gone or
  no longer the player's.
- **Click.** A left or right click on a row's button or bar is `ability_button_click` for that ability, with users = the
  selection's users of it plus the unit. [port] The row under the cursor draws the Mouse_Over textures (the rows are hit
  ids allocated by the command bar, separate from components).
- **bribe_display 0x339: both.** The galactic use (0x3e1500 fills it with the drag cost, red when above the credits; 0x3dd890
  places it) belongs to the galactic HUD. Tactical [H]:
  - **When.** 0x2ad280 (the hover handler) hides it (0x3d28d0) for every object, except while a Tactical_Bribe targeting
    runs over a target the bribe accepts (0x37c380): then it calls 0x3e3f20(HUD, user, target).
  - **Content.** 0x3e3f20 sets the primary text (vf148(..., 1, 0)) to TEXT_BRIBE_DISPLAY_TEXT and the second text
    (vf148(..., 0, 0)) to "%d" of the cost 0x5b0ec0 (Tactical_Bribe_Cost x Bribe_Modifier_On_(Un)Corrupted_Planets; the
    target's team container when it is a member). It shows the component only when (int)cost > 0.
  - **Position.** 0x3ddee0, in GUI space (y down), with the size from vf 0x2a8: x = cursor.x + w/2 + 20,
    y = cursor.y - (h/2 + 20); if x + w/2 passes the right edge (HUD +0xff8), x -= w + 40; if y + h/2 passes the bottom
    edge (+0xffc), y += h + 40.
  - **Look.** The XML: I_bribe.tga, EmpireAtWar-Medium 7, green 64 255 64, emboss, Base_Layer 1, Left_Justified, Text_Offset
    (-78, 7), Text_Offset2 (47, 7).
  - **Port (#296).** `AbilitySystem::targeting_bribe_cost(users, 59, target, frame)` runs targeted_ability's checks without
    acting and returns the cost (-1 when no user's bribe accepts). The app feeds it as `TacticalHudFrame::bribe_cost` while
    the Ability pick is a bribe, for the object under the cursor; `TacticalHud::build_bribe` draws the component there.
    [M] The size is I_bribe.tga at Scale; the right and bottom edges are the canvas's.
- **ds_shell 0x106: dead [M].** No lookup; the Death Star switches are deathstar_switch etc. (port already handles them).

### Orbital bombardment switch: pb_switch (0x379) and pb_switch_recharge (0x37a) [H]
The human player's land orbital bombardment (#717). The commandbar data makes pb_switch a TextButton (Icon_Texture_Name
`i_button_special_pb_switch_03`, Icon_Alternate_Texture_Name `_00`) and pb_switch_recharge a Smooth_Bar Bar.
- **Update 0x314360, every frame.** In land (+0x211c == 3) with the PlanetaryBombardManager (mode +0x40): shown =
  0x528a10(manager, local player), the record's enabled byte, gated as the bombing run's 0x494410 (no global suppress; not a
  skirmish, or the skirmish's special-weapons flag 4). Shown: both unhidden; ready = 0x528970 (enabled, available +1, not
  in progress +0x20); the icon is Icon_Alternate_Texture_Name entry 0 when ready, else 0x34c340 (the Icon_Texture_Name);
  vf+0x80(!ready) disables it; the bar gets 0x5294d0's fraction (0x351a90). Not shown, or space: both hidden. Either way it
  moves both components' bones in the shell model (z 8 shown, -10 hidden) [port: not done, the shell stays still].
- **0x5294d0, the bar** (record 0x48 bytes: +0 enabled, +1 available, +4 ready frame, +8 interval, +0x10 last start, +0x20
  in progress, +0x40 timer only). Not enabled: 0. Not timer only and the player's gate 0x5275a0 closed: 0. Available and
  idle: 1. Else (now - S) / (E - S), with E = the ready frame when idle, now + interval in progress: 1 once now >= E, 0 when
  E <= S, S == -1 or now <= S. [M] with the gate open the original also returns 1 in the game modes 0x28af80 / 0x28b060
  name; not ported, as for the bombing-run dial 0x495250.
- **Click 0x2e7bc0** (the switch's handler, through the thunk 0x347930): flips HUD +0x2ae6. Off -> on in land: 0x5296d0
  plays the record's ship type's +0x1360, which is SFXEvent_Bomb_Run_Select_Target (SFXEvent_Bombard_Select_Target +0x1380
  is read by nothing, so stock data starts the pick silently); then the blob (+0x2ae8) with the local faction's
  Bombardment_Shadow_Blob_Material_Name (+0x2700), white. On -> off: the blob is freed and the local faction's
  SFXEvent_Bombard_Cancelled (+0x2050) plays, 2D.
- **While on** (0x30c3b0): the blob follows the cursor, green when 0x528a70 accepts the point, red otherwise, with a full
  side of 2 x Bombardment_Blob_Size (+0x2720; the bombing run's is Bombing_Run_Blob_Size itself). The cursor is the
  bombing run's (0x2f5c80 returns 0x21 for both).
- **World click 0x2f6c30:** on a point 0x528a70 accepts it sends event 54 PlanetaryBombard (0x52afc0 / 0x5247a0, then
  0x3b01f0), plays the ship type's SFXEvent_Bombard_Incoming (+0x1390) through 0x5295f0 (its only caller, so an AI or Lua
  bombardment plays no Incoming line), frees the blob and clears +0x2ae6.
- **Execute 0x52aff0:** dequantizes the point, |z| < 0.0001 becomes 0; with the manager, 0x528a70 then 0x528140 (the start).

Port: `TacticalBattle::bombardment_shown` / `bombardment_recharge` / `bombardment_ship_type`, the PlanetaryBombard handler
in `handle_command`, `ui::HudBombardSwitch` (`TacticalHud::apply_bombard_switch`, `build_bombard_recharge`),
`game::bombard_switch` / `bombardment_style`, and `App::bombard_toggle` / `bombard_end` beside the bombing-run pick.

### Death Star switch: deathstar_switch (0x107) [H]
The human player's tactical super weapon button in space (#718). A TextButton with Can_Animate (5 fps, no loop).
- **Update 0x31acd0, every frame.** Space only (+0x211c == 2). Shown when the local faction's name equals the HUD string
  +0x2728 (copied from 0xb16b20, "Empire"), the object list has an object with the TSW behaviour (0x2c; the first one,
  any owner) and HUD +0x26a0 <= 0 [L: its meaning; not ported]. Shown: unhidden, +0x2041 set; ready = 0x42a6b0 (the
  TSW in state 4). Not pressed (+0x2040 clear): ready -> Icon_Alternate_Texture_Name 0, enabled; else 0x34c340 (the
  Icon_Texture_Name), disabled. Pressed: disabled, the icon left as it was. Its shell bone is raised (z 8) while shown
  [port: not done]. Not shown: hidden, the HUD's +0x2050 object hidden, the bone override off.
- **Click 0x2f4e90** (the handler, through 0x3470f0; also hotkey case 0x38 of 0x63f00 [port: not bound]): only when not
  pressed. It plays the switch's animation with 0x2f4f30 as its end callback (vf+0x2e8), sets +0x2040 (cleared only by
  the battle reset 0x2f8ff0, so once per battle), hides +0x2050, and with +0x2af0 set pokes object +0x2af4's behaviour
  0x46 (0x42fb70(.., 0x37)) [L; not ported].
- **0x2f4f30:** the first TSW object; when it is the local player's, 0x42b8d0(behaviour); a 0 result plays the GUI
  negative SFX (0x140b301c8).
- **0x42b8d0:** the planet gate 0x42a720 failing plays the negative SFX and returns 0 (so the caller plays it again).
  State 0 with a target (0x42a330) builds event 38 op 1; state 4 op 2; any other state returns 0. The event takes the
  weapon id (0x3b01e0) and is sent (0x3b01f0); then the type's TSW_SFXEvent_GUI_Bttton_Press (+0x2150) plays, 2D.
- **Execute 0x5d6cd0:** the weapon's owner must be the issuer and it must carry the behaviour; op 1 -> 0x42a140 (the
  planet gate, state 0, a target dummy: -> state 2 with the target), op 2 -> 0x42a200 (Fire). The TSW's first service
  0x42a7b0 does 0x42a140's work itself for a defender, and its switch has no case 0, so retail's state 0 waits for op 1.

Port: `TacticalBattle::tsw_planet_ok`, `SpecialWeaponSystem::first_tsw`, the TacticalSuperWeapon handler in
`handle_command` (op 1 is refused: the port's TSW is in state 0 only before its first service and after its release),
`ui::HudTswSwitch` (`TacticalHud::apply_tsw_switch`), `game::tsw_switch` and `App::tsw_press`, which acts at once instead
of after the switch's animation and sends op 2 only (state 0 takes the refusal path, for the reason above).

### Fogged objects (#2276, #2281) [H]

- **Squadron and hero icon (`st_grab_bar` + `st_health_bar`), `0x311ab0`:** always shown for an ally of the local player. Any
  other single object's is hidden when `FOW_Object_Hidden` `0x35f470` hides it. A TEAM's is hidden when every member is
  fogged or stealthed (`0x39b140`), so one seen member keeps it.
- **Status record of the selected or hovered object, `0x31de70`:** every part is hidden while `0x35f470` hides the object.
- **Card `0x2e2910` and hard-point reticles `0x3ed90` / `0x3f330`:** none while `0x35f470` hides the object.
- **The model (`0x53ddc0`):** the object's own render object is hidden (`0x264c80`, bit 0). A type with
  `Last_State_Visible_Under_FOW` or `Initial_State_Visible_Under_FOW` leaves a grey copy in the scene (`0x4eb020`,
  "FoggedModelManager"). The copy is not pickable (`0x264670(copy, 0)` clears bit 7, which the scene pick `0x12c9c0` needs).
- **Cursor and right click (`0x2ad280`):** an attack (5) needs a target whose own render object is not hidden
  (`0x264cb0`), that is not stealthed, and whose type is attackable (+0x41). Otherwise the click is a ground move (4). So a
  station in the fog is drawn, is not hovered, and a right click on it is a move.

**Map markers (#2281).** A campaign station stands on its `Is_Marker` object (`Orbital Special Structure Position`,
`Space Station Position`), whose type names a station model for the editor. The port does not draw it and its picks refuse it.
Retail attacks a Golan-I on such a spot (live, 2026-12-27). How retail hides the marker is not traced [M].

### Selection cards (`s_select_NN`, #2282) [H]

`0x31b590` fills the cards, `0x30e660` places the ability buttons. The port is `selection_cards` (engine/ui/src/selection_cards.cpp).

- **One card per selected unit.** A member of a TEAM container whose type has Is_Homogeneous (+0x28, default Yes) has none; the
  container has one: its type's Icon_Name, its members' mean health (`0x405230`) and no shield bar. Its type (`0x3973b0`) is the
  company's Create_Team_Type, else the company (set at `0x2a5a60`); in Thrawn's Revenge every such type has an icon.
- **Blocks.** Units with the same first Unit_Abilities_Data entry (`0x374b50(type, 0)`) stand together. The block without a usable
  first ability comes first, then the blocks by ability number. A column has two cards, and a block starts a new column.
- **Stacks.** While the blocks need more than the 24 slots, the largest group of one type in the same ability state (`0x2de9f0`:
  ready, on, recharging, not usable) becomes one card with "x%d" and no bars.
- **Buttons.** A block's first ability is at `special_button` number first column + last column, which is over the block's middle. The
  second ability is at the next number, and both then move 14 canvas units to the left. `special_border` pieces frame each block.
- **Small icons** (`0x3108b0`). A card shows its unit's first ability at Icon_Offset and its second at Upper_Effect_Offset while that
  ability is on, recharging or on autofire. The icon and the recharge dial (Build_Dial_Offset, Build_Dial2_Offset) are at 0.75 of
  their size; the autofire box (Overlay_Offset, Overlay2_Offset) is at the component's Scale. A stack shows its first unit's.
- **Clicks** (`0x346b90`). The card carries the unit, its block and its count.
  - Shift held (`0x20e2d0`), `0x30d010`: the selection without the card's unit (and its team), or without its type for a stack.
  - Else `0x30da30`. A stack: every selected unit of the type. One unit, one block (HUD +0x203c counts them): this unit. One unit,
    several blocks: every selected unit of its block.
  - Each sends a Select event, so the rings, bars and cards follow the synced selection (#2279). There is no Ctrl case and no handler
    for a double click: the second click acts on the cards that the first one left.

In space the squadron's icon carries the group's digit as the grab bar's text (`st_grab_bar` Text_Offset). A single fighter has no bar:
`0x31de70` skips a unit whose parent is a team.

[port] A named ship does not stack with others of its type (#157). Ctrl on a card selects its first unit. The fleet-group panel
(`fleet_selection_cards`) keeps one entry per type and group, without the small icons.
A squadron's ability is on or on autofire when any member's is, and its dial shows the readiest member. Retail wants every member
on, reads the first member's dial and the team's own autofire. An ability that is on keeps its icon while it cannot be used.

### Selecting in a pause (#2284) [H]

Select, SelectAll and ControlGroup are scheduled events. In single player the main loop `0x5d990` runs `0x3b08c0` on every pass, which
gives the waiting events the current frame's number, and `0x2c0c70`, which executes them. Only then `0x27c5f0` asks whether a frame is
due, and a battle's pause (`0x140b153d0`, byte 0xb0b0 of the frame timer `0x140b0a320`) stops there. So a selection, a recalled group and
a group assigned in the pause show at once.

Port: the simulation runs commands on its ticks, so `game::predicted_selection` gives the shown selection until the tick has run.

## Hero bars of a battle (`good_hero_frame` 0x27d, `evil_hero_frame` 0x294, #2282) [H]

`0x318720` walks every object of the mode each frame and collects the heroes, `0x31af30` puts them into the slots.

- **Who.** A type with Is_Named_Hero (+0x13) or Show_Hero_Head (+0x17). One of:
  - a unit whose container (+0x2b0) has no TRANSPORT slot (+0x337). A hero's container is its team, so a hero on board a company's
    transport ship qualifies too: Lando in the Lady Luck, whose own type has Is_Named_Hero No (seen in Thrawn's Revenge);
  - a transport with the flag itself; the cargo of one with Display_Contained_Hero_Grab_Bars (+0x96);
  - a garrisoned hero (+0xf8), shown with the object that holds it.
  There is no test of fog or stealth. An enemy hero has its portrait from the start of the battle.
- **Which bar.** Allied to the local player (`0x39a2c0`, the player's own too): slots 0x27e..0x288. Everybody else: 0x295..0x29f.
  11 slots each, in the order of the walk, with no sort.
- **Health.** The container's (`0x396df0`) when there is one [M: the argument is not in the decompile], the unit's otherwise. A team's
  is the mean of its members (`0x405230`).
- **Frame.** Alternate mesh `min(count, 6) - 1`: `_ALT0`..`_ALT5` are six widths.
- **Glow.** One instance of the particle system `p_hero_empire_fx.alo` per slot, for both bars (`0x2fa890`). It shows on a hero with an
  enabled `<Abilities>` entry of Activation_Style 2 (Combat_Automatic) in a battle, 4 (Space_Automatic) in space or 5 (Ground_Automatic)
  on land. On the galactic map it never shows. The file has one emitter: a ring every 0.75 s, 2 s of life, 45 to 75 units, additive.

[port] A hero aboard a ship that has a portrait itself gets none (Han Solo in the Millennium Falcon). By the walk above retail shows both
[M], but no picture of it exists yet. Heroes that ride inside a flagship (Attach_To_Flagship_During_Space_Battle) have none either.

## 2. Port today and changes, ranked (smallest and most certain first)

1. **garrison_respawn_counter** [H rule]. sim: TacticalBattle `std::optional<std::pair<float,bool>> garrison_respawn(player)`
   returning fill = (frame - (timer - frames_trunc(delay*30))) / frames_trunc(delay*30) while SkGarrison.timer >= 0 (recompute the
   delay as sk_garrison_tick does, no save change). ui: TacticalHudFrame field `float garrison_respawn = -1` (< 0 hidden); in
   tactical_hud.cpp draw component garrison_respawn_counter at pixel (30, 60) [M] with build_fill = fill*100 (as the queue,
   tactical_hud.cpp:1038); app_hud.cpp sets it for local_player(). Test (test_hud_draw.cpp): -1 -> no quad; 0.25 -> the icon +
   build overlay at 25 %.
2. **Overhead status icons in WorldHud** (bribed_icon, remote_bomb_icon, st_garrison_icon, garrison_slot_icon) [H rules].
   Done in #475 (see "Port (#475)" above); the plan as written:
   HudUnit gains `bool bribed, bomb, garrison_flag; uint8_t garrison_slots, garrison_used`; WorldHud::bind finds the four
   components; draw for selected/hovered units with the placements above (bribed/flag right of the health bar, bomb right of
   that, slot row below). Data: flags_3a2 bit 2 exists (tactical_battle.hpp:1930) but is not set for skirmish start-force units
   (SkGarrison ids) - set it there; garrison slots from Num_Garrison_Slots / Garrison_Value of the garrison contents; bribed needs
   a per-unit flag set where AbilityEventKind::BribeApplied fires; bomb needs the attach target of the Remote_Bomb projectile
   (not tracked today). Test: HudUnit{selected, bribed} -> a quad with i_sa_tactical_bribe.tga right of the bar; slots 3/1 ->
   one radio_on then two radio_off.
3. **st_ability_icon** [H texture rule]: done in #476 (see "Port (#476)" above). The plan was HudUnit
   `std::string ability_icon[2]` filled from the provider's HudAbility (icon, active) for allied units, drawn above the bar.
4. **tactical_sell** [H]: done in #477 (see "Port (#477)" above). The plan was input hover/click on an own object with the
   sell behaviour -> HUD button text above -> tactical_sell command.
5. cs ability palette: done in #296 (see "Ability palette"). skirmish_upgrade (#478) and lt_weather_icon (#769) are
   done too, and so are the tactical bribe_display and surface_mod_icon (#296, see their entries).

## 3. Open (needs-info)
- lt_weather_icon thresholds (DAT_140b16bbc / bc0, runtime) and the texture name derivation.
- skirmish_upgrade's kind-3 interdictor slot meaning.
- Pixel placement of 0x352650 positions (centre vs corner) for the respawn counter [M].
