# EVENT_CINEMATIC_ANIMATION and the Cinematic_Anim_* tags

Settles `Cinematic_Anim_Index` (type +0x1e40), `Cinematic_Anim_Blend_Seconds` (+0x1e3c), `Cinematic_Anim_Speed`
(+0x1e38) and `Pause_During_Cinematic_Anim` (+0x69) (#729). Source: the retail FoC decompile
(`corruption__StarWarsG.exe__07daeeaec9d1`). The full survey, with the vanilla type table, is in the lane notes of the
2026-12-05 run.

## Readers [H]

- CinematicAnimationEventClass (command event 26, `EVENT_CINEMATIC_ANIMATION`; scheduled and sim-synced; no payload):
  its handler 0x6899f0 takes the issuing player's selection list (0x2ad080) and calls 0x38de00 on each object that is
  not dead.
- 0x38de00 plays animation type 0x1b (27, Cinematic) with index `Cinematic_Anim_Index` and blend
  `Cinematic_Anim_Blend_Seconds`, as an exclusive clip. It sets obj +0x3a0 bit 0x08, so every other 0x3a92f0 request
  is ignored until the clip ends. It then sets the model's playback rate to `Cinematic_Anim_Speed` (0x265550).
- 0x3a6b80 clears the bit when the current frame + 2.5 reaches the clip's frame count. While the bit is set, a type
  with `Pause_During_Cinematic_Anim` skips the first service block: all behaviour services, the transform history and
  move notification, and the delayed-animation queue.

## No single-player or skirmish sender [H]

- Events are built by id only through the factory lookup 0x512b50. Its callers are the replay loader 0x2c1270 and the
  multiplayer receiver 0x2c2910.
- Nothing in FoC constructs event 26 otherwise: no Lua, story, TED, camera, mode-transition or battle-start path.
- The story scripts animate their cinematic props with Lua `Play_Animation("Cinematic", loop, index)` (0x57e6c0). That
  call passes its own index, reads none of these tags and sets no exclusive bit.

So the four tags take effect only for an event-26 command that arrives in a replay or from a network peer, and FoC
writes none itself. Ledger: **out of scope (multiplayer)**. The port names id 26 (`engine/commands/src/event_types.cpp`)
and does not execute it.

About 40 vanilla types set the tags, nearly all in CIN_*.XML, MOV_CINEMATICS.XML and PROPS_STORY.XML (index 0–4,
speed and blend 1.0). Rebel_Trooper and Rebel_Pilot (GROUNDINFANTRY.XML) are the only ordinary units.
