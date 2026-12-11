// the host side of the story presentation rewards (legacy docs/re/STORY_PRESENTATION_REWARDS.md): what retail's reward
// dispatcher (0x456970) does to the local HUD / camera / input when a story event fires. Presentation only (rule 3):
// nothing here reads or writes sim state; the fired reward log is the input, the state below is what the host draws and
// obeys. The class is data-free and clock-free (`now` is the host's wall time in seconds), so its dispatch is covered by
// tests without a window.
//
//   Text         SCREEN_TEXT / MULTIMEDIA text lines (§1.1): channels HINT / SYSTEM / TASK / ALIEN_SPEECH, seconds (-1 =
//                persistent), P4 'remove' = delete every line with that text id, typewriter flag, colour override; Lua
//                Remove_All_Text. The Lua Game_Message is NOT a line: it joins the advisor hint queue (§1.5, §6.3).
//   Pointers     the arrow slots of FLASH_GUI / FLASH_PLANET_GUI / FLASH_FLEET_WITH_UNIT / FLASH_SPECIAL_ABILITY /
//                FLASH_PRODUCTION_CHOICE (ten slots, §3.2; the flash id is only a label, HIDE_TUTORIAL_CURSOR hides the first
//                slot with that label), the numeric 2D pointers of HIGHLIGHT_OBJECT / FLASH_TERRAIN, component flashes
//                (0.5 s x 3), object highlights (reward and Lua Highlight / Highlight_Small).
//   Locks        LOCK_CONTROLS, SCROLL_LOCK, LOCK_PLANET_SELECTION, ENABLE_OBJECTIVE_DISPLAY, SHOW_COMMAND_BAR (a hide
//                counter), START / STOP_CINEMATIC_MODE, DISABLE_MOVIES, DISABLE_RETREAT (by faction), the HIDE / SHOW slots.
//   Camera       POSITION_CAMERA / SCROLL_CAMERA / ZOOM_IN / ZOOM_OUT / SELECT_PLANET / PAUSE_*: queued commands the host's
//                camera code executes (take_camera_commands()).
//   Advisor      SET_ADVISOR (per game mode, §6.1), the hint queue and its show rules (§6.3), the periodic hint (§6.4).
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace alamo {
class ByteReader;
class ByteWriter;
}  // namespace alamo

namespace alamo::data {
struct GameConstants;
class GameDatabase;
class XmlNode;
}  // namespace alamo::data

