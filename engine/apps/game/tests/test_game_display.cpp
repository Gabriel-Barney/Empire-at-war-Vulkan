// alamo_game_display_tests: the video options host helpers (app/game_display.hpp) - the resolution list's mode text
// (the original's "%d x %d (%dHz)"), the list selection by size and refresh rate, the video options file round trip, and
// the advanced detail options' mapping onto the renderer's frame options. Nothing here changes the display.
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "../app/game_display.hpp"
#include "../app/options_pages.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/game/campaign_poll.hpp"
#include "alamo/sim/pacing.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/option_fields.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_font.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using ::alamo::test::g_fail;

using namespace alamo;
using game::DisplayMode;

void labels_and_index() {
    CHECK(game::display_mode_label({1920, 1080, 60}) == "1920 x 1080 (60Hz)");
    CHECK(game::display_mode_label({800, 600, 144}) == "800 x 600 (144Hz)");
    CHECK(game::display_mode_label({1024, 768, 0}) == "1024 x 768");
    const std::vector<DisplayMode> m = {{1280, 720, 60}, {1280, 720, 120}, {1920, 1080, 60}, {1920, 1080, 144}, {1920, 1080, 165}};
    CHECK(game::display_mode_index(m, 1920, 1080, 144) == 3);
    CHECK(game::display_mode_index(m, 1920, 1080, 75) == 4);   // rate not offered: the highest rate of that size
    CHECK(game::display_mode_index(m, 1920, 1080) == 4);
    CHECK(game::display_mode_index(m, 1600, 900, 60) == 1);    // no such size: the largest mode under it
    CHECK(game::display_mode_index(m, 640, 480, 60) == -1);
    CHECK(game::display_mode_index(m, 1920, 1080, 143) == 3);  // QA U10: a folded rate selects its twin, not the highest
    CHECK(game::display_mode_index(m, 1280, 720, 59) == 0);
}

// QA U10: 119 / 120 and the like collapse to the higher rate per size; other rates and sizes stay.
void collapse_rates() {
    std::vector<DisplayMode> m = {{1920, 1080, 59},  {1920, 1080, 60},  {1920, 1080, 75},  {2560, 1440, 119},
                                  {3840, 2160, 75},  {3840, 2160, 100}, {3840, 2160, 119}, {3840, 2160, 120},
                                  {3840, 2160, 144}, {3840, 2160, 160}};
    game::collapse_refresh_rates(m);
    const std::vector<DisplayMode> want = {{1920, 1080, 60}, {1920, 1080, 75},  {2560, 1440, 119}, {3840, 2160, 75},
                                           {3840, 2160, 100}, {3840, 2160, 120}, {3840, 2160, 144}, {3840, 2160, 160}};
    CHECK(m == want);
    std::vector<DisplayMode> none = {{800, 600, 0}, {800, 600, 60}};
    game::collapse_refresh_rates(none);
    CHECK(none.size() == 2);
}

// #2009 with V-sync a cap at or above the refresh rate is the display's to hold; below it, or without V-sync, the limiter's.
void limiter_leaves_the_refresh_rate_to_vsync() {
    CHECK(game::limiter_fps(60, 60, true) == 0 && game::limiter_fps(200, 144, true) == 0);
    CHECK(game::limiter_fps(59, 60, true) == 59 && game::limiter_fps(30, 144, true) == 30);
    CHECK(game::limiter_fps(60, 60, false) == 60 && game::limiter_fps(200, 144, false) == 200);
    CHECK(game::limiter_fps(60, 0, true) == 60);  // unknown refresh rate
    CHECK(game::limiter_fps(0, 60, true) == 0 && game::limiter_fps(0, 0, false) == 0);
}

void real_modes() {
    // The machine's own list: sorted, distinct, every entry with a refresh rate the driver reported (or 0).
    const std::vector<DisplayMode> m = game::display_modes();
    std::printf("display modes: %zu", m.size());
    if (!m.empty()) std::printf(" (%s .. %s)", game::display_mode_label(m.front()).c_str(), game::display_mode_label(m.back()).c_str());
    std::printf("\n");
    for (size_t i = 1; i < m.size(); ++i) {
        const DisplayMode& a = m[i - 1];
        const DisplayMode& b = m[i];
        CHECK(a.width < b.width || (a.width == b.width && (a.height < b.height || (a.height == b.height && a.hz < b.hz))));
    }
#ifdef _WIN32
    // Every rate the list offers at the desktop's resolution is one the primary display accepts (CDS_TEST only: the
    // display is not switched) - the list item apply_display_mode would set.
    DEVMODEW cur{};
    cur.dmSize = sizeof cur;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &cur)) {
        uint32_t rates = 0;
        for (const DisplayMode& d : m) {
            if (d.width != cur.dmPelsWidth || d.height != cur.dmPelsHeight || d.hz == 0) continue;
            DEVMODEW want = cur;
            want.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
            want.dmDisplayFrequency = d.hz;
            const LONG rc = ChangeDisplaySettingsExW(nullptr, &want, nullptr, CDS_FULLSCREEN | CDS_TEST, nullptr);
            if (rc != DISP_CHANGE_SUCCESSFUL) std::printf("  %s: CDS_TEST %ld\n", game::display_mode_label(d).c_str(), static_cast<long>(rc));
            CHECK(rc == DISP_CHANGE_SUCCESSFUL);
            ++rates;
        }
        std::printf("desktop %lux%lu: %u refresh rates listed, each checked with CDS_TEST\n", cur.dmPelsWidth, cur.dmPelsHeight, rates);
        // QA U10: no size offers two rates one apart.
        for (size_t i = 1; i < m.size(); ++i)
            CHECK(!(m[i - 1].width == m[i].width && m[i - 1].height == m[i].height && m[i - 1].hz != 0 && m[i - 1].hz + 1 == m[i].hz));
    }
#endif
}

// t12: a resolution change waiting on "keep these settings?" is not stored; Yes stores it; No / timeout stores the old mode.
void profile_resolution_confirmation() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "alamo_game_display_tests_confirm";
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "video_options.txt").string();
    const std::vector<game::DisplayMode> modes = {{1280, 720, 60}, {1920, 1080, 60}, {2560, 1440, 144}};
    game::VideoProfile profile;
    profile.mode = modes[1];
    CHECK(game::save_video_profile(path, profile));
    ui::VideoSettings v;
    v.resolution = 2;
    v.vsync = false;
    v.unconfirmed = true;  // tried, the dialog is open
    CHECK(!game::update_video_profile(profile, v, modes) && profile.mode == modes[1] && profile.vsync);
    game::VideoProfile on_disk;
    CHECK(game::load_video_profile(path, on_disk) && on_disk.mode == modes[1]);
    // No / timeout: the previous resolution comes back confirmed and is what the file holds.
    v.unconfirmed = false;
    v.resolution = 1;
    CHECK(game::update_video_profile(profile, v, modes) && game::save_video_profile(path, profile));
    CHECK(game::load_video_profile(path, on_disk) && on_disk.mode == modes[1] && !on_disk.vsync);
    // Yes: the new one is stored.
    v.resolution = 2;
    CHECK(game::update_video_profile(profile, v, modes) && game::save_video_profile(path, profile));
    CHECK(game::load_video_profile(path, on_disk) && on_disk.mode == modes[2]);
    // An index outside the list leaves the stored mode.
    v.resolution = 7;
    CHECK(game::update_video_profile(profile, v, modes) && profile.mode == modes[2]);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// The profile bytes are independent of the UI descriptors. A field omitted
