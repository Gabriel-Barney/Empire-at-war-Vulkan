#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "alamo/game/camera_playback.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/live_session_host.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/game/story_feedback.hpp"
#include "alamo/game/battle_audio_batch.hpp"
#include "alamo/game/battle_audio_capture.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/game/battle_transition.hpp"
#include "alamo/game/galactic_panels.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/info_state.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/game/story_script.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/game/tactical_hud_state.hpp"
#include "alamo/game/tactical_targeting.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/orders.hpp"

namespace alamo::game {

// The smoke report covers the entire run, across session and battle resets.
struct RunTotals {
    GalacticHudTotals galactic;
    TacticalHudTotals tactical;
    uint64_t battles = 0;
    uint64_t gui_calls_applied = 0, refused = 0, fast_toggles = 0;
    uint64_t choices = 0, auto_resolves = 0, auto_results = 0, retry_boxes = 0;
    uint64_t story_dialogs = 0, holocron_updates = 0, story_cues = 0, story_ui_sent = 0;
    uint64_t reward_movies = 0, reward_speeches = 0;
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

struct BattlePresentation {
    enum class Start { Inline, Dedicated, Benchmark, ReducedBenchmark, Attract };
    struct View {
        std::function<bool()> open;
        std::function<void()> reset_history, camera, colors, preload, radar, audio;
        std::function<bool()> capture;
        std::function<void()> stop;
    };

    void reset_streams() {
        audio_stream = std::make_unique<OrderedBattleAudioStream>(512);
        audio_cursor.reset();
        notice_stream = std::make_unique<OrderedBattleNoticeStream>(512);
        notice_cursor.reset();
    }

    // The first capture borrows the view's type table. Apply the palette before
    // publishing it, including on re-entry with the same simplified-colour setting.
    bool enter_view(Start kind, const View& view) {
        if (!view.open()) return false;
        view.reset_history();
        view.camera();
        battle_simplified.reset();
        view.colors();
        if (kind != Start::Attract && kind != Start::ReducedBenchmark) view.preload();
        if (kind != Start::Attract) view.radar();
        if (kind != Start::ReducedBenchmark) view.audio();
        if (view.capture()) return true;
        leave_view(view.stop);
        return false;
    }

    void leave_view(const std::function<void()>& stop) {
        stop();
        battle_simplified.reset();
    }

    TacticalHudState hud;
    TacticalTargeting targeting;
    ui::WorldPickTests pick_tests;  // callbacks over the current battle (#804)
    std::optional<bool> battle_simplified;              // #468: the flag the battle view's colours were last set for
    BattleObservers observers;
    BattleAudioCapture audio_capture;  // inline play's; a dedicated session's is with its owner
    std::unique_ptr<OrderedBattleAudioStream> audio_stream = std::make_unique<OrderedBattleAudioStream>();
    BattleAudioCursor audio_cursor;
    std::unique_ptr<OrderedBattleNoticeStream> notice_stream = std::make_unique<OrderedBattleNoticeStream>();
    BattleNoticeCursor notice_cursor;
    // #2235 / #2245: a battle of the dedicated sim thread whose view starts once its load screen is up
    // (App::start_battle_view). The owner holds its first tick until the battle is shown.
    struct DedicatedStart {
        std::shared_ptr<const void> info;  // the app's BattleView::StartInfo
        std::function<bool(LiveSessionHost&, std::string* err)> attach;
    };
    std::optional<DedicatedStart> dedicated_start;
    BattleRadar radar;
    std::u32string win_banner;  // mcx4 t14 (0x365150): from victory declaration until battle end
    ui::Rgba8 win_banner_color{};
    std::vector<uint32_t> autofire_seen;  // local objects already given their default autofire (sorted)
    uint64_t autofire_stamp = 0;          // ObjectStore::stamp() when autofire_seen was last checked
    uint64_t observers_change_frame = ~uint64_t{0};  // TacticalMode::frame() when capture_changes last ran
    std::optional<uint64_t> bombard_tick;            // the last tick the bombardment lights stepped
    uint64_t overlay_radar_tick = ~uint64_t{0};      // #1934: last published overlay/radar batch tick consumed
    std::shared_ptr<PreviewQueryChannel> preview_channel = std::make_shared<PreviewQueryChannel>();  // #1934
    struct SpaceWeaponCache {
        uint64_t frame = ~uint64_t{0};
        int32_t player = -2;
        bool skip_stations = false;
        objects::ObjectId id = objects::kNoObjectId;
        int32_t icon = -1;
        float readiness = 0.0f;
        int32_t pointer = 0;
        bool station = false;
    };
    mutable SpaceWeaponCache space_weapon_cache;
    struct HoverPickCache {
        uint64_t frame = ~uint64_t{0};
        int32_t mx = -1, my = -1;
        Vec3 eye{};
        Vec3 look{};
        uint32_t hover = 0;
    };
    HoverPickCache hover_cache;
    bool tsw_pressed = false;
    BattleCamera camera;
    Encyclopedia encyclopedia;
    BattleObservers::Intro intro;  // picked, not said yet
    std::string intro_movie_line;
    bool interface_hidden = false;    // ToggleInterface key (byte 0x140b3069b)
};

struct SessionPresentation {
    SessionPresentation() = default;
    SessionPresentation(SessionPresentation&&) = default;
    SessionPresentation& operator=(SessionPresentation&&) = default;
    ~SessionPresentation() { live_sim.reset(); }

