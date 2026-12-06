// #655: the speech line lengths the hero clash conversation waits on (sim::load_tactical_systems' speech_frames), from the
// game's speech samples when alamo_headless links engine/audio; empty otherwise (every line holds 0 frames). alamo_game
// passes the same function (game_session.cpp), so both hosts run the same battles.
#pragma once
#include <cstdint>
#include <functional>
#include <string_view>

#include "alamo/core/file_provider.hpp"
#ifdef ALAMO_HEADLESS_HAVE_SPEECH
#include "alamo/audio/decode.hpp"
#endif

namespace alamo::headless {

inline std::function<int32_t(std::string_view)> clash_speech_frames(const FileProvider& files) {
#ifdef ALAMO_HEADLESS_HAVE_SPEECH
    return audio::speech_frames_fn(files);
#else
    (void)files;
    return {};
#endif
}

}  // namespace alamo::headless