// from both the reader and writer must still fail this round trip.
void menu_profile_round_trip() {
    using namespace ui;
    const auto dir = std::filesystem::temp_directory_path() / "alamo_menu_profile_test";
    std::filesystem::create_directories(dir);
    const auto path = (dir / "options.txt").string();
    const auto video_path = (dir / "video.txt").string();
    const std::string options =
        "# alamo_game options (audio, gameplay, camera and controls, keyboard dialogs)\n"
        "game_speed=75\nstrategic_speed=25\nscroll_speed=59\ndifficulty=2\n"
        "auto_resolve=1\ndelay_tooltips=1\nabsolute_scroll=0\nalternate_mouse=1\n"
        "right_button_scroll=1\nboth_buttons_rotate=0\nsimplified_colors=1\nabilities_default_to_autofire=0\n"
        "volume_master=0.2100\nvolume_sfx=0.3200\nvolume_speech=0.4300\nvolume_music=0.5400\nsubtitles=0\n"
        "galactic_fov=35.0000\ntactical_fov=70.0000\ntactical_fov_set=1\nqueue_mods=2\n"
        "show_path_lines=1\nfleet_groups=1\ntactical_camera_mode=tactical360\nchord_orbit=0\nfleet_cohesion=1\n"
        "skirmish_faction=FactionA\nskirmish_colour=3\ntutorials_played=-1\nkey.Extra=81\n";
    const std::string display =
        "# alamo_game video options (written by the Video / Advanced video dialogs)\n"
        "width=1920\nheight=1080\nrefresh_hz=60\nvsync=1\nvsync_mode=mailbox\nwindow_mode=borderless\n"
        "ui_scale=135\nwidescreen=0\nframe_cap=94\ndetail=64\ngamma=69\naa_mode=taa\nupscaler=off\nupscale_quality=quality\noverlay_anchor=bottom_left\n"
        "particle_detail=31\nmesh_detail=42\ntexture_detail=53\nwater_detail=64\nshader_detail=75\nshadow_detail=86\n"
        "environment_detail=97\nanisotropy=8\nrender_scale=83\nsoft_shadows=0\nheat_distortion=1\nbloom=0\nambient_occlusion=1\n";
    std::ofstream(path) << options;
    std::ofstream(video_path) << display;
    const auto read = [](const std::string& file) {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream out;
        out << in.rdbuf();
        return out.str();
    };
    const auto original_options = read(path);
    const auto original_display = read(video_path);
    game::OptionsProfile p;
    game::VideoProfile vp;
    CHECK(game::load_options_profile(path, p));
    CHECK(game::load_video_profile(video_path, vp));
    DialogScript script;
    std::string rc;
    const auto control = [&](const char* id, bool check) {
        rc += "CONTROL \"\"," + std::string(id) + (check ? ",\"Button\",BS_AUTOCHECKBOX" : ",\"msctls_trackbar32\",TBS_BOTH | WS_TABSTOP");
        rc += ",1,1,40,12\n";
    };
    rc += "IDD_GAMEPLAY_OPTIONS_DIALOG DIALOGEX 0,0,400,400\nBEGIN\n";
    for (const auto& row : option::kGameplaySliders) control(row.id, false);
    for (const auto& row : option::kGameplayChecks) control(row.id, true);
    for (const auto* id : option::kDifficulty.radios) control(id, true);
    rc += "END\nIDD_AUDIO_OPTIONS_DIALOG DIALOGEX 0,0,400,400\nBEGIN\n";
    for (const auto& row : option::kVolumes) control(row.id, false);
    control(option::kSubtitles.id, true);
    rc += "END\nIDD_VIDEO_OPTIONS_DIALOG DIALOGEX 0,0,570,454\nBEGIN\nLISTBOX IDC_RESOLUTION_LIST,1,1,40,80\n";
    control("IDC_WIDESCREEN", true);
    control("IDC_GAMMA_SLIDER", false);
    rc += "END\nIDD_ADVANCED_VIDEO_OPTIONS_DIALOG DIALOGEX 0,0,571,454\nBEGIN\n";
    for (const auto& row : option::kAdvChecks) control(row.id, true);
    rc += "END\n";
    rc += "IDD_KEYBOARD_OPTIONS_DIALOG DIALOGEX 0,0,400,400\nBEGIN\nEDITTEXT IDC_EDIT_SELECT_ALL,1,1,80,14\nEND\n";
    CHECK(script.parse(rc));
    CHECK(script.merge(kPortDialogsRc));
    CHECK(script.extend(kPortDialogExtensionsRc));
    GuiSkin skin;
    TextureAtlas atlas;
    auto raster = make_box_rasterizer();
    FontCache fonts{*raster};
    GuiManager gui;
    gui.init(script, skin, atlas, fonts, nullptr);
    gui.resize(1024, 768);
    FrontEnd menu;
    MenuProviders providers;
    HotkeyTable hotkeys;
    providers.hotkeys = &hotkeys;
    p.bind(providers);
    providers.advanced_video = [&] { return vp.advanced; };
    providers.video = [&] {
        VideoSettings v = vp.menu_settings();
        v.resolutions = {U"1920 x 1080"};
        v.resolution = 0;
        return v;
    };
    menu.init(gui, {}, std::move(providers));
    std::vector<MenuAction> actions;
    const auto click = [&](std::string dialog, const char* id) {
        actions.clear();
        GuiEvent e;
        e.dialog = std::move(dialog);
        e.control = id;
        menu.update(std::span{&e, 1}, {}, actions);
    };
    const auto accept = [&](const char* page, const char* button, MenuAction::Kind expected) {
        click("IDD_MAIN_OPTIONS_DIALOG", page);
        CHECK(gui.top());
        click(menu.top(), button);
        CHECK(!actions.empty() && actions.front().kind == expected);
        return actions.empty() ? MenuAction{} : actions.front();
    };
    using K = MenuAction::Kind;
    const auto gameplay = accept("IDC_MAIN_OPTIONS_GAMEPLAY", "IDC_BUTTON_ACCEPT", K::ApplyGameplay).gameplay;
    CHECK(!p.accept_gameplay(gameplay));
    p.audio = accept("IDC_MAIN_OPTIONS_AUDIO", "IDC_OK", K::ApplyAudio).audio;
    p.accept_camera(accept("IDC_MAIN_OPTIONS_NETWORK", "IDC_BUTTON_ACCEPT", K::ApplyCamera).camera);
    const auto v = accept("IDC_MAIN_OPTIONS_VIDEO", "IDC_OK", K::ApplyVideo).video;
    game::update_video_profile(vp, v, {{1920, 1080, 60}});
    vp.advanced = accept("IDC_PORT_MAIN_OPTIONS_GRAPHICS", "IDC_OK", K::ApplyAdvancedVideo).advanced;
    game::sync_detail(vp);
    CHECK(game::save_options_profile(path, p));
    CHECK(game::save_video_profile(video_path, vp));
    CHECK(read(path) == original_options);
    CHECK(read(video_path) == original_display);

    // A literal control ID catches descriptor swaps that a no-edit pass cannot.
    click("IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_GAMEPLAY");
    if (auto* d = gui.top()) {
        const auto* tactical = d->get("IDC_GAME_SPEED_SLIDER");
        const auto* strategic = d->get("IDC_STRATEGIC_GAME_SPEED_SLIDER");
        const auto* scroll = d->get("IDC_SCROLL_SPEED_SLIDER");
        CHECK(tactical && tactical->range_min == 0 && tactical->range_max == 4 && tactical->value == 3);
        CHECK(strategic && strategic->range_min == 0 && strategic->range_max == 4 && strategic->value == 1);
        CHECK(scroll && scroll->range_max == 100 && scroll->value == 59);
        InputFrame left;
        left.keys_pressed.set(vk::kLeft);
        std::vector<GuiEvent> events;
        CHECK(d->focus("IDC_GAME_SPEED_SLIDER"));
        gui.update(left, {}, 1.0, events);
        CHECK(d->focus("IDC_STRATEGIC_GAME_SPEED_SLIDER"));
        gui.update(left, {}, 2.0, events);
    }
    click(menu.top(), "IDC_BUTTON_ACCEPT");
    CHECK(!actions.empty());
    if (actions.empty()) return;
    CHECK(!p.accept_gameplay(actions.front().gameplay));
    CHECK(game::save_options_profile(path, p));
    auto edited = original_options;
    edited.replace(edited.find("game_speed=75"), 13, "game_speed=50");
    edited.replace(edited.find("strategic_speed=25"), 18, "strategic_speed=0");
    CHECK(read(path) == edited);

    // Older profiles can lie between slider stops. Accepting without an edit preserves their values.
    p.gameplay.game_speed = 38;
    click("IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_GAMEPLAY");
    if (auto* d = gui.top()) d->set_value("IDC_GAME_SPEED_SLIDER", 4);
    click(menu.top(), "IDC_CANCEL_BUTTON");
    CHECK(actions.empty());
    const auto untouched = accept("IDC_MAIN_OPTIONS_GAMEPLAY", "IDC_BUTTON_ACCEPT", K::ApplyGameplay).gameplay;
    CHECK(untouched.game_speed == 38 && untouched.strategic_speed == 0 && untouched.scroll_speed == 59);
    click("IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_GAMEPLAY");
    click(menu.top(), "IDC_DEFAULTS_BUTTON");
    click(menu.top(), "IDC_BUTTON_ACCEPT");
    CHECK(!actions.empty() && actions.front().gameplay.game_speed == 50 && actions.front().gameplay.strategic_speed == 50);

    p.gameplay.strategic_speed = -1;
    p.gameplay.scroll_speed = 140;
    const auto bounded = accept("IDC_MAIN_OPTIONS_GAMEPLAY", "IDC_BUTTON_ACCEPT", K::ApplyGameplay).gameplay;
    CHECK(bounded.game_speed == 38 && bounded.strategic_speed == 0 && bounded.scroll_speed == 100);
    p.gameplay = untouched;

    auto changed = p.gameplay;
    changed.difficulty = 0;
    CHECK(p.accept_gameplay(changed));
    p.tactical_fov_set = false;
    p.accept_camera(p.camera);
    CHECK(!p.tactical_fov_set);
    auto moved = p.camera;
    moved.tactical_fov_deg -= 1.0f;
    p.accept_camera(moved);
    CHECK(p.tactical_fov_set);

    // Dynamic key slots share a profile prefix. Accept the edits, then reload
    // the complete table through the same profile path as the game.
    HotkeyTable expected;
    expected.bind(20, {'Q', HotkeyMod::Ctrl});
    expected.save(p.keys);
    CHECK(hotkeys.load(p.keys));
    click("IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_KEYBOARD");
    CHECK(gui.top() && gui.top()->focus("IDC_EDIT_SELECT_ALL"));
    InputFrame raw;
    raw.keys_pressed.set(0x87);  // F24, unassigned
    menu.update({}, raw, actions);
    click(menu.top(), "IDC_APPLY");
    CHECK(!actions.empty() && actions.front().kind == K::KeybindingsChanged);
    expected.bind(10, {0x87, HotkeyMod::None});  // SelectAll in the original profile
    p.store_keys(hotkeys);
    CHECK(game::save_options_profile(path, p));
    game::OptionsProfile loaded;
    CHECK(game::load_options_profile(path, loaded));
    HotkeyTable restored;
    CHECK(restored.load(loaded.keys));
    for (uint16_t slot = 0; slot < kHotkeySlots; ++slot) CHECK(restored.binding(slot) == expected.binding(slot));
    CHECK(!loaded.keys.contains("Extra"));
}