namespace alamo::game {

struct StoryColor {
    uint8_t r = 255, g = 255, b = 255, a = 255;
    friend bool operator==(const StoryColor&, const StoryColor&) = default;
};

// SCREEN_TEXT P7 (§1.1). Subtitle = empty / unknown: shown only when the movie-subtitles option is on.
enum class StoryTextChannel : uint8_t { Subtitle, Hint, System, Task, AlienSpeech };

// mcx4 t14 (MCX4_T14_RE_ANSWERS "GameConstants.Text_Reveal_Rate", 0x31d750): the typewriter's characters per second,
// GameConstants Text_Reveal_Rate (+0x2b4 = the 0x140b15ab4 global; FoC 120). The host passes the loaded value.
inline constexpr double kTypewriterCharsPerSecond = 120.0;

struct StoryTextLine {
    std::string id;       // the text id (P1): removal compares ids, not displayed text
    std::u32string text;  // resolved
    StoryColor color;
    StoryTextChannel channel = StoryTextChannel::Subtitle;
    double start = 0.0;    // host time of the add
    double seconds = 5.0;  // lifetime from `start` (ignored when persistent)
    bool persistent = false;
    bool typewriter = true;
    // Characters revealed at `now` at `chars_per_second` (the whole text when not a typewriter line).
    size_t revealed(double now, double chars_per_second = kTypewriterCharsPerSecond) const;
};

// #1053 (the column's frame update 0x31d750 and line add 0x2dff30 [H]): the text column's geometry in canvas units (centre
// origin, +Y up). `corner_x` / `corner_y` = the canvas point of the screen's top-left pixel (HUD +0x10dc / +0x10e0, set by
// 0x304770 through 0x261a70(cam, 0, 0)); `units_per_px_*` = canvas units a pixel; `cinematic` = the cinematic camera runs
// (CinematicClass +0x34a: Lua Start_Cinematic_Camera, the battle cam; not the letterbox or Start_Cinematic_Mode).
// `back_width` / `line_height` = the tutorial_text_back / tutorial_text components' (512 / 11).
//   line i      x = corner + 5, centre y = corner - 10 - i * line height
//   plate       W = back width + 5, or the canvas width when `cinematic`; centre x = corner + W/2 + 3 px; centre y midway
//               between line 0's top and the last line's bottom; height = lines * line height + 4 px (no line: height 0)
//   wrap width  (int)back width - 9, or the canvas width - 9 when `cinematic`
// [port] retail snaps each line to the pixel grid (floor + 0.5) and wraps a line once when it is added; the port leaves the
// snapping to the text drawer and wraps every frame, so the wrap follows the camera state now.
struct StoryTextLayout {
    float left = 0.0f, first_y = 0.0f, line_step = 0.0f;
    float plate_cx = 0.0f, plate_cy = 0.0f, plate_w = 0.0f, plate_h = 0.0f;
    float wrap_width = 0.0f;
};
StoryTextLayout story_text_layout(float corner_x, float corner_y, float canvas_width, float units_per_px_x, float units_per_px_y,
                                  size_t lines, bool cinematic, float back_width = 512.0f, float line_height = 11.0f);
// #1105: the text column draws over the cinematic letterbox bars (retail capture retail-1056-kessel-intro-f6-no-save: the
// speaker's line across the top bar) whenever the bars are up (`letterbox_level` > 0), so the opaque top bar never hides
// it. [port] With a GUI dialog open (a menu over the cinematic) the column stays under the bars and the dialogs.
bool story_text_over_letterbox(float letterbox_level, bool gui_dialog_open);

// #1044 (docs/re/STORY_REWARDS_ANY_PLAYER.md [H]): whether the fired rewards of a plot set owned by `plot_player` are
// presented on this machine (text, pointers, locks, camera, advisor, speech and movies). Retail's trigger 0x455db0 and
// reward dispatch 0x456970 never compare the plot's player with the local one, and Load_Plots (0x28dbe0) loads a plot set
// for every active player whose faction has a story: so any loaded plot set's rewards show, an AI faction's included.
// (FoC's AI plot sets, Story_Plots_*_AI_Heroes*, fire only SPAWN_HERO / UNIQUE_UNIT / BUILDABLE_UNIT.)
bool story_plot_presented(int32_t plot_player);

// #1385: where the host starts reading a plot set's fired rewards when it first sees a story session. A new game
// presents everything the story fired before the host's first look: the opening events fire on the session's first
// story service, so Tutorial_One's welcome hint, cinematic mode and camera moves are already fired by then. A loaded
// save presented them before it was saved, so the host starts after them (replaying only the lasting ones when the save
// has no presenter state).
size_t story_first_reward(bool loaded_from_save, size_t fired_count);

// One of the ten tutorial arrow slots (§3.2).
struct StoryArrow {
    enum class Kind : uint8_t { Component, Planet, Fleet, Production, Ability, MapObject, Unit };  // Unit: FLASH_UNIT
    Kind kind = Kind::Component;
    std::string target;  // component name / planet type / unit type / ability / object type
    std::string region;  // FLASH_PLANET_GUI P2 / FLASH_UNIT P1 (upper case)
    int32_t sub = 0;     // FLASH_PLANET_GUI P3
    std::string label;   // the flash id (HIDE_TUTORIAL_CURSOR compares it, case-sensitive)
    uint8_t hud_mode = 0;
    bool has_pointer = true;  // FLASH_PLANET_GUI P5: an arrow as well as the flash (FLASH_GUI and the others always)
    friend bool operator==(const StoryArrow&, const StoryArrow&) = default;
};

// A numeric 2D pointer (HIGHLIGHT_OBJECT P3, FLASH_TERRAIN): at an object type's first instance or at a world position.
struct StoryPointer {
    int32_t id = -1;
    std::string object_type;  // empty for a terrain pointer
    float x = 0, y = 0, z = 0;
    bool terrain = false;
    double until = -1.0;  // host time; < 0 = persistent
    friend bool operator==(const StoryPointer&, const StoryPointer&) = default;
};

// A component flash (FLASH_GUI §3.1: 0.5 s per flash, 3 flashes).
struct StoryComponentFlash {
    std::string component;
    double start = 0.0, until = 0.0;
    friend bool operator==(const StoryComponentFlash&, const StoryComponentFlash&) = default;
};

// FLASH_PLANET / FLASH_OBJECT (§2.2: the object's colour flash) and FLASH_ADVANCED_MAP_OBJECT (§3.8): by object type.
struct StoryObjectFlash {
    std::string type_name;
    double start = 0.0, until = 0.0;
    friend bool operator==(const StoryObjectFlash&, const StoryObjectFlash&) = default;
};

// An object highlight: by object type name (HIGHLIGHT_OBJECT: the first instance) or by object id (Lua Highlight).
struct StoryHighlight {
    std::string type_name;  // reward form
    int32_t object = 0;     // Lua form (object id), 0 when by type
    bool small = false;     // Object_Highlight_Small (Lua Highlight_Small)
    float z_offset = 0.0f;
    friend bool operator==(const StoryHighlight&, const StoryHighlight&) = default;
};

struct StoryCameraCommand {
    enum class Kind : uint8_t { Position, Scroll, ZoomIn, ZoomOut, SelectPlanet, PauseGame, PauseGalactic, UnpauseGalactic };
    Kind kind = Kind::Position;
    std::string type;  // planet / object type (P1; empty = the event's own position)
    float ox = 0, oy = 0, oz = 0;  // POSITION_CAMERA / SCROLL_CAMERA P2 "x,y,z"
    friend bool operator==(const StoryCameraCommand&, const StoryCameraCommand&) = default;
};

// TUTORIAL_DIALOG (§4): IDD_TUTORIAL_DIALOG with the text and an optional Continue button (its click raises the story's
// generic trigger kContinueTutorial).
struct StoryTutorialDialog {
    std::string text_id;
    bool continue_button = false;
    friend bool operator==(const StoryTutorialDialog&, const StoryTutorialDialog&) = default;
};

// A queued advisor hint (§6.3).
struct StoryHint {
    std::u32string text;
    StoryColor color;
    enum class Sound : uint8_t { Message, Urgent, Hint } sound = Sound::Message;
};

// The hint on screen: shown for characters x Advisor_Hint_Duration seconds, then fades out in alpha steps of 8.
struct StoryShownHint {
    StoryHint hint;
    double start = 0.0, seconds = 0.0;
};

inline constexpr std::string_view kContinueTutorial = "Continue_Tutorial";
inline constexpr double kFlashSeconds = 0.5;               // §3.1
inline constexpr int kFlashCount = 3;
// limit: retail STORY_PRESENTATION_REWARDS §3.2 (10 slots, HUD +0x2288)
inline constexpr size_t kArrowSlots = 10;                  // §3.2
inline constexpr double kHintFadeSeconds = 0.5;

class StoryPresenter {
public:
    struct Hooks {
        std::function<std::u32string(std::string_view id)> text;       // localized text of an id ("" = missing)
        std::function<std::u32string(std::string_view type)> type_name;  // SCREEN_TEXT P3: the type's display name
    };
    struct Colors {  // GameConstants Hint_Text_Color / System_ / Task_ / Speech_Text_Color (§1.1)
        StoryColor hint{0, 193, 91, 255}, system{255, 24, 39, 255}, task{109, 247, 255, 255}, speech{255, 255, 255, 255};
    };
    struct Config {
        double advisor_hint_duration = 0.1;   // GameConstants Advisor_Hint_Duration, seconds per character
        double advisor_hint_interval = 300.0; // Advisor_Hint_Interval, seconds (ticks at kTicksPerSecond)
        uint32_t first_hint_tick = 90;        // §6.5: player +0x3e0 := 0x5a at mode start
        bool subtitles = true;                // IDC_USE_MOVIE_SUBTITLES
        double flash_duration = 0.4;          // GameConstants GUI_Flash_Duration (one flash; FLASH_* x 3)
    };
    static constexpr uint32_t kTicksPerSecond = 30;

