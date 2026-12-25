# Backdrop dither on the Thrawn's Revenge galactic map (#2005)

`tr-galactic-crop-x10-contrast.png`: the same crop of the same frame with contrast raised ten times, main `7c63231c` on the left and
the dithered backdrop `a5b6391e` on the right. Both come from a deterministic capture (two runs of one binary give the same file):

```text
alamo_game --galactic-headless-check --frames-per-tick 2 --campaign Custom_Large_Era_1_EmpireoftheHand --ticks 2 --seed 1
           --png FILE MODPATH=<workshop 1125571106>
```

Over the whole frame, pixels on a clean one-level contour edge fell from 48,632 to 21,479 and the mean level went from 45.314 to
45.291. More than 99 % of the changed samples moved by one level, none by more than three (four additive layers, each dithered). The steps
that remain are in the 5:6:5 source textures, as in retail.