void profile_round_trip() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "alamo_game_display_tests";
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "video_options.txt").string();
    game::VideoProfile p;
    p.mode = {2560, 1440, 165};
    p.vsync = false;
    p.vsync_mode = ui::VsyncMode::Mailbox;
    p.frame_cap = ui::kFrameCapDisplay;
    p.window_mode = ui::WindowMode::Borderless;  // UI5 t01 / display mode list
    p.ui_scale = 175;
    p.widescreen = false;  // the non-default value round-trips
    p.detail = 40;
    p.gamma = 70;
    p.anti_alias = ui::kAaMsaa4;
    p.advanced.ambient_occlusion = true;
    p.advanced.anisotropy = 8;
    p.advanced.mesh = 25;
    p.advanced.bloom = false;
    p.advanced.render_scale = 75;
    CHECK(game::save_video_profile(path, p));
    game::VideoProfile q;
    CHECK(game::load_video_profile(path, q));
    CHECK(q.mode == p.mode);
    CHECK(!q.vsync && q.vsync_mode == ui::VsyncMode::Mailbox && q.frame_cap == ui::kFrameCapDisplay);
    CHECK(q.detail == 40 && q.gamma == 70 && q.anti_alias == ui::kAaMsaa4);
    CHECK(q.advanced == p.advanced);
    CHECK(q.window_mode == ui::WindowMode::Borderless && q.ui_scale == 175 && !q.widescreen);
    {
        const std::vector<game::DisplayMode> all{{1024, 768, 60}, {1280, 1024, 60}, {1920, 1080, 60}, {2560, 1440, 144}};
        ui::VideoSettings v;
        v.window_mode = ui::WindowMode::Windowed;
        v.ui_scale = 900;  // clamped to kUiScaleMax
        v.widescreen = false;
        game::VideoProfile r;
        r.window_mode = ui::WindowMode::Fullscreen;
        CHECK(game::update_video_profile(r, v, all) && r.window_mode == ui::WindowMode::Windowed && r.ui_scale == ui::kUiScaleMax && !r.widescreen);
    }
    // A partial file (hand-written) keeps the other values.
    {
        std::ofstream f(path, std::ios::trunc);
        f << "# comment\r\nanti_aliasing = taa\r\nanisotropy=16\nrender_scale=5\n";
    }
    game::VideoProfile r;
    CHECK(game::load_video_profile(path, r));
    CHECK(r.anti_alias == ui::kAaTaa && r.advanced.anisotropy == 16);
    CHECK(r.advanced.render_scale == 25);  // clamped to render::kRenderScaleMin
    CHECK(game::render_scale_value(75) == 0.75f && game::render_scale_value(100) == 1.0f && game::render_scale_value(0) == 0.25f);
    CHECK(r.mode.width == 0 && r.vsync && !r.advanced.ambient_occlusion && r.advanced.bloom);
    CHECK(r.window_mode == ui::WindowMode::Windowed && r.ui_scale == 100);  // the defaults: windowed, UI scale 100 %
    CHECK(r.widescreen);  // [port: Gabriel 2026-12-08] the default: base FoC with Widescreen ticked
    // A profile from before the display mode list: "windowed=0" is Fullscreen, "windowed=1" Windowed; window_mode wins.
    for (const auto& [text, want] : {std::pair{"windowed=0\n", ui::WindowMode::Fullscreen}, std::pair{"windowed=1\n", ui::WindowMode::Windowed},
                                     std::pair{"windowed=0\nwindow_mode=borderless\nui_scale=50\n", ui::WindowMode::Borderless}}) {
        {
            std::ofstream f(path, std::ios::trunc);
            f << text;
        }
        game::VideoProfile old;
        CHECK(game::load_video_profile(path, old) && old.window_mode == want && old.ui_scale >= ui::kUiScaleMin);
    }
    CHECK(game::parse_window_mode("borderless") == ui::WindowMode::Borderless && !game::parse_window_mode("exclusive"));
    CHECK(!game::load_video_profile((dir / "missing.txt").string(), r));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// [port: Gabriel 2026-12-08] Options > Video > Widescreen off: a 4:3 area centred in a wider window.
void view_rect() {
    using game::game_view_rect;
    const game::GameViewRect a = game_view_rect(1920, 1080, false);
    CHECK(a.x == 0 && a.y == 0 && a.width == 1440 && a.height == 1080);  // stretched across the window at present
    const game::GameViewRect b = game_view_rect(1920, 1080, true);
    CHECK(b.x == 0 && b.width == 1920 && b.height == 1080);
    const game::GameViewRect c = game_view_rect(1280, 1024, false);  // narrower than 4:3: the whole window
    CHECK(c.x == 0 && c.width == 1280 && c.height == 1024);
    const game::GameViewRect d = game_view_rect(1024, 768, false);
    CHECK(d.x == 0 && d.width == 1024);
    const game::GameViewRect e = game_view_rect(3840, 2160, false);
    CHECK(e.width == 2880 && e.x == 0);
    CHECK(game_view_rect(800, 0, false).width == 800);
}

void detail_options() {
    render::RecordOptions o;
    game::apply_detail_options(o, ui::AdvancedVideoSettings{});  // defaults: the view's own frame options
    // Soft shadows default on in the dialog: the checkbox now reaches the renderer (playtest 3 t10: it could only turn them off).
    CHECK(o.lod_detail == 1.0f && o.shadows && o.soft_shadows && o.bloom_strength < 0.0f && o.heat_amount < 0.0f);
    CHECK(o.shader_detail == 3 && o.water_detail == 2);  // slider 100 = the renderer's maximum
    render::RecordOptions soft;
    soft.soft_shadows = true;
    ui::AdvancedVideoSettings no_soft;
    no_soft.soft_shadows = false;
    game::apply_detail_options(soft, no_soft);
    CHECK(!soft.soft_shadows);
    game::apply_detail_options(soft, ui::AdvancedVideoSettings{});  // and back on
    CHECK(soft.soft_shadows);
    ui::AdvancedVideoSettings s;
    s.mesh = 50;
    s.shadow = 0;
    s.bloom = false;
    s.heat_distortion = false;
    render::RecordOptions p;
    game::apply_detail_options(p, s);
    CHECK(p.lod_detail == 0.5f && !p.shadows && !p.soft_shadows && p.bloom_strength == 0.0f && p.heat_amount == 0.0f);
    render::RecordOptions space;
    space.shadows = false;  // a view without shadows never gets soft shadows
    game::apply_detail_options(space, ui::AdvancedVideoSettings{});
    CHECK(!space.shadows && !space.soft_shadows);
}