    void set_hooks(Hooks h) { hooks_ = std::move(h); }
    void set_colors(const Colors& c) { colors_ = c; }
    Config& config() { return config_; }
    const Config& config() const { return config_; }

    // A new story / session: everything back to the defaults.
    void reset();

    // One fired reward (type upper case as in StoryFired; params[0] = Reward_Param1). `now` = host seconds, `mode` = the
    // game mode type of the plot (0 galactic, 1 space, 2 land; SET_ADVISOR's slot). Returns true when this class handles
    // the reward (the media rewards START_MOVIE / SPEECH playback stay with story_reward_media).
    bool on_reward(std::string_view type, const std::vector<std::string>& params, double now, uint8_t mode);
    // the reward names on_reward handles (upper case), in registration order. The game's coverage test checks the
    // Ui rows of the sim's story reward table against these and story_reward_media_handles (story_ui.hpp).
    static bool has_reward_handler(std::string_view name);
    static std::vector<std::string_view> reward_names();
    struct RewardCall {  // one on_reward call, as a handler sees it
        std::string_view type;  // upper case
        const std::vector<std::string>& p;
        double now = 0.0;
        uint8_t mode = 0;
    };
    struct RewardHandler {
        std::string_view name;
        void (*fn)(StoryPresenter& s, const RewardCall& c);
    };