    // #1931/#1932: type-erased LiveSessionHost (keeps App member count at cap). #2042: its SimOwner polls media_gate_ptr
    // and writes battle.audio_stream / notice_stream through raw pointers until it is joined, so it goes before them: the
    // destructor resets it, and as the first member it is what a move-assignment replaces first (#2077).
    std::shared_ptr<void> live_sim;
    GalacticPanels panels;
    Holocron holocron;
    bool summary_completed = false;
    Encyclopedia encyclopedia;
    BattlePresentation battle;
    StoryPresenter presenter;
    StoryPlayback playback;
    ui::OrderTranslator orders;
    AdmissionHost admission;  // #1915 (06): correlated command/control admission & selection reconciliation
    std::unique_ptr<StoryFeedbackRouter> story_feedback_ptr = std::make_unique<StoryFeedbackRouter>();  // #1926 (13a)
    std::unique_ptr<MediaGateFence> media_gate_ptr = std::make_unique<MediaGateFence>();                // #1927 (13b)
    StoryFeedbackRouter& story_feedback() {
        if (!story_feedback_ptr) story_feedback_ptr = std::make_unique<StoryFeedbackRouter>();
        return *story_feedback_ptr;
    }
    MediaGateFence& media_gate() {
        if (!media_gate_ptr) media_gate_ptr = std::make_unique<MediaGateFence>();
        return *media_gate_ptr;
    }
    uint64_t last_submit_frame = 0;
    // #295: the HUD init 0x3d3200 clears the Home key cache on a new game and on a load.
    uint32_t home_planet = 0;    // its cached planet (HUD +0xf80), a planet object id; 0 = not found yet
    // #428: retail never saves the Droid Log (0x9da90). [port] In-game loads clear it too.
    std::vector<std::u32string> droid_rows;  // Droid Log rows of the advisor lines shown in galactic mode
    std::vector<ui::Rgba8> droid_row_colors;  // their colours (Droid_Date_Color, the line's, Droid_Seperator_Color)
    bool planet_map_open = false;  // GALACTIC_DIALOGS §4: the FoC planet map (organiser's advanced_planetary button)
    uint32_t planet_map_planet = 0;  // the planet the map was opened for (another selection closes it)
    BattleTransition transition;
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
    StoryCapture story_capture;
    StoryUiFeed story_ui;
    uint32_t zoom_planet = 0;
    // #1022 (0x3d5050): the zoomed planet whose slot-0 fleets were last consolidated (0 = none, reset by a zoom out).
    uint32_t consolidated_zoom = 0;
    std::string battle_plots;  // the summary consumes STORY_MISSION_LOST after battle teardown
    struct LiveStoryBuffer {
        LiveStoryState state;
        LiveStoryBatch batch;
        PendingLiveControls pending;  // #2061: pause / fast-forward requests the owner has not reported yet
    } live_story;
    const void* story_present_story = nullptr;  // the story session the presenter state belongs to
    bool campaign_over = false;
    BattleTally tally;
    std::vector<CampaignEndMovie> end_movies;
    int32_t prev_pop_used = 0;                  // population used at the last tick (pop-cap announcer)
    // (planet, queue) -> the queue head's start frame and remaining seconds last seen (build countdown speech)
    std::map<std::pair<uint32_t, uint32_t>, std::pair<int32_t, float>> countdown_speech_seen;
    double last_approach_s = -1e9;              // wall clock of the last enemy-approach announcement
    size_t corruption_speech_seen = 0;  // CampaignBattles::corruption_speech read position (reset per session)

    void set_tooltip_config(const ui::TooltipConfig& config) {
        encyclopedia.panel.set_config(config);
        battle.encyclopedia.panel.set_config(config);
        for (auto* p : panels.all()) p->set_tooltip_config(config);
    }

    // #2042: a running dedicated SimOwner keeps the battle streams it writes (the next battle's cursors start over).
    void end_battle() {
        auto audio = std::move(battle.audio_stream);
        auto notice = std::move(battle.notice_stream);
        battle = BattlePresentation{};
        if (live_sim) {
            battle.audio_stream = std::move(audio);
            battle.notice_stream = std::move(notice);
        }
    }
    // The fresh state is built on the heap: as a temporary it would put about 18 KB on the caller's stack (tools/analyze.py's limit is 16 KB).
    void end_session() { *this = std::move(*std::make_unique<SessionPresentation>()); }
};

inline auto& active_encyclopedia(auto& session, bool in_battle) {
    return in_battle ? session.battle.encyclopedia : session.encyclopedia;
}

}  // namespace alamo::game
