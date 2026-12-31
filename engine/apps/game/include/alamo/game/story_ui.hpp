// L1/S4 wave 1 host side: the local player's UI actions -> sim::StorySession::notify_ui (STORY_SELECT_UNIT,
// SELECT_PLANET, ZOOM_INTO / ZOOM_OUT_PLANET, CLICK_GUI, SPEECH_DONE, MOVIE_DONE, GENERIC, MISSION_LOST, OPEN_CORRUPTION).
//   StoryUiFeed     data-free: turns one frame's observed galactic UI state (selection, selected planet, camera zoom,
//                   open corruption panel) into notifications on the transitions, plus the one-shot events the host
//                   reports (GUI click, speech / movie end, battle-end screen closed, mission lost). Presentation only.
//   story_ui_event  [port] a notification as a port-only command (PortExtension subtype kStoryUiSubtype): the original
//                   dispatches these synchronously from the UI (legacy docs/re/STORY.md 4.1), but a fired story event changes the
//                   hashed story state, so the port sends them through the command stream (recorded, replayed, applied
//                   at the command phase by GameSession::port_event -> notify_ui with the issuing player). Payload: kind
//                   u8 (bit 7 kStoryUiTacticalBit = StoryUiNotification::tactical; recordings made before the flag never
//                   set it), object u32 little endian, then the name bytes (at most kStoryUiMaxName).
// Battle screen (tactical: the sim routes these to the attached tactical plot set, header of story_session.hpp):
//   SelectUnit       observe_battle(): the same newly-selected rule on the battle store's ids (its own last selection;
//                    a set_battle change forgets it). The first observation after set_battle(true) raises nothing: the
//                    selection carried over the tactical push (galactic ids) is not a battle selection [port].
//   ClickGui / SpeechDone  raised while set_battle(true) carry `tactical` (MovieDone / Generic / MissionLost never do).
// Story reward media (story_reward_media): what the host plays for a fired story event's reward - START_MOVIE
//   (Reward_Param1 = Movies.xml name: the full-screen movie slot, whose end raises MOVIE_DONE) and MULTIMEDIA
//   (Reward_Param8 = speech event: GameAudioHost::speech, whose end raises SPEECH_DONE).
// Transition rules (StoryUiFeed::observe, galactic screen only; [inferred] the original's dispatch points are not
// specified beyond the event types):
//   SelectUnit       every object id that is in the selection now and was not in the last observed one, ascending
//                    id (re-selecting the same set raises nothing; a changed set raises the new members only).
//   SelectPlanet     the selected planet changed to a non-zero planet.
//   ZoomIntoPlanet   the camera became zoomed, or stayed zoomed onto another planet: object = the zoom planet (else
//                    the selected planet).
//   ZoomOutPlanet    the camera stopped being zoomed: object = the planet it was zoomed onto.
//   OpenCorruption   the corruption panel opened (or switched planet): object = its planet.
// story t13 / #998 (LINK_TACTICAL presentation, BT §2.9.1 P10 / P11; sim state CampaignMissions::linked_presentation;
// docs/re/LINKED_BATTLE_START_OVERLAY.md):
//   battle_start_overlay  what a story-linked battle opens with on the story overlay 0x140a28c10 (the fade and bars the
//                    scripts drive, App::story_fade_ / story_box_). 0x28f590 hands P10 to overlay +0xf and P11 to +0xe;
//                    the overlay update 0x44bc90 turns +0xf into Fade_On (0x44cad0: full black, until the script fades in)
//                    and +0xe into Letter_Box_On (0x44cc20: the bars fully in, the HUD hidden) once the mode's pre-start
//                    hold ends [H] (the port: when the battle screen comes up). P11 is also the cinematic input-block byte
//                    0x140a28c91 (Lock_Controls, legacy docs/re/UI.md §1.3 / §4). Loading the [AutoSave] (0x52d10)
//                    re-applies the saved GMM+0x34 (= P10) to all three; any other load re-applies none (the saved overlay
//                    comes back with the game, #1014). [M] P10 with P9 != 1 also sets 0x140b27ee0 = 0 / ee4 = 6 and
//                    overlay +0x10 (a camera request), and P10 off sets overlay +0x83 (a 1 s fade-in from black): not
//                    ported.
//   LinkedBattleOverlay  the P11 input block: the world gets no mouse input and the selection circles are hidden. [port][L]
//                    the hand-over: Lock_Controls / Start_ or End_Cinematic_Mode / _Camera ends the input hold, after which
//                    the block follows the scripts' own lock (Lock_Controls on, cinematic camera or mode on). The hold
//                    also ends kHandOverFrames battle frames after the start, so a battle whose script never takes over
//                    is not left without input.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/port_subtypes.hpp"
#include "alamo/sim/story_ui_types.hpp"