    // Lua presentation calls (presentation.hpp).
    void remove_all_text();                                     // Remove_All_Text
    void game_message(std::string_view text_id);                // Game_Message: front of the hint queue, white
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "GameConstants.CB_Flash_Count", command-bar flash 0x2f5440 with duration -1): a
    // component flash run by count (`count` flashes of kFlashSeconds, no arrow), like FLASH_GUI's flash.
    void flash_component(std::string_view component, int32_t count, double now);
    // ui4 t11 (P4_SIM_SYSTEMS §2.7.1): the message callback 0x140b313c0 - an urgent advisor line (front of the queue, the
    // Urgent sound) in `color`.
    void urgent_message(std::u32string text, StoryColor color);
    // q6 t36 (legacy docs/re/Q6_T27_ELIM_END_TIMING.md "Probe answer"): a game text queued at the BACK of the hint queue (0x1402dd630 with
    // front = 0, the Message sound), such as the "planet changed hands" line of the owner setter 0x3fb040 (changed_hands_text).
    void queue_message(std::u32string text, StoryColor color);
    // ui4 t11 (HUD_GAPS §10.2): the Droid Log's IDC_HINTS_CHECK writes all three modes' advisor-hint flags.
    void set_advisor_all(bool on) { advisor_ = {on, on, on}; }
    bool any_advisor() const { return advisor_[0] || advisor_[1] || advisor_[2]; }
    void lua_highlight(int32_t object, bool on, bool small, float z_offset);  // GameObjectWrapper.Highlight(_Small)

    // Per frame: expires lines, pointers and flashes; shows the next hint when no text is up (hint_up) and `hints_blocked`
    // is false (retail: no Bink movie open, no advanced map, no cinematic mode). q6 t36 (Q6_T27 "Probe answer" 3 [H]): the
    // next queued text starts as soon as the one on screen has had its characters x Advisor_Hint_Duration seconds; the
    // fade-out is not waited for (only the last text of a run is drawn fading).
    void update(double now, bool hints_blocked);
    // A hint text is up at `now` (retail GUI +0x26b2): shown and its display time not over. While it is up the HUD keeps the
    // looping Light_Loop movie open and the campaign end screen waits (Q6_T27 §2 / §3).
    bool hint_up(double now) const { return hint_shown_ && now < shown_.start + shown_.seconds; }