// A list of named levels (ui::LevelChoice) tells the truth when each level's value has a different effect in the renderer's own
// mapping `f` from its neighbours', the level starts exactly where that effect starts, and every stored value 0..100 has the
// effect of the level it falls in.
template <size_t N, class F>
void effect(const ui::LevelChoice (&levels)[N], F f) {
    const std::span<const ui::LevelChoice> list(levels);
    for (size_t i = 0; i < N; ++i) {
        CHECK(f(levels[i].value) == f(levels[i].from));
        if (i > 0) CHECK(f(levels[i].from) != f(levels[i - 1].value) && f(levels[i].from - 1) == f(levels[i - 1].value));
    }
    for (int32_t v = 0; v <= 100; ++v) {
        const size_t k = ui::level_index(list, v);
        if (f(v) != f(levels[k].value)) std::printf("value %d: effect %d, but its level %zu (value %d) gives %d\n", v, f(v), k, levels[k].value, f(levels[k].value));
        CHECK(f(v) == f(levels[k].value));
    }
}

void detail_mappings() {
    // t11: the remaining sliders bind to real renderer parameters; 100 / default = today's look.
    CHECK(game::shader_level(100) == 3 && game::shader_level(0) == 0 && game::shader_level(50) == 2 && game::shader_level(17) == 1);
    CHECK(game::water_level(100) == 2 && game::water_level(50) == 1 && game::water_level(0) == 0 && game::water_level(24) == 0);
    CHECK(game::texture_reduction(100) == 0 && game::texture_reduction(50) == 1 && game::texture_reduction(0) == 2);
    CHECK(game::particle_detail(100) == 1.0f && game::particle_detail(0) == 0.0f && game::particle_detail(250) == 1.0f);
    CHECK(game::environment_fade_scale(100) == 1.0f && std::fabs(game::environment_fade_scale(0) - 0.6f) < 1e-6f);
    CHECK(game::gamma_value(50) == 1.0f && game::gamma_value(100) == 2.0f && game::gamma_value(0) == 0.5f);
    // [port: Gabriel 2026-11-13] One list, one mode: exactly one of SMAA / TAA / MSAA (or none), each at its one quality.
    {
        struct Want {
            int32_t mode;
            bool smaa, taa;
            uint32_t msaa;
        };
        const Want wants[] = {{ui::kAaOff, false, false, 1},  {ui::kAaSmaa, true, false, 1},   {ui::kAaTaa, false, true, 1},
                              {ui::kAaMsaa2, false, false, 2}, {ui::kAaMsaa4, false, false, 4}, {ui::kAaMsaa8, false, false, 8}};
        CHECK(std::size(wants) == std::size(ui::kAntiAliasChoices));
        for (size_t i = 0; i < std::size(wants); ++i) {
            const Want& w = wants[i];
            CHECK(ui::kAntiAliasChoices[i].value == w.mode && ui::level_index(ui::kAntiAliasChoices, w.mode) == i);
            render::RecordOptions o;
            o.taa_weight = 0.3f;  // a stale weight is reset to the renderer default
            o.upscaler = render::Upscaler::Fsr;  // the upscaler Off clears it
            game::apply_aa_options(o, w.mode);
            CHECK(o.smaa == w.smaa && o.taa == w.taa && o.msaa == w.msaa && o.taa_weight < 0.0f && o.upscaler == render::Upscaler::None);
            CHECK(game::taa_active(w.mode) == w.taa && game::aa_msaa_samples(w.mode) == w.msaa);
            CHECK(game::parse_aa_mode(game::aa_mode_name(w.mode)) == w.mode);
            // [port: Gabriel 2026-11-13] The upscaler, a list of its own: FSR or XeSS at each quality replaces any anti-aliasing
            // mode (TAA on as the fallback, no SMAA, one sample).
            for (const auto& [type, want] : {std::pair{ui::kUpscalerFsr, render::Upscaler::Fsr}, std::pair{ui::kUpscalerXess, render::Upscaler::Xess}})
                for (int32_t q = ui::kUpscaleNative; q <= ui::kUpscaleUltra; ++q) {
                    render::RecordOptions f;
                    game::apply_aa_options(f, w.mode, type, q);
                    CHECK(f.upscaler == want && f.upscale_quality == static_cast<render::UpscaleQuality>(q) && f.taa && !f.smaa && f.msaa == 1);
                }
        }
        CHECK(!game::parse_aa_mode("high") && std::string(game::aa_mode_name(99)) == "off");
        CHECK(!game::parse_aa_mode("fsr_quality") && !game::parse_aa_mode("xess_quality"));  // not anti-aliasing modes any more
        // Upscaler and quality lists: one row per type / level, names round-trip.
        CHECK(std::size(ui::kUpscalerChoices) == 3 && ui::kUpscalerChoices[1].value == ui::kUpscalerFsr &&
              ui::kUpscalerChoices[2].value == ui::kUpscalerXess &&
              std::size(ui::kUpscaleQualityChoices) == render::kUpscaleQualityCount);
        for (size_t i = 0; i < std::size(ui::kUpscaleQualityChoices); ++i)
            CHECK(ui::kUpscaleQualityChoices[i].value == static_cast<int32_t>(i) &&
                  game::parse_upscale_quality(game::upscale_quality_name(static_cast<int32_t>(i))) == static_cast<int32_t>(i));
        CHECK(game::parse_upscaler(game::upscaler_name(ui::kUpscalerFsr)) == ui::kUpscalerFsr && std::string(game::upscaler_name(7)) == "off");
        CHECK(game::parse_upscaler(game::upscaler_name(ui::kUpscalerXess)) == ui::kUpscalerXess);
        CHECK(!game::fsr_quality(ui::kUpscalerOff, ui::kUpscaleUltra) && !game::fsr_quality(ui::kUpscalerXess, ui::kUpscaleUltra) &&
              game::fsr_quality(ui::kUpscalerFsr, 99) == render::UpscaleQuality::Quality);
        CHECK(!game::xess_quality(ui::kUpscalerFsr, ui::kUpscaleUltra) &&
              game::xess_quality(ui::kUpscalerXess, ui::kUpscaleBalanced) == render::UpscaleQuality::Balanced);
        CHECK(game::aa_upscaler(ui::kUpscalerOff) == render::Upscaler::None && game::aa_upscaler(ui::kUpscalerXess) == render::Upscaler::Xess);
    }
    // The Video dialog's list sets the profile; older profiles still load: the TAA strength ("anti_alias" above 0 = TAA) and
    // the Advanced dialog's box ("anti_aliasing=taa"); "aa_mode" wins.
    {
        game::VideoProfile aa;
        ui::VideoSettings vs;
        vs.anti_alias = ui::kAaSmaa;
        CHECK(game::update_video_profile(aa, vs, {}) && aa.anti_alias == ui::kAaSmaa);
        vs.anti_alias = ui::kAaOff;
        CHECK(game::update_video_profile(aa, vs, {}) && aa.anti_alias == ui::kAaOff);
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "alamo_game_display_aa";
        std::filesystem::create_directories(dir);
        const std::string path = (dir / "video_options.txt").string();
        const auto load = [&](const char* text) {
            {
                std::ofstream f(path, std::ios::trunc);
                f << text;
            }
            game::VideoProfile r;
            CHECK(game::load_video_profile(path, r));
            return r.anti_alias;
        };
        CHECK(load("anti_aliasing=taa\nanti_alias=0\n") == ui::kAaTaa);   // old file: box on, slider 0
        CHECK(load("anti_aliasing=off\nanti_alias=30\n") == ui::kAaTaa);  // old file: box off, slider above 0
        CHECK(load("anti_alias=100\n") == ui::kAaTaa);                     // old file: High strength
        CHECK(load("anti_alias=0\n") == ui::kAaOff);
        CHECK(load("anti_alias=63\naa_mode=msaa8\n") == ui::kAaMsaa8);     // the new key wins
        CHECK(load("aa_mode=smaa\n") == ui::kAaSmaa);
        CHECK(load("aa_mode=ultra\n") == ui::kAaOff);                      // unknown name: the default stays
        // [port: Gabriel 2026-11-13] Upscaler keys; an "aa_mode=fsr_<quality>" profile (FSR in the AA list) loads as FSR + TAA.
        const auto load_up = [&](const char* text) {
            {
                std::ofstream f(path, std::ios::trunc);
                f << text;
            }
            game::VideoProfile r;
            CHECK(game::load_video_profile(path, r));
            return r;
        };
        game::VideoProfile up = load_up("aa_mode=smaa\n");
        CHECK(up.upscaler == ui::kUpscalerOff && up.upscale_quality == ui::kUpscaleQuality);
        up = load_up("aa_mode=msaa4\nupscaler=fsr\nupscale_quality=performance\n");
        CHECK(up.anti_alias == ui::kAaMsaa4 && up.upscaler == ui::kUpscalerFsr && up.upscale_quality == ui::kUpscalePerformance);
        up = load_up("aa_mode=fsr_balanced\n");
        CHECK(up.anti_alias == ui::kAaTaa && up.upscaler == ui::kUpscalerFsr && up.upscale_quality == ui::kUpscaleBalanced);
        up = load_up("aa_mode=xess_performance\n");
        CHECK(up.anti_alias == ui::kAaTaa && up.upscaler == ui::kUpscalerXess && up.upscale_quality == ui::kUpscalePerformance);
        up = load_up("aa_mode=fsr_ultra\nupscaler=off\n");  // the new key wins
        CHECK(up.anti_alias == ui::kAaTaa && up.upscaler == ui::kUpscalerOff && up.upscale_quality == ui::kUpscaleUltra);
        up = load_up("upscaler=dlss\nupscale_quality=max\n");  // unknown names: the defaults stay
        CHECK(up.upscaler == ui::kUpscalerOff && up.upscale_quality == ui::kUpscaleQuality);
        // Saved and loaded back; the Graphics page's ApplyVideo sets them.
        vs.upscaler = ui::kUpscalerFsr;
        vs.upscale_quality = ui::kUpscaleNative;
        CHECK(game::update_video_profile(aa, vs, {}) && aa.upscaler == ui::kUpscalerFsr && aa.upscale_quality == ui::kUpscaleNative);
        CHECK(game::save_video_profile(path, aa));
        game::VideoProfile back;
        CHECK(game::load_video_profile(path, back) && back.upscaler == ui::kUpscalerFsr && back.upscale_quality == ui::kUpscaleNative &&
              back.anti_alias == aa.anti_alias);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    // The named levels of the dialogs tell the truth: every level a list offers does something different from its neighbours in the
    // renderer's own mapping, and a stored value falls in the level the renderer treats it as (all 101 values, every option).
    {
        effect(ui::kLevels4, [](int32_t v) { return game::shader_level(v); });
        effect(ui::kLevels3, [](int32_t v) { return game::water_level(v); });
        effect(ui::kTextureChoices, [](int32_t v) { return static_cast<int32_t>(game::texture_reduction(v)); });
        // #1023: Shadow detail has retail's four slider positions, its ShadowDetail 0..3 (blob_shadows.hpp): 0 draws no shadows,
        // 1..3 draw them with the blob types below their Blob_Shadow_Below_Detail_Level as blobs.
        CHECK(std::size(ui::kShadowChoices) == 4);
        effect(ui::kShadowChoices, [](int32_t v) {
            ui::AdvancedVideoSettings s;
            s.shadow = v;
            render::RecordOptions r;
            game::apply_detail_options(r, s);
            CHECK(r.shadows == (game::shadow_level(v) > 0));
            return game::shadow_level(v);
        });
        CHECK(game::shadow_level(0) == 0 && game::shadow_level(100) == 3 /* render::kPortShadowDetailOn */ &&game::shadow_level(250) == 3);
        // The four quality levels are four different looks.
        std::array<int, 4> shader{}, tex{}, shadow{};
        for (size_t i = 0; i < 4; ++i) {
            shader[i] = game::shader_level(ui::kQualityPresets[i]);
            tex[i] = static_cast<int>(game::texture_reduction(ui::kQualityPresets[i]));
            shadow[i] = game::shadow_level(ui::kQualityPresets[i]);
        }
        CHECK(shader == (std::array<int, 4>{0, 1, 2, 3}) && tex == (std::array<int, 4>{2, 1, 0, 0}));
        CHECK(shadow == (std::array<int, 4>{0, 1, 2, 3}));
    }
    // The overall quality level as a preset: the seven options follow, the checks / anisotropy stay.
    ui::AdvancedVideoSettings custom;
    custom.bloom = false;
    custom.anisotropy = 8;
    custom.mesh = 10;
    const ui::AdvancedVideoSettings low = game::detail_preset(custom, 30);
    CHECK(low.particle == 30 && low.mesh == 30 && low.texture == 30 && low.water == 30 && low.shader == 30 && low.shadow == 30 &&
          low.environment == 30);
    CHECK(!low.bloom && low.anisotropy == 8 && low.soft_shadows == custom.soft_shadows);
    CHECK(game::detail_preset(custom, 400).mesh == 100);
    for (size_t i = 0; i < ui::kQualityCount; ++i) CHECK(ui::quality_level(game::detail_preset(custom, ui::kQualityPresets[i])) == i);
    CHECK(ui::quality_level(custom) == ui::kQualityCustom);  // mesh 10 (Low) amid Ultra
    // t43: and the seven give the Detail slider its level, a preset exactly.
    game::VideoProfile dp;
    dp.detail = 100;
    dp.advanced = low;
    game::sync_detail(dp);
    CHECK(dp.detail == 30);
    dp.advanced.mesh = 100;  // custom mix: the rounded mean
    game::sync_detail(dp);
    CHECK(dp.detail == 40);
}

// the options file round trip and the game speed index.
void options_round_trip() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "alamo_game_display_tests";
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "game_options.txt").string();
    game::OptionsProfile p;
    p.audio.master = 0.25f;
    p.audio.music = 0.0f;
    p.audio.subtitles = false;
    p.gameplay.game_speed = 75;
    p.gameplay.strategic_speed = 0;
    p.gameplay.alternate_mouse = true;
    p.gameplay.abilities_autofire = false;
    p.gameplay.auto_resolve = true;
    p.gameplay.difficulty = 2;
    p.camera.tactical_fov_deg = 70.0f;
    p.camera.queue_mods = 2;
    p.camera.show_path_lines = true;
    p.camera.fleet_groups = true;  // #175
    p.camera.tactical_camera_mode = ui::TacticalCameraMode::Tactical360;
    p.camera.chord_orbit = true;
    p.camera.fleet_cohesion = true;  // #157
    p.tactical_fov_set = true;
    ui::HotkeyTable t;
    ui::HotkeyBinding b = t.binding(20);
    b.key = 'Q';
    t.bind(20, b);
    t.save(p.keys);
    p.skirmish.faction = "Empire";  // modc t47
    p.skirmish.colour = 1;
    p.tutorials_played = "-1";  // #452
    CHECK(game::save_options_profile(path, p));
    game::OptionsProfile q;
    CHECK(q.skirmish.faction.empty() && q.skirmish.colour == -1 && q.tutorials_played.empty());
    CHECK(game::load_options_profile(path, q));
    CHECK(q.skirmish.faction == "Empire" && q.skirmish.colour == 1 && q.tutorials_played == "-1");
    CHECK(std::fabs(q.audio.master - 0.25f) < 1e-4f && q.audio.music == 0.0f && q.audio.sfx == 1.0f && !q.audio.subtitles);
    CHECK(q.gameplay.game_speed == 75 && q.gameplay.strategic_speed == 0 && q.gameplay.alternate_mouse &&
          !q.gameplay.abilities_autofire && q.gameplay.auto_resolve && q.gameplay.difficulty == 2 && q.gameplay.absolute_scroll);
    {  // #467 / #473: the retail defaults, and the old keys are not read
        const ui::GameplaySettings d;
        CHECK(!d.auto_resolve && d.abilities_autofire);
        std::istringstream old("ask_autoresolve=1\nabilities_autofire=0\n");
        ui::GameplaySettings g3;
        game::GameplayPage::load(game::OptionsKeys::parse(old), g3);
        CHECK(!g3.auto_resolve && g3.abilities_autofire);
    }
    CHECK(std::fabs(q.camera.tactical_fov_deg - 70.0f) < 1e-3f && q.camera.queue_mods == 2 && q.tactical_fov_set &&
          q.camera.show_path_lines && q.camera.fleet_groups && q.camera.fleet_cohesion &&
          q.camera.tactical_camera_mode == ui::TacticalCameraMode::Tactical360 && q.camera.chord_orbit);
    CHECK(!game::OptionsProfile{}.camera.fleet_groups);  // off by default
    CHECK(!game::OptionsProfile{}.camera.fleet_cohesion);  // #157: Loose by default
    CHECK(game::OptionsProfile{}.camera.tactical_camera_mode == ui::TacticalCameraMode::CurrentControls &&
          game::OptionsProfile{}.camera.chord_orbit);  // a fresh profile: Current Controls (#1183), chord orbit on (#1181)
    // #175: a new game has fleet groups when the option or --fleet-groups says so.
    ui::CameraSettings off, on;
    on.fleet_groups = true;
    CHECK(!game::new_game_fleet_groups(false, off) && game::new_game_fleet_groups(false, on) &&
          game::new_game_fleet_groups(true, off) && game::new_game_fleet_groups(true, on));
    CHECK(q.keys == p.keys);
    ui::HotkeyTable u;
    CHECK(u.load(q.keys) && u.binding(20).key == 'Q');
    CHECK(!game::load_options_profile((dir / "missing_options.txt").string(), q));
    CHECK(game::game_speed_index(0) == 0 && game::game_speed_index(50) == 2 && game::game_speed_index(100) == 4 &&
          game::game_speed_index(62) == 2 && game::game_speed_index(63) == 3 && game::game_speed_index(-5) == 0);
}