namespace alamo::game {

inline constexpr uint16_t kStoryUiSubtype = commands::port_subtype::kStoryUi;  // "SU"
// limit: guard story UI wire: name bytes (truncated)
inline constexpr size_t kStoryUiMaxName = 255;
inline constexpr uint8_t kStoryUiTacticalBit = 0x80;
commands::EventData story_ui_event(const sim::StoryUiNotification& n);
// False when `ev` is not a well-formed story UI event (n.player is left at -1: the issuer fills it).
bool read_story_ui_event(const commands::EventData& ev, sim::StoryUiNotification& n);
// bkc1 t01 (BKC1_RE_ANSWERS Q1): the local player's Esc during a story cinematic camera as a port-only command (no
// payload). Retail calls Story_Handle_Esc from the message pump between ticks; the port records the key and applies it at
// the next command phase (GameSession::port_event -> sim::StorySession::handle_esc), so replays repeat it.
inline constexpr uint16_t kStoryEscSubtype = sim::kStoryEscSubtype;  // "SE"
commands::EventData story_esc_event();

// A presentation cue of a fired story reward (story_reward_media).
struct StoryMediaCue {
    // Movie = full-screen START_MOVIE; AdvisorMovie = MULTIMEDIA's *_Loop talking head; AdvisorStop = STOP_COMMANDBAR_MOVIE;
    // Sfx = the SFX reward's event (STORY_REWARDS_GALACTIC §1.22: played through the SFX manager, 2D).
    enum class Kind : uint8_t { Movie, Speech, AdvisorMovie, AdvisorStop, Sfx };
    Kind kind = Kind::Movie;
    std::string name;
    bool loop = false;  // AdvisorMovie: COMMANDBAR_MOVIE P2 / MULTIMEDIA P10 != 0 (legacy docs/re/STORY_PRESENTATION_REWARDS.md 1.3, 6.2); else it plays once
};
// Appends the cues of one fired reward (type upper-case as in StoryFired; params[0] = Reward_Param1): START_MOVIE (P1), SPEECH (P1),
// MULTIMEDIA (P8 speech, P9 talking head with the P10 loop flag), COMMANDBAR_MOVIE (P1 head, P2 loop), STOP_COMMANDBAR_MOVIE,
// SFX (P1).
void story_reward_media(std::string_view reward_type, const std::vector<std::string>& params, std::vector<StoryMediaCue>& out);
// story_reward_media has a handler registered for `reward_type` (upper case); the media rewards in registration order.
bool story_reward_media_handles(std::string_view reward_type);
std::vector<std::string_view> story_reward_media_names();

// One frame of the galactic UI as the story sees it (object ids of the galactic store, 0 = none).
struct StoryUiView {
    std::vector<uint32_t> selection;  // selected objects (any order; 0 entries ignored)
    uint32_t planet = 0;              // selected planet
    bool zoomed = false;              // the galactic camera is zoomed onto a planet (GalacticCamera::zoomed)
    uint32_t zoom_planet = 0;         // the planet the camera zoomed onto (0 = unknown: `planet`)
    uint32_t corruption_planet = 0;   // the open corruption panel's planet (0 = closed)
    uint32_t special_kind = 0;        // the open special dialog's SpecialAbility kind (0 = none)
    uint8_t drag = 0;                 // galactic HUD drag in progress: 1 fleet / unit, 2 land force, 0 none
};

class StoryUiFeed {
public:
    // Forgets the observed state (a new session): the next observe() compares with an empty view.
    void reset();
    void observe(const StoryUiView& v);
    // Battle screen: `battle` = a battle with a tactical story runs (changing it forgets the battle selection).
    void set_battle(bool battle);
    bool battle() const { return battle_; }
    // The battle's selection (battle-store ids, any order): SelectUnit (tactical) for the newly selected ones.
    void observe_battle(const std::vector<uint32_t>& selection);
    // One-shot events (name = GUI component / speech event / movie / GENERIC name / mission plots file).
    void click_gui(std::string_view component);
    void speech_done(std::string_view event);
    void movie_done(std::string_view movie);
    void generic(std::string_view name);
    void mission_lost(std::string_view name);
    // The notifications raised since the last call, in raise order (player = -1: the command's issuer).
    std::vector<sim::StoryUiNotification> take();
    uint64_t raised(sim::StoryUiEvent kind) const;
    uint64_t raised_total() const;

private:
    void raise(sim::StoryUiEvent kind, uint32_t object, std::string_view name, bool tactical = false);
    StoryUiView last_;
    std::vector<uint32_t> last_battle_;  // sorted, unique, no 0
    bool battle_ = false;
    bool battle_seeded_ = false;  // the first observe_battle of a battle only records the selection
    std::vector<sim::StoryUiNotification> out_;
    uint64_t counts_[static_cast<size_t>(sim::StoryUiEvent::Count)] = {};
};

// see the header comment (battle_start_overlay).
struct BattleStartOverlay {
    bool fade = false;         // Fade_On: full black until the script fades in
    bool letterbox = false;    // Letter_Box_On: the bars fully in, the HUD hidden
    bool input_block = false;  // the cinematic input block (LinkedBattleOverlay)
};
enum class BattleStartKind : uint8_t {
    New,           // the battle was just begun
    AutoSaveLoad,  // the [AutoSave] was loaded into the battle
    SaveLoad,      // any other save was loaded into the battle
};
// `linked` = a story-linked battle (else nothing); `p10` / `p11` = LinkedPresentation::presentation_a / _b.
BattleStartOverlay battle_start_overlay(bool linked, bool p10, bool p11, BattleStartKind kind);

// see the header comment. Presentation only (no sim reads beyond the frame number).
class LinkedBattleOverlay {
public:
    static constexpr uint32_t kHandOverFrames = 150;  // [port] 5 s of battle frames at 30 Hz
    // Battle start: `input_block` = BattleStartOverlay::input_block; `battle_frame` = TacticalBattle::frame() now.
    void begin(bool input_block, uint32_t battle_frame);
    void reset();  // no battle: nothing held
    // This frame's story-script control op (Lock_Controls, Start_ / End_Cinematic_Mode, Start_ / End_Cinematic_Camera).
    void script_controls();
    // Once per frame after the sim: the battle frame and the scripts' lock (Lock_Controls on, cinematic camera or mode on).
    void update(uint32_t battle_frame, bool script_locked);
    bool input_blocked() const { return blocked_; }
    bool input_held() const { return input_hold_; }

private:
    uint32_t start_ = 0;
    bool block_ = false;  // P11 for this battle
    bool input_hold_ = false, blocked_ = false;
};

}  // namespace alamo::game