    // §6.4 periodic hint: call once per tick of the local human's mode; `hints` = that mode's faction hint ids.
    // Returns true when a hint was queued (at the back, the Hint sound).
    bool tick_advisor(uint8_t mode, uint32_t tick, const std::vector<std::string>& hints);
    // COMMANDBAR_MOVIE / MULTIMEDIA's head (6.2): the hint text on screen goes first, unless the movie is "Light_Loop".
    void clear_shown_hint(std::string_view movie);
    // A battle ends: a LOCK_CONTROLS it left on does not follow the player to the map (no unlock was found in retail for
    // the shipped tactical plots that lock and end; 5.1's save / restore routine is unidentified) [port].
    void unlock_controls() { controls_locked_ = false; }
    uint32_t next_hint_index(uint8_t mode) const { return mode < 3 ? hint_index_[mode] : 0; }
    void begin_mode(uint8_t mode);  // the mode started: the first hint is due config().first_hint_tick ticks later
    // #149: the advisor-hint clock, kept here so a save carries it (presenter save v3) and a load continues the hint
    // schedule instead of starting each mode again: the mode last stepped (255 none) and its tick, and the galactic mode's
    // seconds on the map and whether it began.
    struct AdvisorClock {
        uint8_t mode = 255;
        uint32_t last_tick = 0;
        double galactic_seconds = 0.0;
        bool galactic_started = false;
    };
    const AdvisorClock& advisor_clock() const { return advisor_clock_; }
    // One host frame of the local human's mode (0 galactic, 1 space, 2 land, 255 none): returns the mode's tick for
    // tick_advisor. A battle's tick is its frame (`battle_tick`); its mode begins (begin_mode) when the mode changes or the
    // frame goes back (a new battle). The galactic mode begins once per campaign and counts the seconds spent on the map
    // [port: retail's galactic tick]; #149: not while the session is paused, so a paused save / load / save is identical.
    uint32_t advisor_step(uint8_t mode, uint32_t battle_tick, double dt_seconds, bool paused);

    // ---- state the host draws / obeys ----
    const std::vector<StoryTextLine>& lines(double now) const;  // not expired
    const std::vector<StoryTextLine>& lines() const { return lines_; }
    const std::vector<StoryArrow>& arrows() const { return arrows_; }
    const std::vector<StoryPointer>& pointers() const { return pointers_; }
    const std::vector<StoryComponentFlash>& flashes() const { return flashes_; }
    const std::vector<StoryHighlight>& highlights() const { return highlights_; }
    const std::vector<StoryObjectFlash>& object_flashes() const { return object_flashes_; }
    const std::vector<StoryObjectFlash>& map_flashes() const { return map_flashes_; }
    bool component_flashing(std::string_view component, double now) const;
    // The hint on screen (nullptr: none) and its alpha at `now`: fades in over kHintFadeSeconds, holds, fades out
    // [port] retail steps the alpha by 8 per GUI update, about half a second at 60 fps.
    const StoryShownHint* shown_hint() const { return hint_shown_ ? &shown_ : nullptr; }
    uint8_t hint_alpha(double now) const;
    size_t hint_queue_size() const { return hint_queue_.size(); }
    bool controls_locked() const { return controls_locked_; }
    bool scroll_locked() const { return scroll_locked_; }
    bool planet_selection_locked() const { return planet_selection_locked_; }
    bool objectives_shown() const { return objectives_shown_; }
    // 5.5: ENABLE_OBJECTIVE_DISPLAY writes the byte the objectives key (S) toggles: the host applies the reward's value to that
    // one flag, once (so the key can undo it and it can undo the key).
    std::optional<bool> take_objective_display() { return std::exchange(objective_event_, std::nullopt); }
    bool command_bar_hidden() const { return command_bar_hide_ > 0; }
    bool cinematic_mode() const { return cinematic_mode_; }
    bool movies_disabled() const { return movies_disabled_; }
    bool retry_dialog_used() const { return retry_dialog_; }
    bool retry_dialog_requested() const { return retry_requested_; }
    // 1.1: a HINT-channel text line plays the SFX event "GUI_Text_Hint_SFX" when it is added: how many since the last call.
    uint32_t take_text_hint_sounds() { return std::exchange(text_hint_sounds_, 0u); }
    bool take_retry_request() { return std::exchange(retry_requested_, false); }  // ACTIVATE_RETRY_DIALOG reward: show it once
    bool hide_cursor_on_click() const { return hide_cursor_on_click_; }
    bool hide_autoresolve() const { return hide_autoresolve_; }
    bool advisor_enabled(uint8_t mode) const { return mode < 3 && advisor_[mode]; }
    bool retreat_disabled(std::string_view faction) const;  // DISABLE_RETREAT: that faction cannot retreat
    // ENABLE_GALACTIC_CORRUPTION_HOLOGRAM (planet type name, flag): the planet's corruption success / failure talking head
    // and line play (game::ExternalHologram). #331: on unless the story turned it off [H for the gate, M for the default].
    bool corruption_hologram(std::string_view planet) const;
    // SHOW_*_SLOT / SHOW_SPECIAL_SLOT: the slot (RAID, SMUGGLE, STEAL, BLACK_MARKET, SABOTAGE, CORRUPTION, ...) is forced
    // visible on that planet (§5.7).
    bool slot_forced(std::string_view planet, std::string_view slot) const;
    std::vector<StoryCameraCommand> take_camera_commands();
    std::vector<StoryTutorialDialog> take_dialogs();
    std::vector<std::string> take_forced_clicks();  // FORCE_CLICK_GUI: the components to click, in order
    bool hint_started() { return std::exchange(hint_started_, false); }  // a hint was shown since the last call (sound cue)
    // The count of rewards handled / ignored since reset (tests, probes).
    uint64_t handled() const { return handled_; }

