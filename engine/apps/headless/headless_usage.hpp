#pragma once

namespace alamo_headless {
inline constexpr char kUsage[] =
    "usage: alamo_headless (--data DIR | --game DIR [MODPATH=..] [FALLBACKPATH=..] | --synthetic N | --selfcheck)\n"
    "                      [--campaign NAME | --list | --all] [--frames N] [--workers N] [--ais K] [--latency F]\n"
    "       alamo_headless --replay STREAM [--workers N] [--frames N] [--crc-out FILE] [--golden FILE] [--check-workers]\n"
    "       alamo_headless --record-stream FILE [--seed S] [--frames N] [--synthetic P] [--ais K] [--latency F]\n"
    "       alamo_headless --compare EXPECTED.crc ACTUAL.crc\n"
    "       alamo_headless --crc-convert IN.crc OUT.crc [--crc-checkpoint N] [--crc-keep T,T,...]\n"
    "       (any run with --crc-out FILE also takes --crc-checkpoint N [--crc-keep T,T,...]: write the checkpoint log)\n"
    "       (session runs without --crc-out, --golden or --check-workers also take --crc-ring N: keep the newest N records)\n"
    "       (--skirmish-ai and --galactic-ai runs also take --audit-out FILE: the alamo.run_coverage document)\n"
    "       (any run also takes --log CHANNEL=LEVEL,... and --log-flush: the engine log, docs/DEVELOPMENT.md \"Game logs\")\n"
    "       alamo_headless --sweep space|land|story|galactic|perception|synthetic [--game DIR] [--map NAME] [--sweep-out FILE] [...] (sweep_run.hpp)\n"
    "       alamo_headless --map NAME [--game DIR] [--ticks N] [--workers W] [--seed S] [--no-ai] [--realtime]\n"
    "                      [--record-orders FILE | --replay FILE] [--crc-out FILE] [--golden FILE] [--check-workers]\n"
    "       alamo_headless --economy | --story (--game DIR | --data DIR) [--campaign NAME] [--ticks N] [--workers W]\n"
    "                      [--seed S] [--check-workers] [--story-out FILE] [--story-golden FILE] [--crc-out FILE]\n"
    "                      [--scoring] (run the GameScoring script at the session start, as the game does)\n"
    "                      [--outcome-crc] (--skirmish-ai: checkpoint every 64 ticks and capture the final CRC)\n"
    "                      [--no-object-scripts] (--skirmish-ai: game-object Lua scripts and the GameScoring\n"
    "                      script run by default, as the game does; this turns both off. legacy docs/re/OBJECT_SCRIPTS.md)\n"
    "       alamo_headless --economy --battles auto|fight|fight-all [--aggressor FRAMES] [--battle-retreat R]\n"
    "                      [--battle-max-frames N] (+ the --economy options)\n"
    "       alamo_headless --save-session synthetic|hotm|galactic|skirmish [--campaign NAME] --save-at T FILE [--ticks K]\n"
    "         [--battles auto|fight|fight-all[+anim]] [--story] [--map M] [--save-when any|battle|galactic|pending|scheduled]\n"
    "                      [--crc-out F] [--record-orders F] [--seed S] [--workers W]\n"
    "       alamo_headless --load FILE [--ticks K] [--crc-out F] [--replay STREAM] [--record-orders F] [--workers W]\n"
#if defined(ALAMO_DEV_TOOLS) && defined(ALAMO_HEADLESS_HAVE_SIM)
    "       alamo_headless --load SAVE --replay STREAM --visual-log FILE [--ticks K]\n"
    "       alamo_headless --load SAVE [--replay STREAM] --workers N --against-workers M --divergence PREFIX [--ticks K]\n"
    "       alamo_headless --save-session KIND --save-at T FILE --divergence PREFIX --ticks K\n"
#endif
#if defined(ALAMO_DEV_TOOLS) && defined(ALAMO_HEADLESS_HAVE_SIM)
    "       (any run except --sweep also takes --lua-debug PORT or --lua-debug-wait PORT: docs/DEVELOPMENT.md)\n"
#endif
    "       alamo_headless --save-session KIND (--save-check | --save-check-fast) --save-at T FILE --ticks K\n"
    "       alamo_headless --bench SCENARIO.abench [--runs R] [--warmup W] [--workers N] [--ticks K] [--bench-json FILE|-]\n"
    "                      [--bench-baseline OLD.json] [--crc-out F] [--golden F] [--bench-allow-changed]\n"
    "       alamo_headless --bench-make SCENARIO.abench --save-session KIND [--campaign C] [--map M] [--battles B] [--story]\n"
    "                      [--seed S] --bench-save-at T [--save-when W] --ticks K [--workers N] [--bench-every N] [--bench-desc TEXT]\n"
    "       alamo_headless --bench-regen SCENARIO.abench\n";
}  // namespace alamo_headless
