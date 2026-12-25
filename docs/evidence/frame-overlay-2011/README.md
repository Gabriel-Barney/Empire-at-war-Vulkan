# The F11 overlay at its six places (#2011)

`battle-anchors-1080p.png`: one space skirmish at 1920x1080 (half size here) with `overlay_anchor` set to each value in `video_options.txt`,
in Ctrl+F11 order from the top left picture: `top_right`, `bottom_right`, `bottom_centre`, `bottom_left`, `top_left`, `top_centre`.

`galactic-top-right.png`: the default place on the galactic map, under the hero portraits.

Both are hidden scripted runs (`alamo_game --smoke skirmish|campaign --hidden --frame-overlay --video-options FILE`), so the FPS figures
in them are not play figures. 800x600 and 2560x1440 were also looked at: the panel keeps clear of the command bar, the
minimap and the objectives there too.
