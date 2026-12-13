#pragma once

#include <string>

#include "alamo/ui/gui_menus.hpp"

namespace alamo::game {

// ui1 t02 [port] The other options kept between runs (the original keeps them in its registry profile with the video
// options): audio volumes and subtitles (IDD_AUDIO_OPTIONS_DIALOG), the gameplay dialog's values, the port's camera
// settings (FOVs, queue modifier; tactical_fov_set = the player moved the tactical FOV) and the key bindings (the
// HotkeyTable profile: KeySettingsCount + one entry per slot, written under "key." names). A key = value text file,
// %LOCALAPPDATA%/alamo/game_options.txt. Missing keys keep `p`'s values; load is false when the file cannot be read.
struct OptionsProfile {
    ui::AudioVolumes audio;
    ui::GameplaySettings gameplay;
    ui::CameraSettings camera;
    bool tactical_fov_set = false;
    ui::HotkeyProfile keys;  // empty: the bindings were never stored
    ui::SkirmishProfile skirmish;  // the local skirmish slot's faction and colour (keys skirmish_faction / _colour)
    // #452: retail's TutorialsPlayed (key tutorials_played, written once set): "" until New Campaign asked
    // TEXT_SUGGEST_TUTORIAL, then "-1".
    std::string tutorials_played;

    // Providers read the current profile, including changes made after a dialog closes.
    void bind(ui::MenuProviders& providers) const & {
        providers.audio = [this] { return audio; };
        providers.gameplay = [this] { return gameplay; };
        providers.camera_settings = [this] { return camera; };
        providers.skirmish_profile = [this] { return skirmish; };
        providers.tutorials_played = [this] { return tutorials_played; };
    }

    void store_keys(const ui::HotkeyTable& hotkeys) {
        keys.clear();
        hotkeys.save(keys);
    }

    void accept_camera(const ui::CameraSettings& next) {
        // Keep TacticalCameras.xml's FOV until the player changes the slider.
        if (next.tactical_fov_deg != camera.tactical_fov_deg) tactical_fov_set = true;
        camera = next;
    }

    bool accept_gameplay(const ui::GameplaySettings& next) {
        const bool difficulty_changed = next.difficulty != gameplay.difficulty;
        gameplay = next;
        return difficulty_changed;
    }
};

}  // namespace alamo::game
