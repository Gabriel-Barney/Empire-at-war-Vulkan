# Simple hard-point tooltip (#1249)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [port] a port choice. Read by lane-b, 2026-12-06 run (notes: the lane-b shared notes, lane-b-1249-re.md).

## When it shows

- It shows for the hard point whose icon is under the cursor, in tactical land and space, whoever owns the ship. The world
  mouse-over 0x2ee40 skips it on the galactic map (mode vf +0xf8).
- **An object alone has no tooltip.** 0x2ee40 finds the hard-point icon under the cursor with 0x3fe80. It hands 0x3b1580 the
  hard point only when that is `Is_Targetable` (+0x4c) and not destroyed, and 0x3b1580 clears the tooltip without one [H].
  0x3b1580 has no other caller. Retail shows none on a ship without hard points (live, 2026-12-26), only the encyclopedia.
- There is no hover delay and no option.
- It is skipped when the GUI is under the cursor, or when the object is fogged or stealthed for the local player [H/M].
- **It does not replace the encyclopedia pop-up.** The same branch calls 0x3b1580 (this tooltip), 0x2e2910 (the encyclopedia, which keeps its own delay) and 0x3ed90 (the hard-point icons).

## Lines

1. The hard point's `Tooltip_Text` + ` - NN%` in the normal font.
2. Garrison contents in the small font (`Tool_Tip_Small_Font_*`), for an object with a garrison: one line per type,
   `TEXT_CONTAINS` + name, with ` x %d` only when the count is above 1.
3. A bar row below the text. The ` %.1f%%` string is formatted but never used.
   - The bar is 0.1 of the screen width wide and 0.4 × the small line height tall.
   - Green (24, 168, 42) fills the health fraction; dark red (112, 0, 0) fills the rest.

0x39d8f0 also has the lines of an object without a hard point (`TypeName - NN%`, ` - TEXT_FLAGSHIP`, transport contents). With
the check in 0x3b1580 they are never reached.

## Panel

- Padding is 0.0035 per side.
- The background is (15, 25, 45, 240), the outline (51, 113, 190, 200) at 0.0014 thick, and the text (51, 113, 190, 255).
- It sits at the cursor plus 32 px down, clamped to 0.98 of the screen, with no wrapping.

## Fonts and lifetime

- 0x3b1a60 makes both fonts with the size scaled by the screen height, −(int(H·96/600)·size/72), and bold and italic off. FoC uses Arial 7 and Arial 5.
- The tooltip is rebuilt when the hovered object or hard point changes, or when its dirty bit (obj +0x3a0: health or contents changed) is set.
- It is re-positioned every frame (0x3b1b50).

## Port

- `ui/object_tooltip.hpp`: `hardpoint_tooltip_text` makes the line, `layout_object_tooltip` lays out the panel in pixels and
  `draw_object_tooltip` draws it.
- `HudConstants` reads `Tool_Tip_Small_Font_Name` / `_Size` into `DefaultFonts::tooltip_small_*`, used as `FontUse::TooltipSmall`.
- The game feeds `TacticalHudFrame::object_tooltip` from the hovered reticle (`App::hardpoint_tooltip`).
- [port] Not ported yet: the garrison lines.
