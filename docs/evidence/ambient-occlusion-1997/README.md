# Ambient occlusion: GTAO against the spiral (#1997)

Each strip shows ambient occlusion off, the 12-tap spiral it replaces, and GTAO, from left to right. 1920x1080, default strength (0.6)
and radius (24), Radeon RX 9070 XT. The numbers are in `docs/research/ambient-occlusion-recommendation-2026-12-04.md`.

| File | Shows |
| --- | --- |
| `endor-low-aa-off.jpg`, `-smaa`, `-taa`, `-msaa4` | The middle of the screen at full size, in each anti-aliasing mode: the ground under and between the tanks |
| `corellia-near-taa-occlusion.jpg` | The whole screen. The second and third pictures are the occlusion alone (the frame divided by the one with it off) |
| `dagobah-low-msaa4.jpg` | The whole screen, thin foliage: no visible change |
