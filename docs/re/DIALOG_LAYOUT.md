# Dialog layout

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export and the disassembly (#2254, 2026-12-31). This answers how large
the original draws the controls of a dialog and where their text stands. Tiers: **[H]** read directly, **[M]** inferred with
good support. Addresses are image offsets from 0x140000000.

One set of builders draws every dialog of the game and of a mod. A control starts at its `GUIDialogs.rc` rectangle in units
of 1/1024 of the screen's width and 1/768 of its height, and the builder then changes the size to fit the control's textures
and font. The top left corner stays. A texture of w x h texels covers w/1024 by h/768 of the screen, so it is stretched
sideways on a wide screen.

The port is `GuiManager::fit_to_skin`, `list_layout`, `image_rect`, `frame16` and `place` (engine/ui/src/gui_pieces.cpp,
gui_dialog.cpp). `alamo_ui_dialog_layout_tests` tests each rule, except the dialog position (`alamo_ui_gui_tests`) and the font height
(`alamo_ui_hud_tests`). The font height holds for all HUD text, not only for dialogs.

## Rules [H]

| What | Rule | Address |
| --- | --- | --- |
| Dialog position | `(1 - size) * 0.5` in both directions, not rounded, for a dialog without another placement | 0x1c1570 |
| Dialog frame | drawn outside the dialog by the width of `Frame_Left` and `Frame_Right` and the height of `Frame_Top` and `Frame_Bottom`; the background ends at the dialog | 0x1e07a0 |
| Font height | `int(int(screen height * 96 / 600) * points / 72)`. 8 points are 25 pixels at 1440, not 26 | 0x2706c0 |
| Line height | the font's line height, plus `int(screen height / 600 + 0.5)` pixels when the font entry has an emboss or an outline | 0x25b880 |
| Repeated `<Fonts>` entry of one control (`<IDC_...>`) | the first counts (a map insert that does not overwrite) | 0x1c4ed0, 0x1bf300 |
| Repeated `<Fonts>` entry in `<Default>` or `<IDD_...>` | the last counts for a gadget key (including across two blocks of one `<IDD_...>`); the first `<Global_Default>` counts and fills only unset gadget slots (only the first `<Default>` block is read) | 0x1c4ed0, 0x1beec0, 0x1c4bc0 |
| Repeated texture set of one control | the first counts | 0x1c5d20, 0x1bf7e0 |
| List box, margin | twice `Small_Frame_Left`'s width and twice `Small_Frame_Top`'s height | 0x1cfca0 |
| List box, height | cut to whole rows plus both margins; a row is one line height | 0x1cfca0, 0x1cb500 |
| List box, width | less the width of `Scroll_Up_Button`, with or without a scroll bar | 0x1cfca0 |
| Scroll bar | its left edge covers the list's right border (`Small_Frame_Right`) | 0x1cfca0 |
| List row | text 3/1024 of the screen after the margin (constant 0x13ce0); the selection bar reaches half a margin further at each end | 0x1d02a0, 0x1cc8f0 |
| Combo box | the arrow has its texture's size and the field its height; the drop-down is a list as wide as the field, its scroll bar outside | 0x1e7b30, 0x1e8f60 |
| Push button | the height of `Button_Middle`, the end pieces at their own texture's size from the same top, the caption in the middle of the new height | 0x1eec40, 0x1f0270 |
| Push button, loose texture | width and height of the uploaded D3D9 level-0 surface (`GetLevelDesc`), after `D3DXCreateTextureFromFileInMemoryEx` with `D3DX_DEFAULT` rounds each dimension up to a power of two | 0x1eec40, 0x271cd0, 0x271c80, 0x18db50, 0x18d9f0 |
| Radio button | the size of `Radio_Off`; the caption starts 14/1024 of the screen after it (0x13ec0), centred on its height | 0x1f14a0, 0x1f2090 |
| Text | lines are 1.05 line heights apart, the first at the control's top | 0x1ee440 |
| Picture | drawn inside its four `Small_Frame_*` border pieces, whether the border is shown or not | 0x1e9c40 |

The picture's setter `0x1eb000` changes the texture and the colours, never the rectangle, so the small arrows of the tech
tree are inset too.

Confirmed loose push-button sizes: the base game's `IDC_MENU_PETRO_LOGO` (`i_button_petro.dds`, 118 x 118) is drawn at
128 x 128, and Awakening of the Rebellion (1397421866) `IDC_MENU_CREDITS` (`i_button_credits.tga` / `.dds`, 320 x 70) is
drawn at 512 x 128 in both retail and the port (measured at 2560 x 1440: 0 px shift, MAE 3.04).

## Where a picture shows its border [H]

The border shows when the last argument of `0x1eb000` is 1 and `0x1c3870` does not hide it afterwards:

- `IDC_IMAGE` of the skirmish, campaign and tutorial setup dialogs (`0xfacb0`);
- `IDC_IMAGE` of `IDD_STORY_DIALOG` (`0x105e00`, `0x105fd0`) and `IDD_STORY_SUMMARY_DIALOG` (`0x1099f0`);
- `IDC_MAP_ICON` of the load screens (`0x8f6c0`);
- `IDC_DATA_CHART_IMAGE` (`0x970b0`), `IDC_DEFENDER_ICON` and `IDC_INVADER_ICON`. The port gives these controls no picture and
  draws no border.

It is hidden for the weather, native and victory pictures, the overlays, the summary icons and the tech tree arrows.

## Where the port differs

- **Check boxes** are one size, `kCheckGlyph`: a port choice older than this document.
- **A radio button with a caption** can be clicked over its whole `.rc` width. The original's clickable area is the art.
- **A push-like radio button** without radio textures of its own is drawn as a push button and keeps its `.rc` size. One
  no wider than high beside a separate label shows only the leading square of a wide texture (#1541).
- **Repeated `<Default>` sets in `<Textures>`** still merge, the later key winning. The original's behaviour there was not traced and no known skin
  repeats them.
- **Borders without a picture.** The tutorial setup dialog and `IDD_STORY_SUMMARY_DIALOG` get no picture in the port, and so no
  border.
- **The Options column** has seven rows with the port's own Graphics row. They stand 34 units apart, not 36, so the last button stays
  on the screen.

## Not traced

Sliders are drawn as before. Retail's are higher in the base game's options.
