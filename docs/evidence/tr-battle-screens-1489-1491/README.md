# Thrawn's Revenge battle load screen and battle summary (#1489, #1491)

- `before-retail-vs-port-battle-entry.jpg`, `before-retail-vs-port-eiattu-results.jpg`: frames from the TR parity
  recordings (`Retail.mp4` on the left, `Port.mp4` on the right, 3840 x 2160). Before the fix, the port drew a thin
  border round the load screen and no frame round the planet preview. It showed the summary in a window over the
  galactic HUD, with "Exit" and a white square.
- `port-after-game_skirmish_load.jpg`, `port-after-game_skirmish_battle_end.jpg`: the port after the fix, from
  `alamo_game --smoke skirmish --hidden --audio null --width 1920 --height 1080 --battle-max-frames 900 STEAMMOD=1125571106`.
  Both screens are full screen, with no outer border. The map preview has its frame. The cursor draws as the arrow.
  This is a skirmish, so the summary's button is "Exit", as retail's skirmish shows
  (`../ui-retail-2026-12-03/retail-425-skirmish-results-battle-time.jpg`). A galactic game's battle shows
  "Return to Galactic Map".
