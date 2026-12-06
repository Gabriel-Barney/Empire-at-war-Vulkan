# CommandBarComponent Offset_Render (#734)

Recorded against the FoC x64 export (`corruption__StarWarsG.exe`) by the 2026-12-06 #734 RE pass (agent-734 comment on
#734). Confidence: [H] read in the decompile, [M] inferred.

FoC sets `Offset_Render` True on 107 components and False on 3:

- True: the galactic fleet pads `q1_0001..q3_0406`, `text_hero`, `text_galactic_help`, `text_tactical_help`,
  `Text_adv_help` and `bm_text_steal`.
- False: the fleet header pads `q1_0000`, `q2_0000`, `q3_0000`.

## Readers [H]

- The tag is bit 0x04 of the component type's byte +0x3e3.
- 0x34e280 (the component's draw-position update) and 0x34f1b0 (the text / hit position update) add the instance's
  render offset (+0x278..+0x280, 3 floats) to the computed screen position only when that bit is set.

## The render offset [H]

It is set only through vtable slot +0x230 (0x354530: `if (v) +0x278 = *v`), which `ButtonComponentClass`
(0x140863b60) and `TextButtonComponentClass` (0x140864180) hold. Callers that pass a vector:

- 0x3095c0, the galactic fleet-pad fill: (0, 0) first; x = 22 when the pad is at least 52 px wide and y = -22 when it
  is at least 52 px tall, with a unit-record condition (+0x1b0 / +0x33) that is [M].
- 0x2e4260 and the sabotage text set-up (0x3c82f0, "TEXT_SABOTAGE_DESCRIPTION"): a multi-line text is cloned once per
  line (0x34b350), and clone k gets render offset (0, k x line height).

So with Offset_Render False every line of such a text draws at the same place, and a fleet pad keeps its place.

## Port

- `CommandBarComponent::offset_render` (engine/ui hud_components) holds the flag.
- `HudButtons::draw` draws a text with line breaks on a component without `Max_Text_Width` as retail's line clones:
  line k is k line heights below the first with the flag, on the first without it.
- [port] The fleet-pad shift of 0x3095c0 is not drawn: the port's pads are laid out from the shell bones and the
  +0x33 condition is [M]. Left for a fleet-pad slice.
