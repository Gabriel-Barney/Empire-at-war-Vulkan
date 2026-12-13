#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "alamo/game/battle_cam.hpp"
#include "alamo/game/battle_transition.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/game/story_script.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/game/tactical_targeting.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/orders.hpp"

namespace alamo::game {

struct StoryScriptLoads {
    std::vector<size_t> cursor;    // per galactic plot set
    const void* tactical = nullptr;  // the tactical plot set the cursor below belongs to
    size_t tactical_cursor = 0;
};

struct BattleTally {
    uint32_t kills = 0, losses = 0;  // units destroyed by / of the local player (battle deaths)
};

struct HolocronChapter {
    std::string dialog, tag;
    int32_t chapter = -1;
    uint64_t id = 0;
};

struct ScreenLine {
    std::u32string text;
    ui::Rgba8 color;
    double at = 0.0;
};

struct HardPointRef {
    uint32_t ship = 0, index = 0;
    uint8_t kind = 0;
};

struct FlyTextRecord {
    Vec3 at{};
    uint32_t start = 0;
    std::u32string text;
};

struct BattlePresentation {
    TacticalTargeting targeting;
    std::optional<bool> battle_simplified;              // #468: the flag the battle view's colours were last set for
    ui::RadarEvents radar_events;
    uint64_t radar_fog_uploads = ~uint64_t{0};
    RadarFeed radar_feed;  // radar_feed.hpp: death / capture-point pings, story blips (host-side, read-only)
    std::vector<ui::RadarField> radar_fields;  // space battle's asteroid fields (painted into the radar picture)
    bool radar_fields_built = false, radar_fields_dirty = false;
    std::vector<uint8_t> radar_terrain;  // the land battle's passability picture (RGBA, 128 x 128, row 0 = south)
    bool radar_terrain_built = false;
    bool win_banner_set = false;
    size_t reserve_seen = 0;  // the local reinforcement pool's size last tick (CB_Flash_Count flash)
    std::map<int64_t, int32_t> capture_owner_seen;  // capture point -> owner last frame (radar event)
    std::u32string win_banner;
    ui::Rgba8 win_banner_color{};
    std::vector<uint32_t> autofire_seen;  // local objects already given their default autofire (sorted)
    uint32_t hover_ship = 0;
    std::vector<ui::HudHardPoint> hud_hardpoints;
    std::vector<HardPointRef> hud_hp_refs;
    std::map<uint64_t, double> hp_flash;
    uint32_t sell_object = 0;          // #477: the object whose tactical_sell button is open (0 = none)
    uint32_t palette_unit = 0;         // #296: the unit whose ability palette is open (0 = none)
    std::vector<FlyTextRecord> fly_texts;
    bool tsw_pressed = false;
    int32_t wing_last = -1;           // wing selected last and when (double press -> camera)
    double wing_last_s = -1.0e30;
    std::string intro_movie_line;
    bool interface_hidden = false;    // ToggleInterface key (byte 0x140b3069b)
    uint32_t tether_id = 0;           // CameraTether key (#430): the object the camera follows, 0 = none
    std::vector<uint32_t> follow_ids;
    SpaceFocusLatch space_focus_latch;
    bool focus_selection_requested = false;
};

struct SessionPresentation {
    BattlePresentation battle;
    StoryPresenter presenter;
    StoryPlayback playback;
    ui::OrderTranslator orders;
    uint64_t last_submit_frame = 0;
    // #295: the HUD init 0x3d3200 clears the Home key cache on a new game and on a load.
    uint32_t home_planet = 0;    // its cached planet (HUD +0xf80), a planet object id; 0 = not found yet
    // #428: retail never saves the Droid Log (0x9da90). [port] In-game loads clear it too.
    std::vector<std::u32string> droid_rows;  // Droid Log rows of the advisor lines shown in galactic mode
    std::vector<ui::Rgba8> droid_row_colors;  // their colours (Droid_Date_Color, the line's, Droid_Seperator_Color)
    bool planet_map_open = false;  // GALACTIC_DIALOGS §4: the FoC planet map (organiser's advanced_planetary button)
    uint32_t planet_map_planet = 0;  // the planet the map was opened for (another selection closes it)
    BattleTransition transition;
    uint32_t last_fleet_sel = 0;  // galactic: the fleet selection of the last frame (organiser planet)
    uint32_t selected_planet = 0;        // galactic planet selection (object id, 0 = none)
    // §2 mission holocron. The list itself is sim state (sim::StorySession::holocron, GALACTIC_DIALOGS §2.8); here the
    // presented adds (Story_Dialog events, oldest first; presentation log only), the loaded story dialog scripts and the
    // summary's selection (a record id, 0 = the first row) and rows (record ids); the b_story_arc_g flash.
    std::vector<HolocronChapter> holocron_chapters;
    uint64_t summary_entry = 0;
    std::vector<uint64_t> summary_rows;
    bool holocron_flash = false;     // b_story_arc_g flashes until the summary is opened
    bool story_summary_open = false; // IDD_STORY_SUMMARY_DIALOG open: ticks held (the summary's galactic pause, §2.2)
    // [port: Gabriel, 2026-11-13] a new campaign opens the mission holocron (story summary) by itself once its first
    // chapter is added (retail only flashes b_story_arc_g). Cleared when it opens or when no chapter came early on.
    HolocronAutoOpen summary_auto_open;
    // Screen-text lines (§2.1 transmission line, white; §3.1 auto-resolve result, red) [port: printed and kept until a ui
    // screen-text widget takes them].
    std::vector<ScreenLine> screen_lines;
    std::vector<ui::GalacticScreenText> screen_text;  // this frame's notices below the transmission column
    StoryDialogCache story_scripts;
    StoryScriptLoads story_loads;
    StoryUiFeed story_ui;
    uint32_t zoom_planet = 0;
    // #1022 (0x3d5050): the zoomed planet whose slot-0 fleets were last consolidated (0 = none, reset by a zoom out).
    uint32_t consolidated_zoom = 0;
    std::string battle_plots;  // the summary consumes STORY_MISSION_LOST after battle teardown
    const void* story_present_story = nullptr;  // the story session the presenter state belongs to
    bool campaign_over = false;
    BattleTally tally;
    std::vector<CampaignEndMovie> end_movies;
    int32_t prev_pop_used = 0;                  // population used at the last tick (pop-cap announcer)
    // (planet, queue) -> the queue head's start frame and remaining seconds last seen (build countdown speech)
    std::map<std::pair<uint32_t, uint32_t>, std::pair<int32_t, float>> countdown_speech_seen;
    double last_approach_s = -1e9;              // wall clock of the last enemy-approach announcement
    size_t corruption_speech_seen = 0;  // CampaignBattles::corruption_speech read position (reset per session)

    void end_battle() { battle = BattlePresentation{}; }
    void end_session() { *this = SessionPresentation{}; }
};

}  // namespace alamo::game
