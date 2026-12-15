#pragma once

#include "alamo/ui/gui_menus.hpp"

#include <algorithm>

namespace alamo::ui::option {

// The profile writes each group in declaration order. Controls also use the
// same member pointers when filling and accepting the dialog.
template <class Page, class Value>
struct Field {
    const char* key;
    const char* id;
    Value Page::*field;

    constexpr Value& operator()(Page& page) const { return page.*field; }
    constexpr const Value& operator()(const Page& page) const { return page.*field; }
};

// Profiles store percentages. Speed controls have five positions, scroll has 101.
inline constexpr int32_t kSpeedStep = 25;
inline constexpr int32_t slider_position(int32_t percent, int32_t step) {
    return (std::clamp(percent, 0, 100) + step / 2) / step;
}

struct GameplaySlider : Field<GameplaySettings, int32_t> {
    int32_t step;
};

inline constexpr GameplaySlider kGameplaySliders[] = {
    {{"game_speed", "IDC_GAME_SPEED_SLIDER", &GameplaySettings::game_speed}, kSpeedStep},
    {{"strategic_speed", "IDC_STRATEGIC_GAME_SPEED_SLIDER", &GameplaySettings::strategic_speed}, kSpeedStep},
    {{"scroll_speed", "IDC_SCROLL_SPEED_SLIDER", &GameplaySettings::scroll_speed}, 1},
};
// #467 / #473: the old ask_autoresolve and abilities_autofire keys had
// different meanings or defaults. Do not carry them forward.
inline constexpr Field<GameplaySettings, bool> kGameplayChecks[] = {
    {"auto_resolve", "IDC_AUTORESOLVE", &GameplaySettings::auto_resolve},
    {"delay_tooltips", "IDC_DELAY_TOOLTIPS", &GameplaySettings::delay_tooltips},
    {"absolute_scroll", "IDC_ABSOLUTE_SCROLLING", &GameplaySettings::absolute_scroll},
    {"alternate_mouse", "IDC_ALTERNATE_MOUSE_CONTROLS", &GameplaySettings::alternate_mouse},
    {"right_button_scroll", "IDC_RIGHT_BUTTON_SCROLL", &GameplaySettings::right_button_scroll},
    {"both_buttons_rotate", "IDC_BOTH_MOUSE_BUTTONS_ROTATE", &GameplaySettings::both_buttons_rotate},
    {"simplified_colors", "IDC_SIMPLIFIED_FACTION_COLORS", &GameplaySettings::simplified_colors},
    {"abilities_default_to_autofire", "IDC_ABILITIES_DEFAULT_TO_AUTOFIRE", &GameplaySettings::abilities_autofire},
};
inline constexpr Field<AudioVolumes, float> kVolumes[] = {
    {"volume_master", "IDC_SLIDER_MASTER_VOLUME", &AudioVolumes::master},
    {"volume_sfx", "IDC_SLIDER_SOUND_EFFECTS_VOLUME", &AudioVolumes::sfx},
    {"volume_speech", "IDC_SLIDER_DIALOG_VOLUME", &AudioVolumes::speech},
    {"volume_music", "IDC_SLIDER_MUSIC_VOLUME", &AudioVolumes::music},
};
inline constexpr Field<AudioVolumes, bool> kSubtitles{"subtitles", "IDC_USE_MOVIE_SUBTITLES", &AudioVolumes::subtitles};

struct Difficulty {
    const char* key;
    int32_t GameplaySettings::*field;
    const char* radios[3];
};
inline constexpr Difficulty kDifficulty{"difficulty", &GameplaySettings::difficulty,
                                        {"IDC_RADIO_EASY", "IDC_RADIO_MEDIUM", "IDC_RADIO_HARD"}};

// [port: Gabriel] each detail option the shipped dialog has as a 0..100 slider is a list of named levels (LevelChoice); the
// shipped slider and the Low / High captions at its ends are hidden, the port's list takes its place.
// The Graphics dialog packs the rows closer (Detail Level above, Anti-Aliasing below): each shipped row title follows its list.
struct AdvLevel {
    const char* key;
    const char* slider;
    const char* combo;
    const char* label;  // the shipped row title
    int32_t AdvancedVideoSettings::*field;
    std::span<const LevelChoice> choices;
};
inline constexpr AdvLevel kAdvLevels[] = {
    {"particle_detail", "IDC_PARTICLE_DETAIL_SLIDER", "IDC_PORT_PARTICLE_DETAIL", "IDC_PARTICLE_DETAIL", &AdvancedVideoSettings::particle, kLevels4},
    {"mesh_detail", "IDC_MESH_DETAIL_SLIDER", "IDC_PORT_MESH_DETAIL", "IDC_MESH_DETAIL", &AdvancedVideoSettings::mesh, kLevels4},
    {"texture_detail", "IDC_TEXTURE_MIP_DETAIL_SLIDER", "IDC_PORT_TEXTURE_DETAIL", "IDC_TEXTURE_MIP_LEVEL", &AdvancedVideoSettings::texture, kTextureChoices},
    {"water_detail", "IDC_WATER_DETAIL_SLIDER", "IDC_PORT_WATER_DETAIL", "IDC_WATER_DETAIL_LEVEL", &AdvancedVideoSettings::water, kLevels3},
    {"shader_detail", "IDC_SHADER_DETAIL_SLIDER", "IDC_PORT_SHADER_DETAIL", "IDC_SHADER_DETAIL_LEVEL", &AdvancedVideoSettings::shader, kLevels4},
    {"shadow_detail", "IDC_SHADOW_DETAIL_SLIDER", "IDC_PORT_SHADOW_DETAIL", "IDC_SHADOW_DETAIL", &AdvancedVideoSettings::shadow, kShadowChoices},
    {"environment_detail", "IDC_ENVIRONMENT_DETAIL_SLIDER", "IDC_PORT_ENVIRONMENT_DETAIL", "IDC_ENVIRONMENT_DETAIL_TEXT", &AdvancedVideoSettings::environment, kLevels4},
};
using AdvCheck = Field<AdvancedVideoSettings, bool>;
inline constexpr AdvCheck kAdvChecks[] = {
    {"soft_shadows", "IDC_SOFT_SHADOWS", &AdvancedVideoSettings::soft_shadows},
    {"heat_distortion", "IDC_HEAT_DISTORTIONS", &AdvancedVideoSettings::heat_distortion},
    {"bloom", "IDC_BLOOM", &AdvancedVideoSettings::bloom},
};
inline constexpr AdvCheck kAmbient{"ambient_occlusion", "IDC_PORT_AMBIENT_OCCLUSION", &AdvancedVideoSettings::ambient_occlusion};
inline constexpr Field<AdvancedVideoSettings, int32_t> kAnisotropy{"anisotropy", "IDC_PORT_ANISOTROPY", &AdvancedVideoSettings::anisotropy};
inline constexpr Field<AdvancedVideoSettings, int32_t> kRenderScale{"render_scale", "IDC_PORT_RENDER_SCALE", &AdvancedVideoSettings::render_scale};

struct Fov {
    const char* key;
    const char* id;
    const char* label;
    float CameraSettings::*field;
    float low, high;
};
inline constexpr Fov kFov[] = {
    {"galactic_fov", "IDC_PORT_GALACTIC_FOV_SLIDER", "IDC_PORT_GALACTIC_FOV_VALUE",
     &CameraSettings::galactic_fov_deg, kGalacticFovMinDeg, kGalacticFovMaxDeg},
    {"tactical_fov", "IDC_PORT_TACTICAL_FOV_SLIDER", "IDC_PORT_TACTICAL_FOV_VALUE",
     &CameraSettings::tactical_fov_deg, kTacticalFovMinDeg, kTacticalFovMaxDeg},
};
inline constexpr Field<CameraSettings, bool> kCameraChecks[] = {
    {"show_path_lines", "IDC_PORT_SHOW_PATH_LINES", &CameraSettings::show_path_lines},
    {"fleet_groups", "IDC_PORT_FLEET_GROUPS", &CameraSettings::fleet_groups},
};
inline constexpr Field<CameraSettings, bool> kChord{"chord_orbit", "IDC_PORT_CHORD_ORBIT", &CameraSettings::chord_orbit};
inline constexpr Field<CameraSettings, uint8_t> kQueue{"queue_mods", "IDC_PORT_QUEUE_MODIFIER", &CameraSettings::queue_mods};
inline constexpr Field<CameraSettings, TacticalCameraMode> kCameraMode{
    "tactical_camera_mode", "IDC_PORT_CAMERA_MODE", &CameraSettings::tactical_camera_mode};
// The host stores the numbered HotkeyTable entries under this prefix.
inline constexpr std::string_view kKeyPrefix = "key.";  // [port-text: profile key prefix, never displayed]

// The menu stores a selected mode index. The profile stores the actual mode.
struct Resolution {
    const char* id;
    const char* width;
    const char* height;
    const char* hz;
};
inline constexpr Resolution kResolution{"IDC_RESOLUTION_LIST", "width", "height", "refresh_hz"};

// Instantiate the same named rows for the UI snapshot and the host profile.
// The latter also has a display mode, but no menu selections or device labels.
template <class Page>
struct VideoFields {
    inline static constexpr Field<Page, bool> sync{"vsync", "IDC_PORT_VSYNC_MODE", &Page::vsync};
    inline static constexpr Field<Page, VsyncMode> syncMode{"vsync_mode", sync.id, &Page::vsync_mode};
    inline static constexpr Field<Page, WindowMode> window{"window_mode", "IDC_PORT_WINDOW_MODE", &Page::window_mode};
    inline static constexpr Field<Page, int32_t> scale{"ui_scale", "IDC_PORT_UI_SCALE", &Page::ui_scale};
    inline static constexpr Field<Page, bool> wide{"widescreen", "IDC_WIDESCREEN", &Page::widescreen};
    inline static constexpr Field<Page, int32_t> cap{"frame_cap", "IDC_PORT_FRAME_CAP", &Page::frame_cap};
    inline static constexpr Field<Page, int32_t> detail{"detail", "IDC_PORT_DETAIL_LEVEL", &Page::detail};
    inline static constexpr Field<Page, int32_t> gamma{"gamma", "IDC_GAMMA_SLIDER", &Page::gamma};
    inline static constexpr Field<Page, int32_t> aa{"aa_mode", "IDC_PORT_ANTI_ALIASING", &Page::anti_alias};
    inline static constexpr Field<Page, int32_t> upscaler{"upscaler", "IDC_PORT_UPSCALER", &Page::upscaler};
    inline static constexpr Field<Page, int32_t> quality{"upscale_quality", "IDC_PORT_UPSCALE_QUALITY", &Page::upscale_quality};
    inline static constexpr Field<Page, int32_t> integers[] = {cap, detail, gamma};
};

}  // namespace alamo::ui::option