// each options page reads and writes its own keys (options_pages.hpp); the setup pages convert an accepted
// dialog and leave a dialog that was never accepted at the session's defaults.
void options_pages() {
    std::ostringstream out;
    ui::GameplaySettings g;
    g.difficulty = 2;
    g.alternate_mouse = true;
    game::GameplayPage::save(out, g);
    CHECK(out.str() ==
          "game_speed=50\nstrategic_speed=50\nscroll_speed=33\ndifficulty=2\nauto_resolve=0\ndelay_tooltips=0\n"
          "absolute_scroll=1\nalternate_mouse=1\nright_button_scroll=0\nboth_buttons_rotate=0\nsimplified_colors=0\n"
          "abilities_default_to_autofire=1\n");
    std::istringstream in("# comment\n difficulty = 9 \nalternate_mouse=on\ngame_speed=\nvolume_sfx=2.5\nsubtitles=0\n"
                          "galactic_fov=200\ntactical_fov=\nqueue_mods=258\ntactical_camera_mode=tactical360\nchord_orbit=1\n"
                          "key.Pause=80\nkey.Empty=\nskirmish_colour=12\n");
    const game::OptionsKeys k = game::OptionsKeys::parse(in);
    ui::GameplaySettings g2;
    game::GameplayPage::load(k, g2);
    CHECK(g2.difficulty == 2 && g2.alternate_mouse && g2.game_speed == 50);  // clamped; an empty value keeps the default
    ui::AudioVolumes a;
    game::AudioPage::load(k, a);
    CHECK(a.sfx == 1.0f && !a.subtitles && a.master == 1.0f);
    game::CameraPage::Settings cam;
    game::CameraPage::load(k, cam);
    CHECK(cam.camera.galactic_fov_deg == ui::kGalacticFovMaxDeg && cam.camera.tactical_fov_deg == 55.0f &&
          cam.camera.queue_mods == 2 && !cam.tactical_fov_set &&
          cam.camera.tactical_camera_mode == ui::TacticalCameraMode::Tactical360 && cam.camera.chord_orbit);
    {
        std::istringstream bad("tactical_camera_mode=unknown_mode\nchord_orbit=0\n");
        game::CameraPage::Settings def_cam;
        game::CameraPage::load(game::OptionsKeys::parse(bad), def_cam);
        CHECK(def_cam.camera.tactical_camera_mode == ui::TacticalCameraMode::CurrentControls && !def_cam.camera.chord_orbit);
    }
    {  // #1185: Classic Retail saves as "classic" and loads back
        game::CameraPage::Settings c;
        c.camera.tactical_camera_mode = ui::TacticalCameraMode::ClassicRetail;
        std::ostringstream o;
        game::CameraPage::save(o, c);
        CHECK(o.str().find("tactical_camera_mode=classic\n") != std::string::npos);
        std::istringstream back(o.str());
        game::CameraPage::Settings r;
        game::CameraPage::load(game::OptionsKeys::parse(back), r);
        CHECK(r.camera.tactical_camera_mode == ui::TacticalCameraMode::ClassicRetail);
    }
    ui::HotkeyProfile keys;
    game::KeysPage::load(k, keys);
    CHECK(keys.size() == 1 && keys["Pause"] == 80);
    ui::SkirmishProfile slot;
    game::SkirmishSlotPage::load(k, slot);
    CHECK(slot.colour == 8 && slot.faction.empty());
    std::ostringstream none;
    game::SkirmishSlotPage::save(none, ui::SkirmishProfile{});
    CHECK(none.str().empty());  // never stored: no lines

    ui::GameOptionsSetup go;
    go.credits = 9000;
    CHECK(!game::CampaignOptionsPage::session_options(go).set && game::CampaignOptionsPage::session_options(go).credits == 6000);
    go.set = true;
    go.start_tech = 2;
    go.max_tech = 4;
    go.auto_resolve = ui::kAutoResolveNever;
    go.random_events = true;
    const game::CampaignOptions co = game::CampaignOptionsPage::session_options(go);
    CHECK(co.set && co.credits == 9000 && co.start_tech == 2 && co.max_tech == 4 && co.auto_resolve == ui::kAutoResolveNever &&
          co.random_events);
    ui::SkirmishOptionsSetup so;
    so.credits = -5;
    so.win_condition = 0x1ff;
    so.heroes = false;
    CHECK(game::SkirmishOptionsPage::battle_options(so) == sim::BattleConfig::SkirmishOptions{});
    so.set = true;
    const sim::BattleConfig::SkirmishOptions bo = game::SkirmishOptionsPage::battle_options(so);
    CHECK(bo.set && bo.credits == 0 && bo.win_condition == 0xff && !bo.heroes && bo.starting_units && bo.prebuilt_base);
}
// #137 t01: the profiles under a %LOCALAPPDATA% outside the ANSI code page. The folder is named in Hebrew and CJK, which
// no single code page holds: the default paths keep its name (UTF-8), and a profile written there is read back there.
void profiles_outside_ansi() {
    wchar_t* old = nullptr;
    size_t old_len = 0;
    const bool had = _wdupenv_s(&old, &old_len, L"LOCALAPPDATA") == 0 && old;
    const std::wstring saved = had ? std::wstring(old) : std::wstring();
    std::free(old);
    // unique per run (two test runs at once must not share it)
    const std::filesystem::path root = std::filesystem::temp_directory_path() /
                                       (L"alamo_t137_\u05D0\u05D1_\u4E2D\u6587_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    CHECK(_wputenv_s(L"LOCALAPPDATA", root.c_str()) == 0);
    const std::string vp = game::default_video_profile_path(), op = game::default_options_profile_path();
    // the UTF-8 name of the folder: "alamo_t137_" + U+05D0 U+05D1 + "_" + U+4E2D U+6587
    CHECK(vp.find("alamo_t137_\xD7\x90\xD7\x91_\xE4\xB8\xAD\xE6\x96\x87") != std::string::npos);
    CHECK(op.find("alamo_t137_\xD7\x90\xD7\x91_\xE4\xB8\xAD\xE6\x96\x87") != std::string::npos);
    const auto restore = [&] {
        if (had) (void)_wputenv_s(L"LOCALAPPDATA", saved.c_str());
        else (void)_wputenv_s(L"LOCALAPPDATA", L"");
        std::filesystem::remove_all(root, ec);
    };
    if (vp.find("alamo_t137_") == std::string::npos || op.find("alamo_t137_") == std::string::npos) {
        restore();  // never write over the real profiles
        return;
    }
    game::VideoProfile v;
    v.mode = {1600, 900, 75};
    v.ui_scale = 125;
    CHECK(game::save_video_profile(vp, v));
    CHECK(std::filesystem::exists(root / L"alamo" / L"video_options.txt", ec));
    game::VideoProfile v2;
    CHECK(game::load_video_profile(vp, v2) && v2.mode == v.mode && v2.ui_scale == 125);
    game::OptionsProfile o;
    o.gameplay.difficulty = 2;
    o.audio.master = 0.5f;
    CHECK(game::save_options_profile(op, o));
    CHECK(std::filesystem::exists(root / L"alamo" / L"game_options.txt", ec));
    game::OptionsProfile o2;
    CHECK(game::load_options_profile(op, o2) && o2.gameplay.difficulty == 2 && o2.audio.master == 0.5f);
    restore();
}
void campaign_poll_timer() {
    game::CampaignPollSchedule polls;
    CHECK(polls.begin(100, false) && polls.after_present(100) == 0);
    CHECK(polls.begin(101, false) && polls.after_present(101) == 3);
    CHECK(!polls.begin(102, true) && polls.after_present(102) == 0);
    CHECK(!polls.begin(103, false));  // early signal or no timer available
    CHECK(polls.begin(104, false) && polls.after_present(105) == 0);
    CHECK(polls.begin(106, false) && polls.after_present(106) == 3);
    CHECK(!polls.begin(109, true) && polls.after_present(109) == 0);
    CHECK(polls.begin(112, false) && polls.after_present(112) == 0);

    game::CampaignPollTimer clock;
    CHECK(clock.begin(100));
    clock.after_present(100);
    CHECK(clock.begin(101));
    clock.after_present(101);  // three milliseconds remain
    CHECK(!clock.begin(102));
    clock.after_present(102);  // display only
    CHECK(!clock.begin(103));
    CHECK(clock.begin(99));  // a regressing clock clears the wait
    clock.after_present(100);
    CHECK(clock.begin(101));
    clock.after_present(101);
    clock.reset();  // pause / new session
    CHECK(clock.begin(102));
    clock.after_present(102);
    CHECK(clock.begin(111));
    clock.after_present(115);  // a slow display has already consumed the budget
    CHECK(clock.begin(116));
}

// #1935 (18a): Scripted-clock inline campaign pacing trace — separates display timing from campaign
// advancement and proves: pause/resume, speed changes (1x vs fast-forward), capped (60 Hz), uncapped (<4 ms),
// minimized (16 ms), restored frames, and that ONLY a frame that polled may arm the next delay while
// intermediate draws leave the existing deadline intact.
void campaign_pacing_trace() {
    struct ScriptedCampaign {
        game::CampaignPollSchedule poll;
        sim::FrameSynchronizer fs;
        game::CampaignPacingTrace trace;
        uint64_t frame = 0;
        uint64_t sim_tick = 0;
        int32_t mode_frame = 0;
        uint32_t clock_ms = 1000;
        uint32_t timer_deadline_ms = 0;
        bool timer_armed = false;

        ScriptedCampaign() {
            fs.reset();
            fs.set_stopped(false);
            fs.select_active(false);  // galactic
            trace.set_enabled(true);
        }

        void reset_poll(bool paused, bool minimized, bool capped) {
            poll = {};
            timer_armed = false;
            timer_deadline_ms = 0;
            trace.on_reset(frame, clock_ms, paused, fs.fast(), minimized, capped);
        }

        void step_frame(uint32_t render_ms, uint32_t limiter_wait_ms, bool campaign_active, bool paused, bool minimized,
                        bool capped) {
            ++frame;
            fs.set_paused(paused);
            if (!campaign_active) {
                reset_poll(paused, minimized, capped);
                clock_ms += render_ms + limiter_wait_ms;
                trace.on_after_present(frame, clock_ms, 0);
                return;
            }
            const uint32_t poll_ms = clock_ms;
            if (timer_armed && poll_ms >= timer_deadline_ms) timer_armed = false;
            const bool polled = poll.begin(poll_ms, timer_armed);
            if (polled) timer_armed = false;
            const uint64_t before = sim_tick;
            bool ticked = false;
            if (polled && fs.pace(poll_ms)) {
                ticked = true;
                ++sim_tick;
                if (!paused) ++mode_frame;
            }
            trace.on_poll(frame, poll_ms, polled, ticked, before, sim_tick, mode_frame, paused, fs.fast(), minimized,
                          capped);
            clock_ms += render_ms + limiter_wait_ms;
            const uint32_t post_limiter_ms = clock_ms;
            const uint32_t armed = poll.after_present(post_limiter_ms);
            if (armed > 0) {
                timer_armed = true;
                timer_deadline_ms = post_limiter_ms + armed;
            }
            trace.on_after_present(frame, post_limiter_ms, armed);
        }
    };

    auto run_script = []() {
        ScriptedCampaign c;
        // 1. Uncapped (<4 ms) at 1x speed (33 ms period): 1 ms frames.
        // Only polling frames may arm a delay; intermediate draws leave deadline intact.
        for (int i = 0; i < 40; ++i) c.step_frame(1, 0, true, false, false, false);
        const uint64_t ticks_after_uncapped_1x = c.sim_tick;
        CHECK(ticks_after_uncapped_1x >= 2);
        // Verify invariant over every uncapped sample so far:
        // non-polled frames NEVER arm a delay, and next poll occurs at or after the armed deadline without slippage.
        uint32_t active_deadline = 0;
        bool has_deadline = false;
        size_t non_polled_count = 0, armed_count = 0;
        for (const game::CampaignPacingSample& s : c.trace.samples()) {
            if (!s.polled) {
                ++non_polled_count;
                CHECK(s.armed_delay_ms == 0 && !s.ticked);
                CHECK(s.sim_tick_after == s.sim_tick_before);
            } else {
                if (has_deadline) CHECK(s.poll_ms >= active_deadline);
                has_deadline = false;
                if (s.armed_delay_ms > 0) {
                    ++armed_count;
                    active_deadline = s.post_limiter_ms + s.armed_delay_ms;
                    has_deadline = true;
                }
            }
        }
        CHECK(non_polled_count > 10 && armed_count > 5);

        // 2. Pause & resume: while paused, sim_tick and mode_frame stay frozen.
        const uint64_t tick_at_pause = c.sim_tick;
        const int32_t mode_at_pause = c.mode_frame;
        for (int i = 0; i < 15; ++i) c.step_frame(2, 0, true, true, false, false);
        CHECK(c.sim_tick == tick_at_pause && c.mode_frame == mode_at_pause);
        // Pause gate reset (e.g. menu open -> non-campaign) then resume.
        c.step_frame(16, 0, false, true, false, true);
        CHECK(c.trace.samples().back().reset && c.trace.samples().back().armed_delay_ms == 0);
        for (int i = 0; i < 10; ++i) c.step_frame(16, 0, true, false, false, true);
        CHECK(c.sim_tick > tick_at_pause && c.mode_frame > mode_at_pause);

        // 3. Speed change: 1x (33 ms) vs fast-forward (8 ms) over identical 80 ms wall span at 60 Hz capped (16 ms frames).
        const uint64_t tick_1x_start = c.sim_tick;
        for (int i = 0; i < 5; ++i) c.step_frame(2, 14, true, false, false, true);  // 5 x 16 ms = 80 ms, capped
        const uint64_t ticks_1x = c.sim_tick - tick_1x_start;
        c.fs.set_fast(true);
        const uint64_t tick_ff_start = c.sim_tick;
        for (int i = 0; i < 20; ++i) c.step_frame(1, 3, true, false, false, false);  // 20 x 4 ms = 80 ms, uncapped fast-forward
        const uint64_t ticks_ff = c.sim_tick - tick_ff_start;
        CHECK(ticks_ff > ticks_1x);
        c.fs.set_fast(false);

        // 4. Minimized (16 ms frames) then restored (1 ms uncapped frames).
        const size_t before_min = c.trace.samples().size();
        for (int i = 0; i < 6; ++i) c.step_frame(16, 0, true, false, true, false);
        for (size_t i = before_min; i < c.trace.samples().size(); ++i) {
            CHECK(c.trace.samples()[i].minimized && c.trace.samples()[i].polled && c.trace.samples()[i].armed_delay_ms == 0);
        }
        const size_t before_restore = c.trace.samples().size();
        for (int i = 0; i < 12; ++i) c.step_frame(1, 0, true, false, false, false);
        bool saw_restored_intermediate = false;
        for (size_t i = before_restore; i < c.trace.samples().size(); ++i) {
            CHECK(!c.trace.samples()[i].minimized);
            if (!c.trace.samples()[i].polled) {
                saw_restored_intermediate = true;
                CHECK(c.trace.samples()[i].armed_delay_ms == 0);
            }
        }
        CHECK(saw_restored_intermediate);
        return c.trace;
    };

    // Determinism: two identical scripted runs produce bit-identical traces and digests.
    const game::CampaignPacingTrace t1 = run_script();
    const game::CampaignPacingTrace t2 = run_script();
    CHECK(t1.samples() == t2.samples());
    CHECK(t1.digest() == t2.digest() && t1.digest() != 0);
    // Disabled trace records nothing.
    game::CampaignPacingTrace disabled;
    disabled.on_poll(1, 10, true, true, 0, 1, 1, false, false, false, false);
    disabled.on_after_present(1, 12, 3);
    CHECK(disabled.samples().empty());
}


// #1937 (19a.2): Replay the exact same scripted clock from 18a campaign_pacing_trace() (capped 60 Hz,
// uncapped <4 ms, slow 50 ms, minimized 16 ms, restored 1 ms, pause/resume, speed change, and uint32 wrap)
// simultaneously through inline CampaignPollSchedule (18a) and CampaignPollChannel (19a), asserting 100%
// identical poll decisions, armed delays, tick numbers, and pacing trace digests.
void campaign_poll_channel_parity_with_inline_1937() {
    constexpr uint64_t kGen = 1;
    constexpr uint32_t kMode = 2;

    game::CampaignPollSchedule inline_poll;
    sim::FrameSynchronizer inline_fs;
    game::CampaignPacingTrace inline_trace;

    game::CampaignPollChannel chan(64);
    sim::FrameSynchronizer chan_fs;
    game::CampaignPacingTrace chan_trace;

    inline_fs.reset();
    inline_fs.set_stopped(false);
    inline_fs.select_active(false);
    inline_trace.set_enabled(true);

    chan.set_active_epoch(kGen, kMode);
    chan.enable_trace(true);
    chan_fs.reset();
    chan_fs.set_stopped(false);
    chan_fs.select_active(false);
    chan_trace.set_enabled(true);

    uint64_t frame = 0;
    uint64_t inline_tick = 0, chan_tick = 0;
    int32_t inline_mode = 0, chan_mode = 0;
    uint32_t clock_ms = 1000;
    uint32_t timer_deadline_ms = 0;
    bool timer_armed = false;
    uint32_t inline_prev_ms = 0;

    auto step_both = [&](uint32_t render_ms, uint32_t limiter_wait_ms, bool campaign_active, bool paused,
                         bool minimized, bool capped) {
        ++frame;
        inline_fs.set_paused(paused);
        chan_fs.set_paused(paused);
        if (!campaign_active) {
            inline_poll = {};
            timer_armed = false;
            timer_deadline_ms = 0;
            inline_prev_ms = 0;
            inline_trace.on_reset(frame, clock_ms, paused, inline_fs.fast(), minimized, capped);

            CHECK(chan.post_reset(kGen, kMode, frame, clock_ms));
            CHECK(!chan.drain_next_decision().should_tick);
            chan_trace.on_reset(frame, clock_ms, paused, chan_fs.fast(), minimized, capped);

            clock_ms += render_ms + limiter_wait_ms;
            inline_trace.on_after_present(frame, clock_ms, 0);
            chan_trace.on_after_present(frame, clock_ms, 0);
            return;
        }

        const uint32_t poll_ms = clock_ms;
        // Inline 18a schedule (matches CampaignPollSchedule + uint32 wrap clearing the timer).
        if (inline_prev_ms != 0 && poll_ms < inline_prev_ms) {
            inline_poll = {};
            timer_armed = false;
            timer_deadline_ms = 0;
            inline_prev_ms = 0;
        }
        if (timer_armed && poll_ms >= timer_deadline_ms) timer_armed = false;
        const bool in_polled = inline_poll.begin(poll_ms, timer_armed);
        if (in_polled) timer_armed = false;
        const uint64_t in_before = inline_tick;
        bool in_ticked = false;
        if (in_polled && inline_fs.pace(poll_ms)) {
            in_ticked = true;
            ++inline_tick;
            if (!paused) ++inline_mode;
        }
        inline_trace.on_poll(frame, poll_ms, in_polled, in_ticked, in_before, inline_tick, inline_mode, paused,
                             inline_fs.fast(), minimized, capped);

        // Channel 19a schedule.
        CHECK(chan.post_begin(kGen, kMode, frame, poll_ms));
        const game::PollDecision dec = chan.drain_next_decision();
        const bool ch_polled = dec.should_tick;
        const uint64_t ch_before = chan_tick;
        bool ch_ticked = false;
        if (ch_polled) {
            CHECK(dec.tick_now_ms == poll_ms && dec.frame_id == frame);
            if (chan_fs.pace(dec.tick_now_ms)) {
                ch_ticked = true;
                ++chan_tick;
                if (!paused) ++chan_mode;
            }
            chan.record_tick_outcome(frame, ch_ticked);
        }
        chan_trace.on_poll(frame, poll_ms, ch_polled, ch_ticked, ch_before, chan_tick, chan_mode, paused,
                           chan_fs.fast(), minimized, capped);

        clock_ms += render_ms + limiter_wait_ms;
        const uint32_t post_ms = clock_ms;

        const uint32_t in_armed = inline_poll.after_present(post_ms);
        if (in_polled) {
            inline_prev_ms = post_ms;
            if (in_armed > 0) {
                timer_armed = true;
                timer_deadline_ms = post_ms + in_armed;
            }
        }
        inline_trace.on_after_present(frame, post_ms, in_armed);

        CHECK(chan.post_after_present(kGen, kMode, frame, post_ms));
        CHECK(!chan.drain_next_decision().should_tick);
        const auto tr = chan.trace();
        CHECK(!tr.empty() && tr.back().frame_id == frame);
        const uint32_t ch_armed = tr.back().armed_delay_ms;
        chan_trace.on_after_present(frame, post_ms, ch_armed);

        CHECK(ch_polled == in_polled);
        CHECK(ch_armed == in_armed);
        CHECK(ch_ticked == in_ticked);
        CHECK(chan_tick == inline_tick);
        CHECK(chan_mode == inline_mode);
    };

    // 1. Uncapped (<4 ms) at 1x speed.
    for (int i = 0; i < 40; ++i) step_both(1, 0, true, false, false, false);
    // 2. Pause & resume + non-campaign reset.
    for (int i = 0; i < 15; ++i) step_both(2, 0, true, true, false, false);
    step_both(16, 0, false, true, false, true);
    for (int i = 0; i < 10; ++i) step_both(16, 0, true, false, false, true);
    // 3. Capped 60 Hz 1x vs uncapped fast-forward.
    for (int i = 0; i < 5; ++i) step_both(2, 14, true, false, false, true);
    inline_fs.set_fast(true);
    chan_fs.set_fast(true);
    for (int i = 0; i < 20; ++i) step_both(1, 3, true, false, false, false);
    inline_fs.set_fast(false);
    chan_fs.set_fast(false);
    // 4. Slow 50 ms frames, minimized 16 ms frames, restored 1 ms uncapped frames.
    for (int i = 0; i < 4; ++i) step_both(50, 0, true, false, false, false);
    for (int i = 0; i < 6; ++i) step_both(16, 0, true, false, true, false);
    for (int i = 0; i < 12; ++i) step_both(1, 0, true, false, false, false);
    // 5. uint32 timer wrap across 0xFFFFFFFA -> 0x00000004.
    step_both(0, 0, false, false, false, false);
    clock_ms = 0xFFFFFFFAu;
    step_both(2, 0, true, false, false, false);  // 0xFFFFFFFA -> 0xFFFFFFFC
    step_both(2, 0, true, false, false, false);  // 0xFFFFFFFC -> 0xFFFFFFFE (arms delay)
    step_both(6, 0, true, false, false, false);  // wraps to 0x00000004
    step_both(1, 0, true, false, false, false);  // 0x00000004 -> 0x00000005
    step_both(1, 0, true, false, false, false);  // 0x00000005 -> 0x00000006

    CHECK(inline_trace.samples() == chan_trace.samples());
    CHECK(inline_trace.digest() == chan_trace.digest());
    CHECK(chan.stats().timer_wraps >= 1);
    CHECK(chan_tick > 15);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_display_tests") {
    campaign_poll_timer();
    campaign_pacing_trace();
    campaign_poll_channel_parity_with_inline_1937();
    labels_and_index();
    collapse_rates();
    limiter_leaves_the_refresh_rate_to_vsync();
    real_modes();
    menu_profile_round_trip();
    profile_round_trip();
    view_rect();
    options_pages();
    profile_resolution_confirmation();
    detail_options();
    detail_mappings();
    options_round_trip();
    profiles_outside_ansi();  // #137 t01
    std::printf(g_fail ? "alamo_game_display_tests: %d FAILED\n" : "alamo_game_display_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