    // the presenter's own save, carried in GameSession's "game" chunk (v2). Everything the queries above return is
    // written (the hooks, colours and config are set up from the game data again and are not). Host times are written relative
    // to `now` and read back relative to the loading host's `now`; a time nothing reads (the start of a hint that is not
    // shown) is written as 0, so an idle presenter's save / load / save is byte-identical at any clocks (#149). read() rejects a version other than the current
    // one (a "save" warning) or a short / corrupt blob and then leaves the presenter as it was.
    void write(ByteWriter& w, double now) const;
    bool read(ByteReader& r, double now);
    // A save without presenter state (game chunk v1): the rewards whose state lasts (locks, switches, the per-faction /
    // per-planet sets) are fed again in firing order; text, pointers, flashes, camera moves and queued dialogs are not [port].
    static bool is_lasting_reward(std::string_view type);

private:
    static std::span<const RewardHandler> reward_handlers();
    void add_text(std::string_view type, const std::vector<std::string>& p, double now);
    void add_arrow(StoryArrow a);
    void add_flash_arrow(StoryArrow::Kind kind, const RewardCall& c);
    void push_camera(StoryCameraCommand::Kind kind, const std::vector<std::string>& p);
    void force_slot(const RewardCall& c, std::string_view slot, bool show);
    // A FLASH_GUI (component) / FLASH_PLANET_GUI (planet) flash of `seconds`, or held while DUAL_FLASH is armed (§2.5).
    void flash_or_hold(bool planet, std::string target, double now, double seconds);
    std::u32string resolve(std::string_view id) const;

