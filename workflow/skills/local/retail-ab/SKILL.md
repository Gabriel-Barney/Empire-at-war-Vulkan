---
name: retail-ab
description: Compare retail Forces of Corruption and the port in separate runs of the same mod. Use for visual parity checks, footage and screenshots.
---

# Retail A/B

Follow the separate capture runs decision in `docs/DECISIONS.md`. Use one game at a time.
Run these commands from the checkout on a Windows desktop with Steam and the installed mod.

1. Record the mod version, monitor, resolution, options, scenario, faction, difficulty and input sequence.
   Pick a reproducible event or game date for the comparison. Use `-List` to find the monitor.
2. Run `powershell -NoProfile -ExecutionPolicy Bypass -File tools\retail_tr.ps1 -Monitor 1`.
   If retail is already open, use `-Attach` to place it. Bring the game to the foreground and reach the recorded state.
3. Capture just retail with `powershell -NoProfile -ExecutionPolicy Bypass -File tools\retail_tr.ps1 -Snap -SnapLabel menu`.
   Give each scenario a descriptive label. For motion add `-SnapEvery 1 -SnapCount 10`. Check the frames under
   `build\ab\shots` and their timestamps in `snaps.jsonl`. Keep the visible window unobstructed.
4. End the retail run before starting the port. Use `-Stop` only for a session you launched and can close.
   Check `-Status`. Leave a user's existing session intact and coordinate its end before continuing.
5. Repeat steps 2–4 with `tools\port_tr.ps1` on the same monitor. Always keep the port console hidden.
   This launcher logs to `build\ab\port-<timestamp>.log`. The default mod is Thrawn's Revenge.
   For another mod pass the same `-ModId` on both launches. The port uses a copy of video settings under `build\ab`.
6. Compare the separate captures at matching events. Report the first visible difference, the two filenames,
   any timing or settings differences, and which checks remain inconclusive. Keep local evidence under `build/`.
