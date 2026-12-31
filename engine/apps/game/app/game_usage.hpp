#pragma once

namespace alamo_game_app {

// [port-text-begin: command-line usage printed before the game loads text resources]
inline const char* usage_text() {
    return
        "usage: alamo_game [--game DIR] [--width W] [--height H] [--hidden] [--audio device|null|off] [--seed S]\n"
        "                  [--log ai=debug,vk=warn] [--log-flush] [--developer [--console-command LINE]...]\n"
        "                  [--workers N] [--priority above|normal] [--frames N] [--battle-max-frames N] [--cache-dir DIR] [--vsync|--mailbox|--immediate]\n"
        "                  [--frame-cap N|display] [--video-options FILE] [--saves-dir DIR] [--bench-scenes DIR]\n"
        "                  [--movie NAME]... [--no-intro] [--attract] [--smoke skirmish|land|campaign|saveload --png-dir DIR] [--no-smoke-replay] [MODPATH=..]\n"
        "                  [--frame-overlay] [--profile] [--profile-out FILE] [--profile-trace FILE] [--profile-budget MS] [FALLBACKPATH=..]\n"
        "                  [--sim-thread dedicated|inline] [--present-latency-out FILE] [--inject-device-lost FRAME] [--hang-gpu FRAME]\n"
#ifdef ALAMO_DEV_TOOLS
        "       alamo_game --developer [--env NAME|INDEX] [--ab-control-port PORT | --ab-script FILE] --png-dir DIR\n"
        "       alamo_game --developer --load SAVE --replay STREAM --visual-log LOG [--console-command \"tick N\"]\n"
        "       alamo_game --lua-debug PORT | --lua-debug-wait PORT [...]   debug Lua scripts from VS Code (0 = any free port)\n"
#endif
        "       alamo_game --benchmark realtime|fixed --bench-save FILE [--bench-preset NAME] [--bench-ticks N]\n"
        "                  [--bench-frames-per-tick K] [--bench-settle N] [--bench-max-unsettled N] [--bench-report FILE]\n"
        "                  [--bench-crc-out FILE] [--bench-png-dir DIR --bench-png-every N] [--bench-no-verify]\n"
        "                  presets: bm-low, bm-medium, bm-high (default), bm-ultra, bm-smoke\n"
        "       alamo_game --bench-scenario S.abench [--bench-* flags]     a BM1/BM2 scenario (host game); flags win over the file\n"
        "       alamo_game --bench-make S.abench --bench-save FILE [...]   run from the save, then write the scenario S\n"
        "       alamo_game --export-save SAVE.alsv --out FILE.json [--game DIR] [MODPATH=..]   (a save as JSON, no window)\n"
        "       game data: --game DIR or ALAMO_FOC_DATA (the corruption folder)\n";
}

// [port-text-end]

}  // namespace alamo_game_app
