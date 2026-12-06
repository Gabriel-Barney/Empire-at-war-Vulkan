# Stored GameObjectType rows: retail readers (#726)

An RE pass over the 17 ledger rows the port parsed but did not read, recorded against the FoC x64 export
(`corruption__StarWarsG.exe`). Offsets are into the GameObjectType record unless noted. Confidence: [H] read
directly in the decompile, [M] inferred from callers or data, [L] a guess.

| Row | Retail reader | Tier | Port target |
|---|---|---|---|
| Show_Name (+0x23) | only 0x3989a0 -> 0x3a4510 `"%S(%d)"` label, gated by DAT_140a10960+0x48, which only its constructor writes (0) | [M]->[H] | RETAIL_UNUSED |
| Describe_Wildlife (+0x1bc8) | 0x8f6c0 load screen, 0xd3eb0 planet info -> IDC_STATIC_WILDLIFE (no such control in the shipped GUIDIALOGS.RC) | [H] | planet info / load screen |
| Hides_When_Built_On (+0x97), Visible_To_Enemies_When_Empty (+0x98) | 0x42e610 build-pad "visible to player" | [H] | tactical pads (sim) |
| User_Bound_Min/Max (+0x300/+0x30c) | 0x3a4820, 0x3be4b0: a non-zero min replaces the model bbox | [H] | renderer cull bounds |
| Secondary_Objective (+0x19b0), Friendly_Spawn_Text (+0x19d0) | SET_SANDBOX_OBJECTIVES 0x32bd10 adds objective lines | [H] (Friendly_Spawn_Text list pick [L]) | story objectives (sim) |
| Radar_Range_Icon_Name (+0x1728) | 0x3782a0 load, 0x35b4d0 extra range quad (Base_Shield_Radius / Reinforcement_Enabling_Radius) | [H], conditions [M] | tactical radar |
| Use_Special_Submit_Rules (+0xd5) | 0x53a400 / 0x53a900 / 0x53acf0 movement submit, space transports -> 0x539470 | [H] read, [M] meaning | movement (sim); more RE first |
| Lightning_Effect_Name | Force_Lightning +0x190 / Hack +0x180 / Repair +0x180; 0x6fdc40 / 0x7013d0 / 0x70c580 spawn a bolt per victim | [H] | ability beams |
| Not_Really_Selectable (+0xe7) | 0x29c040 select check, 0x2ad280 no cursor action | [H] | selection |
| Beacon_Lifetime_In_Secs, Beacon_Radar_Map_Event_Name | 0x436540 place beacon, 0x647460 / 0x6474f0 beacon lifetime | [H] | multiplayer beacon (siblings already out of scope) |
| Galactic_Fleet_Override_Icon_Index (+0x1930) | 0x3d18f0 planet pop-up emblem | [H] (direct contents only [M]) | galactic planet pop-up |
| Hero_Ability (+0x1860) | 0x2ec250 localised line after the pop-up description | [H] | encyclopedia pop-up |
| Radar_Clip_To_Visible_Region (+0xde) | 0x35b4d0 clamps the blip into the radar rect shrunk by 400 (off-map Death Star) | [H] | tactical radar |

`Show_Name` is recorded in `docs/re/unused_fields.md`, and the port treats it as retail-unused. The two Beacon rows are
set only on `R_Multiplayer_Beacon` (MISCOBJECTS.XML), the type `Faction.Multiplayer_Beacon_Type` names, so they
are out of scope as multiplayer, like `SFXEvent_Beacon_Placed`.

Side finding: 0x3d18f0 picks the planet emblem by comparing against GameConstants `Good_Side_Name`,
`Evil_Side_Name` and `Corrupt_Side_Name`, and it can return 5. The port hard-codes the three faction names
(`engine/apps/game/src/app_hud.cpp`).

The slice plan for the rest is on #726.

## Camera_Aligned (#733)

`Camera_Aligned` (+0x2f) is set by every galactic planet type (PLANETS.XML, 64 types): models with Glow / atmosphere
billboard bones.

- Registration [H]: model create 0x3989a0 tests type +0x2f; if set, 0x29bfa0 adds the object to the
  GameObjectManager list at +0x130.
- Per frame [H]: 0x2be640 walks that list and calls the ordinary transform update 0x3ac530(obj, 0) on each entry.
  0x3ac530 builds the matrix from roll / pitch / yaw, sets the render model's transform, scale and children. It reads
  no camera.
- No other reader of +0x2f is in the decompile [H].
- Meaning [M]: an object's transform is otherwise refreshed only when it moves; the flag refreshes it every frame, so
  its billboard bones are rebuilt against the current camera.

Port [port]: `static_mesh_world` (engine/render/src/renderer.cpp) evaluates the bone billboard modes on every draw of
every object against that frame's camera, which is the per-frame refresh the flag asks for. The flag has no reader
of its own; the ledger row is consumed by that function (decision on #733, MCX2 run).