    Hooks hooks_;
    Colors colors_;
    Config config_;
    std::vector<StoryTextLine> lines_;
    std::vector<StoryArrow> arrows_;
    std::vector<StoryPointer> pointers_;
    std::vector<StoryComponentFlash> flashes_;
    std::vector<StoryHighlight> highlights_;
    std::vector<StoryObjectFlash> object_flashes_, map_flashes_;
    std::vector<std::string> forced_clicks_;
    bool hint_started_ = false;
    std::vector<StoryCameraCommand> camera_;
    std::vector<StoryTutorialDialog> dialogs_;
    std::vector<StoryHint> hint_queue_;
    bool hint_shown_ = false;
    StoryShownHint shown_;
    bool controls_locked_ = false, scroll_locked_ = false, planet_selection_locked_ = false, objectives_shown_ = true;
    int command_bar_hide_ = 0;
    uint32_t text_hint_sounds_ = 0;
    std::optional<bool> objective_event_;
    bool cinematic_mode_ = false, movies_disabled_ = false, retry_dialog_ = false, retry_requested_ = false;
    bool hide_cursor_on_click_ = false, hide_autoresolve_ = false;
    std::array<bool, 3> advisor_{true, true, true};  // [port] default on: the retail default was not read
    std::array<uint32_t, 3> next_hint_{90, 90, 90};
    std::array<uint32_t, 3> hint_index_{0, 0, 0};
    AdvisorClock advisor_clock_;  // #149: saved (presenter save v3)
    std::set<std::string> retreat_off_, hologram_;  // upper case
    std::set<std::string> slots_;                    // "PLANET|SLOT" upper case
    mutable std::vector<StoryTextLine> live_;
    uint64_t handled_ = 0;
    // DUAL_FLASH (§2.5): armed by the reward, holds up to two flashes; saved (presenter save v2).
    struct DualHeld {
        bool planet = false;
        std::string target;
    };
    struct DualFlash {
        bool armed = false;
        double time = 0.0, rate = 0.0;
        std::vector<DualHeld> held;
    } dual_;
};

// ---- data readers (legacy docs/re/STORY_PRESENTATION_REWARDS.md 6.4) ----
// A comma / whitespace separated id list ("A, B C" -> A, B, C).
std::vector<std::string> split_story_ids(std::string_view list);
// GameConstants Advisor_Hint_Interval (seconds, shipped 300) and Advisor_Hint_Duration (seconds per character, shipped 0.1).
void load_story_advisor_config(const data::GameConstants& gc, StoryPresenter::Config& out);
// mcx4 t14 / t15 (STORY_PRESENTATION_REWARDS §1.1): Hint_Text_Color / System_ / Task_ / Speech_Text_Color ("r g b", alpha
// 255) from the <GameConstants> root; a value with fewer than three numbers keeps the default.
void load_story_colors(const data::XmlNode& game_constants_root, StoryPresenter::Colors& out);
// The faction's hint text ids for a game mode (0 galactic, 1 space, 2 land): Galactic_ / Space_ / Land_Advisor_Hints.
std::vector<std::string> faction_advisor_hints(const data::GameDatabase& db, std::string_view faction, uint8_t mode);
// q6 t36 (owner setter 0x3fb040 tail, Q6_T27 §1): TEXT_PLANET_CHANGED_HANDS ("%ls: Control changed from %ls to %ls") or,
// with `bonus`, TEXT_PLANET_CHANGED_HANDS_BONUS (".. Credit bonus: %d") filled by the original's wide printf: %ls / %s / %S
// take planet, old owner, new owner in that order, %d the bonus, "%%" is "%"; a conversion with no argument left prints
// nothing and any other one stays as written.
std::u32string changed_hands_text(std::u32string_view format, std::u32string_view planet, std::u32string_view from,
                                  std::u32string_view to, std::optional<int32_t> bonus);
// The line's colour (0x1401f93e0(255, 24, 39, 255)).
inline constexpr StoryColor kChangedHandsColor{255, 24, 39, 255};

// #1528: campaign-start Mission Holocron auto-open state machine.
// Arms on a new campaign, triggers once the first chapter arrives and controls/dialogs are clear,
// and expires only after kMaxUnlockedFrames (300) *unlocked* sim frames pass without a chapter
// so long setup sequences that hold LOCK_CONTROLS (such as Thrawn's Revenge's ~358-frame setup
// and 8 s welcome dialog delay) do not burn the auto-open window before controls unlock.
struct HolocronAutoOpen {
    static constexpr uint32_t kMaxUnlockedFrames = 300;  // limit: guard (10 s unlocked campaign-start auto-open window)
    bool armed = false;
    uint32_t unlocked_frames = 0;
    uint64_t last_sim_frame = 0;
    bool have_frame = false;

    void arm() {
        armed = true;
        unlocked_frames = 0;
        last_sim_frame = 0;
        have_frame = false;
    }
    void disarm() {
        armed = false;
        unlocked_frames = 0;
        have_frame = false;
    }
    bool step(uint64_t sim_frame, bool has_chapter, bool blocked);
};

}  // namespace alamo::game
