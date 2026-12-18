// #1926 (Simulation 13a): Story and media callback inventory, owner-copied presentation batches using pinned
// immutable StoryTextLookup (09e), and ordered gameplay feedback routing through CommandAdmissionQueue.
#include "alamo/game/story_feedback.hpp"

#include <algorithm>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/core/utf8.hpp"

namespace alamo::game {

namespace {

std::string_view trim_ascii(std::string_view s) noexcept {
    while (!s.empty() && static_cast<unsigned char>(s.front()) <= 0x20u) s.remove_prefix(1);
    while (!s.empty() && static_cast<unsigned char>(s.back()) <= 0x20u) s.remove_suffix(1);
    return s;
}

std::u32string decode_utf8_to_u32(std::string_view utf8) {
    std::u32string out;
    out.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size();) {
        char32_t cp = 0;
        const size_t n = utf8_sequence(utf8, i, cp);
        if (n > 0) {
            out.push_back(cp);
            i += n;
        } else {
            out.push_back(static_cast<char32_t>(static_cast<unsigned char>(utf8[i])));
            ++i;
        }
    }
    return out;
}

bool media_cue_equal(const StoryMediaCue& a, const StoryMediaCue& b) noexcept {
    return a.kind == b.kind && a.name == b.name && a.loop == b.loop;
}

}  // namespace

const char* story_callback_class_name(StoryCallbackClass c) noexcept {
    switch (c) {
        case StoryCallbackClass::PresentationOnly: return "presentation_only";
        case StoryCallbackClass::GameplayNotification: return "gameplay_notification";
        case StoryCallbackClass::TickGating: return "tick_gating";
    }
    return "?";
}

StoryCallbackClass classify_story_reward(std::string_view reward_type, bool movie_pauses_game) noexcept {
    if (ascii_iequals(reward_type, "PAUSE_GAME") || ascii_iequals(reward_type, "PAUSE_GALACTIC") ||
        ascii_iequals(reward_type, "PAUSE_GALACTIC_GAME") || ascii_iequals(reward_type, "UNPAUSE_GALACTIC")) {
        return StoryCallbackClass::TickGating;
    }
    if (ascii_iequals(reward_type, "START_MOVIE") || ascii_iequals(reward_type, "MULTIMEDIA") ||
        ascii_iequals(reward_type, "SPEECH")) {
        return movie_pauses_game ? StoryCallbackClass::TickGating : StoryCallbackClass::PresentationOnly;
    }
    return StoryCallbackClass::PresentationOnly;
}

#ifdef ALAMO_SIM_HAVE_STORY
using PresOp = lua::PresentationOp;

StoryCallbackClass classify_lua_presentation_op(PresOp op, bool movie_pauses_game) noexcept {
    switch (op) {
        case PresOp::StartCinematicMode:
        case PresOp::EndCinematicMode:
            return StoryCallbackClass::TickGating;
        case PresOp::PlayBinkMovie:
            return movie_pauses_game ? StoryCallbackClass::TickGating : StoryCallbackClass::PresentationOnly;
        default:
            return StoryCallbackClass::PresentationOnly;
    }
}
#endif

StoryCallbackClass classify_story_ui_kind(sim::StoryUiEvent kind) noexcept {
    switch (kind) {
        case sim::StoryUiEvent::SelectUnit:
        case sim::StoryUiEvent::SelectPlanet:
        case sim::StoryUiEvent::ZoomIntoPlanet:
        case sim::StoryUiEvent::ZoomOutPlanet:
        case sim::StoryUiEvent::ClickGui:
        case sim::StoryUiEvent::SpeechDone:
        case sim::StoryUiEvent::MovieDone:
        case sim::StoryUiEvent::Generic:
        case sim::StoryUiEvent::MissionLost:
        case sim::StoryUiEvent::BuyBlackMarket:
        case sim::StoryUiEvent::GalacticSabotage:
        case sim::StoryUiEvent::OpenCorruption:
            return StoryCallbackClass::GameplayNotification;
        case sim::StoryUiEvent::Count:
            return StoryCallbackClass::PresentationOnly;
    }
    return StoryCallbackClass::PresentationOnly;
}

StoryCallbackClass classify_story_esc() noexcept { return StoryCallbackClass::GameplayNotification; }

std::span<const StoryCallbackInventoryEntry> story_callback_inventory() noexcept {
    using S = StoryCallbackSource;
    using C = StoryCallbackClass;
    static constexpr StoryCallbackInventoryEntry kInventory[] = {
        // ---- Story rewards (StoryRewardOwner::Ui, matching sim::story_reward_table()) ----
        {S::StoryReward, "ACTIVATE_RETRY_DIALOG", C::PresentationOnly, false, "story retry dialog request on main"},
        {S::StoryReward, "COMMANDBAR_MOVIE", C::PresentationOnly, false, "non-pausing advisor loop movie"},
        {S::StoryReward, "DISABLE_MOVIES", C::PresentationOnly, false, "toggles START_MOVIE skip flag on presenter"},
        {S::StoryReward, "DUAL_FLASH", C::PresentationOnly, false, "arms paired HUD/planet flash alternation"},
        {S::StoryReward, "ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", C::PresentationOnly, false, "toggles galactic hologram visibility"},
        {S::StoryReward, "ENABLE_OBJECTIVE_DISPLAY", C::PresentationOnly, false, "toggles HUD objective panel"},
        {S::StoryReward, "FLASH_ADVANCED_MAP_OBJECT", C::PresentationOnly, false, "flashes map object in presentation"},
        {S::StoryReward, "FLASH_FLEET_WITH_UNIT", C::PresentationOnly, false, "tutorial arrow on fleet"},
        {S::StoryReward, "FLASH_GUI", C::PresentationOnly, false, "flashes HUD component and tutorial arrow"},
        {S::StoryReward, "FLASH_OBJECT", C::PresentationOnly, false, "flashes world object"},
        {S::StoryReward, "FLASH_PLANET", C::PresentationOnly, false, "flashes galactic planet"},
        {S::StoryReward, "FLASH_PLANET_GUI", C::PresentationOnly, false, "flashes planet panel region and arrow"},
        {S::StoryReward, "FLASH_PRODUCTION_CHOICE", C::PresentationOnly, false, "tutorial arrow on production choice"},
        {S::StoryReward, "FLASH_SPECIAL_ABILITY", C::PresentationOnly, false, "tutorial arrow on special ability"},
        {S::StoryReward, "FLASH_TERRAIN", C::PresentationOnly, false, "2D/3D terrain tutorial pointer"},
        {S::StoryReward, "FLASH_UNIT", C::PresentationOnly, false, "tutorial arrow on command-bar unit"},
        {S::StoryReward, "FORCE_CLICK_GUI", C::PresentationOnly, false, "injects local HUD click (click emits STORY_CLICK_GUI)"},
        {S::StoryReward, "HIDE_AUTORESOLVE", C::PresentationOnly, false, "presenter flag for autoresolve button"},
        {S::StoryReward, "HIDE_CURSOR_ON_CLICK", C::PresentationOnly, false, "presenter flag for cursor hide"},
        {S::StoryReward, "HIDE_RAID_SLOT", C::PresentationOnly, false, "hides planet raid slot"},
        {S::StoryReward, "HIDE_SMUGGLE_SLOT", C::PresentationOnly, false, "hides planet smuggle slot"},
        {S::StoryReward, "HIDE_STEAL_SLOT", C::PresentationOnly, false, "hides planet steal slot"},
        {S::StoryReward, "HIDE_TUTORIAL_CURSOR", C::PresentationOnly, false, "clears matching tutorial arrow label"},
        {S::StoryReward, "HIGHLIGHT_OBJECT", C::PresentationOnly, false, "object highlight bracket and 2D pointer"},
        {S::StoryReward, "LOCK_CONTROLS", C::PresentationOnly, false, "presentation input lock"},
        {S::StoryReward, "LOCK_PLANET_SELECTION", C::PresentationOnly, false, "presentation planet selection lock"},
        {S::StoryReward, "MULTIMEDIA", C::PresentationOnly, true, "text/advisor/speech; TickGating if Pause_Game_While_Playing"},
        {S::StoryReward, "PAUSE_GALACTIC", C::TickGating, false, "gates galactic simulation ticks via story pause"},
        {S::StoryReward, "PAUSE_GALACTIC_GAME", C::TickGating, false, "gates/unpauses galactic simulation ticks"},
        {S::StoryReward, "PAUSE_GAME", C::TickGating, false, "gates simulation ticks via pause command"},
        {S::StoryReward, "POSITION_CAMERA", C::PresentationOnly, false, "queues camera cut on main"},
        {S::StoryReward, "SCREEN_TEXT", C::PresentationOnly, false, "text column line resolved via pinned StoryTextLookup"},
        {S::StoryReward, "SCROLL_CAMERA", C::PresentationOnly, false, "queues camera scroll on main"},
        {S::StoryReward, "SCROLL_LOCK", C::PresentationOnly, false, "locks camera scrolling on main"},
        {S::StoryReward, "SELECT_PLANET", C::PresentationOnly, false, "selects planet on galactic HUD"},
        {S::StoryReward, "SET_ADVISOR", C::PresentationOnly, false, "toggles periodic advisor hints"},
        {S::StoryReward, "SFX", C::PresentationOnly, false, "2D UI SFX cue"},
        {S::StoryReward, "SHOW_COMMAND_BAR", C::PresentationOnly, false, "shows or hides command bar"},
        {S::StoryReward, "SHOW_RAID_SLOT", C::PresentationOnly, false, "shows planet raid slot"},
        {S::StoryReward, "SHOW_SMUGGLE_SLOT", C::PresentationOnly, false, "shows planet smuggle slot"},
        {S::StoryReward, "SHOW_SPECIAL_SLOT", C::PresentationOnly, false, "shows planet special slot"},
        {S::StoryReward, "SHOW_STEAL_SLOT", C::PresentationOnly, false, "shows planet steal slot"},
        {S::StoryReward, "SPEECH", C::PresentationOnly, true, "speech cue; TickGating when blocking speech wait is active"},
        {S::StoryReward, "START_CINEMATIC_MODE", C::PresentationOnly, false, "story reward presenter cinematic flag"},
        {S::StoryReward, "START_MOVIE", C::PresentationOnly, true, "full-screen movie; TickGating if Pause_Game_While_Playing"},
        {S::StoryReward, "STOP_CINEMATIC_MODE", C::PresentationOnly, false, "clears story reward presenter cinematic flag"},
        {S::StoryReward, "STOP_COMMANDBAR_MOVIE", C::PresentationOnly, false, "stops advisor loop movie"},
        {S::StoryReward, "TUTORIAL_DIALOG", C::PresentationOnly, false, "tutorial dialog; Continue raises STORY_GENERIC"},
        {S::StoryReward, "UNPAUSE_GALACTIC", C::TickGating, false, "releases galactic story pause gate"},
        {S::StoryReward, "USE_RETRY_DIALOG", C::PresentationOnly, false, "enables retry dialog option"},
        {S::StoryReward, "ZOOM_IN", C::PresentationOnly, false, "galactic camera zoom in"},
        {S::StoryReward, "ZOOM_OUT", C::PresentationOnly, false, "galactic camera zoom out"},

        // ---- Lua presentation ops (matching lua::op_name(PresentationOp)) ----
        {S::LuaPresentationOp, "Start_Cinematic_Camera", C::PresentationOnly, false, "switches presentation camera to cinematic"},
        {S::LuaPresentationOp, "End_Cinematic_Camera", C::PresentationOnly, false, "returns presentation camera to tactical"},
        {S::LuaPresentationOp, "Start_Cinematic_Mode", C::TickGating, false, "engages Lua cinematic_rate_lock pacing and parity"},
        {S::LuaPresentationOp, "End_Cinematic_Mode", C::TickGating, false, "releases Lua cinematic_rate_lock pacing and parity"},
        {S::LuaPresentationOp, "Set_Cinematic_Camera_Key", C::PresentationOnly, false, "sets cinematic camera keyframe"},
        {S::LuaPresentationOp, "Set_Cinematic_Target_Key", C::PresentationOnly, false, "sets cinematic target keyframe"},
        {S::LuaPresentationOp, "Transition_Cinematic_Camera_Key", C::PresentationOnly, false, "transitions cinematic camera keyframe"},
        {S::LuaPresentationOp, "Transition_Cinematic_Target_Key", C::PresentationOnly, false, "transitions cinematic target keyframe"},
        {S::LuaPresentationOp, "Transition_To_Tactical_Camera", C::PresentationOnly, false, "blends camera back to tactical"},
        {S::LuaPresentationOp, "Point_Camera_At", C::PresentationOnly, false, "snaps camera target on main"},
        {S::LuaPresentationOp, "Scroll_Camera_To", C::PresentationOnly, false, "scrolls camera target on main"},
        {S::LuaPresentationOp, "Camera_To_Follow", C::PresentationOnly, false, "tracks object with camera on main"},
        {S::LuaPresentationOp, "Rotate_Camera_By", C::PresentationOnly, false, "rotates camera relative"},
        {S::LuaPresentationOp, "Rotate_Camera_To", C::PresentationOnly, false, "rotates camera absolute"},
        {S::LuaPresentationOp, "Zoom_Camera", C::PresentationOnly, false, "zooms tactical camera"},
        {S::LuaPresentationOp, "Cinematic_Zoom", C::PresentationOnly, false, "zooms cinematic camera"},
        {S::LuaPresentationOp, "Set_Cinematic_Environment", C::PresentationOnly, false, "switches cinematic lighting environment"},
        {S::LuaPresentationOp, "Set_New_Environment", C::PresentationOnly, false, "switches tactical lighting environment"},
        {S::LuaPresentationOp, "Promote_To_Space_Cinematic_Layer", C::PresentationOnly, false, "promotes object to space cinematic layer"},
        {S::LuaPresentationOp, "Do_End_Cinematic_Cleanup", C::PresentationOnly, false, "marks objects for cinematic cleanup"},
        {S::LuaPresentationOp, "Fade_Screen_In", C::PresentationOnly, false, "fades screen overlay in"},
        {S::LuaPresentationOp, "Fade_Screen_Out", C::PresentationOnly, false, "fades screen overlay out"},
        {S::LuaPresentationOp, "Fade_On", C::PresentationOnly, false, "cuts screen overlay to opaque black"},
        {S::LuaPresentationOp, "Fade_Off", C::PresentationOnly, false, "cuts screen overlay to transparent"},
        {S::LuaPresentationOp, "Letter_Box_In", C::PresentationOnly, false, "animates letterbox bars in"},
        {S::LuaPresentationOp, "Letter_Box_Out", C::PresentationOnly, false, "animates letterbox bars out"},
        {S::LuaPresentationOp, "Letter_Box_On", C::PresentationOnly, false, "cuts letterbox bars on"},
        {S::LuaPresentationOp, "Letter_Box_Off", C::PresentationOnly, false, "cuts letterbox bars off"},
        {S::LuaPresentationOp, "Lock_Controls", C::PresentationOnly, false, "presentation input lock toggle"},
        {S::LuaPresentationOp, "Cancel_Fast_Forward", C::PresentationOnly, false, "clears fast-forward speed flag"},
        {S::LuaPresentationOp, "Enable_Fog", C::PresentationOnly, false, "toggles visual fog"},
        {S::LuaPresentationOp, "Enable_Distance_Fog", C::PresentationOnly, false, "toggles visual distance fog"},
        {S::LuaPresentationOp, "Allow_Localized_SFX", C::PresentationOnly, false, "audio channel toggle"},
        {S::LuaPresentationOp, "Play_Music", C::PresentationOnly, false, "music cue on audio host"},
        {S::LuaPresentationOp, "Stop_All_Music", C::PresentationOnly, false, "stops music on audio host"},
        {S::LuaPresentationOp, "Resume_Mode_Based_Music", C::PresentationOnly, false, "resumes mode music on audio host"},
        {S::LuaPresentationOp, "Stop_All_Speech", C::PresentationOnly, false, "flushes active speech on audio host"},
        {S::LuaPresentationOp, "Master_Volume_Restore", C::PresentationOnly, false, "restores master audio volume"},
        {S::LuaPresentationOp, "Weather_Audio_Pause", C::PresentationOnly, false, "pauses weather ambience"},
        {S::LuaPresentationOp, "LuaSFXCommandsClassClass.Allow_Ambient_VO", C::PresentationOnly, false, "VO channel toggle"},
        {S::LuaPresentationOp, "LuaSFXCommandsClassClass.Allow_Enemy_Sighted_VO", C::PresentationOnly, false, "VO channel toggle"},
        {S::LuaPresentationOp, "LuaSFXCommandsClassClass.Allow_HUD_VO", C::PresentationOnly, false, "VO channel toggle"},
        {S::LuaPresentationOp, "LuaSFXCommandsClassClass.Allow_Localized_SFXEvents", C::PresentationOnly, false, "SFX channel toggle"},
        {S::LuaPresentationOp, "LuaSFXCommandsClassClass.Allow_Unit_Reponse_VO", C::PresentationOnly, false, "VO channel toggle"},
        {S::LuaPresentationOp, "GameObjectWrapper.Play_SFX_Event", C::PresentationOnly, false, "3D object SFX cue"},
        {S::LuaPresentationOp, "GameObjectWrapper.Stop_SFX_Event", C::PresentationOnly, false, "stops 3D object SFX cue"},
        {S::LuaPresentationOp, "Play_Bink_Movie", C::PresentationOnly, true, "Bink movie playback; TickGating if Pause_Game_While_Playing"},
        {S::LuaPresentationOp, "Stop_Bink_Movie", C::PresentationOnly, false, "stops active Bink movie"},
        {S::LuaPresentationOp, "Play_Lightning_Effect", C::PresentationOnly, false, "visual lightning effect"},
        {S::LuaPresentationOp, "Game_Message", C::PresentationOnly, false, "advisor hint resolved via pinned StoryTextLookup"},
        {S::LuaPresentationOp, "Remove_All_Text", C::PresentationOnly, false, "clears story screen text lines"},
        {S::LuaPresentationOp, "Activate_Retry_Dialog", C::PresentationOnly, false, "requests retry dialog on main"},
        {S::LuaPresentationOp, "GUI_Button_Icon", C::PresentationOnly, false, "HUD component icon override"},
        {S::LuaPresentationOp, "GUI_Component_Blink", C::PresentationOnly, false, "HUD component blink"},
        {S::LuaPresentationOp, "GUI_Component_Color", C::PresentationOnly, false, "HUD component colour override"},
        {S::LuaPresentationOp, "GUI_Component_Enable", C::PresentationOnly, false, "HUD component enable toggle"},
        {S::LuaPresentationOp, "GUI_Component_Flash", C::PresentationOnly, false, "HUD component flash"},
        {S::LuaPresentationOp, "GUI_Component_Play_Anim", C::PresentationOnly, false, "HUD component animation start"},
        {S::LuaPresentationOp, "GUI_Component_Stop_Anim", C::PresentationOnly, false, "HUD component animation stop"},
        {S::LuaPresentationOp, "GUI_Component_Stop_Flash", C::PresentationOnly, false, "HUD component flash stop"},
        {S::LuaPresentationOp, "GUI_Component_Text", C::PresentationOnly, false, "HUD component text resolved via pinned StoryTextLookup"},
        {S::LuaPresentationOp, "GUI_Component_Visibility", C::PresentationOnly, false, "HUD component visibility toggle"},
        {S::LuaPresentationOp, "GUI_Text_Color", C::PresentationOnly, false, "HUD text colour override"},
        {S::LuaPresentationOp, "Hide_Sub_Object", C::PresentationOnly, false, "render sub-object visibility"},
        {S::LuaPresentationOp, "GameObjectWrapper.Attach_Particle_Effect", C::PresentationOnly, false, "render particle attachment"},
        {S::LuaPresentationOp, "GameObjectWrapper.Cinematic_Hyperspace_In", C::PresentationOnly, false, "cinematic hyperspace-in visual"},
        {S::LuaPresentationOp, "GameObjectWrapper.In_End_Cinematic", C::PresentationOnly, false, "marks object in end cinematic"},
        {S::LuaPresentationOp, "Resume_Hyperspace_In", C::PresentationOnly, false, "resumes hyperspace-in visual"},
        {S::LuaPresentationOp, "GameObjectWrapper.Show_Emitter", C::PresentationOnly, false, "render emitter visibility"},
        {S::LuaPresentationOp, "GameObjectWrapper.Play_Cinematic_Engine_Flyby", C::PresentationOnly, false, "cinematic engine flyby audio"},
        {S::LuaPresentationOp, "GameObjectWrapper.Highlight", C::PresentationOnly, false, "Lua object highlight visual"},
        {S::LuaPresentationOp, "GameObjectWrapper.Highlight_Small", C::PresentationOnly, false, "Lua small object highlight visual"},

        // ---- Story UI notifications (matching sim::story_ui_event_type(StoryUiEvent)) ----
        {S::StoryUiNotification, "STORY_SELECT_UNIT", C::GameplayNotification, false, "ordered selection feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_SELECT_PLANET", C::GameplayNotification, false, "ordered planet selection feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_ZOOM_INTO_PLANET", C::GameplayNotification, false, "ordered planet zoom-in feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_ZOOM_OUT_PLANET", C::GameplayNotification, false, "ordered planet zoom-out feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_CLICK_GUI", C::GameplayNotification, false, "ordered HUD click feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_SPEECH_DONE", C::GameplayNotification, false, "ordered speech completion feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_MOVIE_DONE", C::GameplayNotification, false, "ordered movie completion feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_GENERIC", C::GameplayNotification, false, "ordered generic UI feedback (click, drag_select, battle_end_closed, Continue_Tutorial)"},
        {S::StoryUiNotification, "STORY_MISSION_LOST", C::GameplayNotification, false, "ordered mission-lost feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_BUY_BLACK_MARKET", C::GameplayNotification, false, "ordered black-market purchase feedback via story_ui_event"},
        {S::StoryUiNotification, "STORY_GALACTIC_SABOTAGE", C::GameplayNotification, false, "ordered galactic sabotage notification"},
        {S::StoryUiNotification, "STORY_OPEN_CORRUPTION", C::GameplayNotification, false, "ordered corruption panel feedback via story_ui_event"},

        // ---- Story ESC handler ----
        {S::StoryEsc, "Story_Handle_Esc", C::GameplayNotification, false, "ordered cinematic ESC feedback via story_esc_event"},
    };
    return kInventory;
}

// ---- 2. Copied presentation batch ----

CopiedStoryText resolve_story_text_copy(std::string_view text_id, const StoryTextLookup& text_lookup) {
    CopiedStoryText out;
    const std::string_view trimmed = trim_ascii(text_id);
    if (trimmed.empty()) return out;
    out.id = std::string(trimmed);
    std::string resolved;
    if (text_lookup && text_lookup(trimmed, resolved)) {
        out.utf8 = std::move(resolved);
        out.found = true;
    } else {
        out.utf8 = out.id;
        out.found = false;
    }
    out.utf32 = decode_utf8_to_u32(out.utf8);
    return out;
}

bool CopiedStoryReward::operator==(const CopiedStoryReward& other) const {
    if (sequence != other.sequence || frame != other.frame || mode != other.mode || lasting != other.lasting ||
        tactical != other.tactical || callback_class != other.callback_class || plot_name != other.plot_name ||
        event_name != other.event_name || event_type != other.event_type || reward_type != other.reward_type ||
        params != other.params || resolved_text != other.resolved_text || media_cues.size() != other.media_cues.size()) {
        return false;
    }
    for (size_t i = 0; i < media_cues.size(); ++i) {
        if (!media_cue_equal(media_cues[i], other.media_cues[i])) return false;
    }
    return true;
}

bool StoryPresentationBatch::empty() const noexcept {
#ifdef ALAMO_SIM_HAVE_STORY
    return rewards.empty() && lua_events.empty() && !stop_advisor;
#else
    return rewards.empty() && !stop_advisor;
#endif
}

#ifdef ALAMO_SIM_HAVE_STORY
CopiedStoryReward capture_story_reward_copy(const lua::StoryFired& fired, uint8_t mode,
                                            const StoryTextLookup& text_lookup, bool movie_pauses_game,
                                            bool lasting, bool tactical) {
    CopiedStoryReward out;
    out.sequence = fired.sequence;
    out.frame = fired.frame;
    out.mode = mode;
    out.lasting = lasting;
    out.tactical = tactical;
    out.plot_name = fired.plot_name;
    out.event_name = fired.event_name;
    out.event_type = fired.event_type;
    out.reward_type = ascii_upper(fired.reward_type);
    out.callback_class = classify_story_reward(out.reward_type, movie_pauses_game);
    out.params.reserve(fired.reward_params.size());
    for (const lua::StoryParam& p : fired.reward_params) out.params.push_back(p.text);

    story_reward_media(out.reward_type, out.params, out.media_cues);

    if (!out.params.empty() &&
        (out.reward_type == "SCREEN_TEXT" || out.reward_type == "MULTIMEDIA" || out.reward_type == "TUTORIAL_DIALOG")) {
        const std::string_view text_id = trim_ascii(out.params[0]);
        if (!text_id.empty() && !(out.reward_type == "MULTIMEDIA" && text_id == "-1")) {
            out.resolved_text = resolve_story_text_copy(text_id, text_lookup);
        }
    }
    return out;
}

CopiedStoryLuaEvent capture_story_lua_event_copy(const lua::PresentationEvent& ev, const StoryTextLookup& text_lookup,
                                                 bool movie_pauses_game) {
    CopiedStoryLuaEvent out;
    out.event = ev;
    out.callback_class = classify_lua_presentation_op(ev.op, movie_pauses_game);
    if (ev.op == PresOp::GameMessage && !ev.args.empty() &&
        ev.args[0].kind == lua::PresentationArg::Kind::String) {
        out.resolved_text = resolve_story_text_copy(ev.args[0].text, text_lookup);
    } else if (ev.op == PresOp::GuiComponentText && ev.args.size() >= 2 &&
               ev.args[1].kind == lua::PresentationArg::Kind::String) {
        out.resolved_text = resolve_story_text_copy(ev.args[1].text, text_lookup);
    }
    return out;
}

StoryPresentationBatch capture_story_presentation_batch(
    const StoryBatchCaptureContext& ctx, uint64_t& next_batch_seq,
    std::span<const lua::StoryFired* const> lasting_rewards,
    std::span<const lua::StoryFired* const> galactic_rewards,
    std::span<const lua::StoryFired> tactical_rewards,
    std::span<const lua::PresentationEvent> lua_events,
    const StoryTextLookup& text_lookup) {
    StoryPresentationBatch batch;
    batch.batch_seq = ++next_batch_seq;
    batch.session_generation = ctx.session_generation;
    batch.mode_instance = ctx.mode_instance;
    batch.origin_tick = ctx.origin_tick;
    batch.mode = ctx.mode;
    batch.stop_advisor = ctx.stop_advisor;
    batch.cinematic_rate_lock = ctx.cinematic_rate_lock;
    batch.rewards.reserve(lasting_rewards.size() + galactic_rewards.size() + tactical_rewards.size());
    batch.lua_events.reserve(lua_events.size());

    const auto reward_pauses = [&](const lua::StoryFired& fired) -> bool {
        if (!ctx.movie_pauses_game) return false;
        if (ascii_iequals(fired.reward_type, "START_MOVIE") && !fired.reward_params.empty()) {
            const std::string_view name = trim_ascii(fired.reward_params[0].text);
            return !name.empty() && name != "-1" && ctx.movie_pauses_game(name);
        }
        if (ascii_iequals(fired.reward_type, "MULTIMEDIA") && fired.reward_params.size() > 8) {
            const std::string_view name = trim_ascii(fired.reward_params[8].text);
            return !name.empty() && name != "-1" && ctx.movie_pauses_game(name);
        }
        return false;
    };

    for (const lua::StoryFired* f : lasting_rewards) {
        if (!f) continue;
        batch.rewards.push_back(capture_story_reward_copy(*f, 0, text_lookup, reward_pauses(*f), true, false));
    }
    for (const lua::StoryFired* f : galactic_rewards) {
        if (!f) continue;
        batch.rewards.push_back(capture_story_reward_copy(*f, 0, text_lookup, reward_pauses(*f), false, false));
    }
    for (const lua::StoryFired& f : tactical_rewards) {
        batch.rewards.push_back(capture_story_reward_copy(f, ctx.mode, text_lookup, reward_pauses(f), false, true));
    }
    for (const lua::PresentationEvent& ev : lua_events) {
        bool pauses = false;
        if (ctx.movie_pauses_game && ev.op == PresOp::PlayBinkMovie && !ev.args.empty() &&
            ev.args[0].kind == lua::PresentationArg::Kind::String) {
            const std::string_view movie = trim_ascii(ev.args[0].text);
            pauses = !movie.empty() && ctx.movie_pauses_game(movie);
        }
        batch.lua_events.push_back(capture_story_lua_event_copy(ev, text_lookup, pauses));
    }
    return batch;
}
#endif

// ---- 3. Gameplay notification router ----

const char* story_feedback_result_name(StoryFeedbackResult r) noexcept {
    switch (r) {
        case StoryFeedbackResult::Submitted: return "submitted";
        case StoryFeedbackResult::SuppressedReplay: return "suppressed_replay";
        case StoryFeedbackResult::StaleGeneration: return "stale_generation";
        case StoryFeedbackResult::StaleMode: return "stale_mode";
        case StoryFeedbackResult::Duplicate: return "duplicate";
        case StoryFeedbackResult::RefusedQueue: return "refused_queue";
        case StoryFeedbackResult::Invalid: return "invalid";
    }
    return "?";
}

StoryFeedbackRouter::StoryFeedbackRouter(size_t max_dedup_history)
    : max_dedup_history_(std::max<size_t>(1, max_dedup_history)) {}

void StoryFeedbackRouter::reset() {
    std::lock_guard<std::mutex> lk(mu_);
    active_session_generation_ = 0;
    active_mode_instance_ = 0;
    replay_active_ = false;
    next_feedback_id_ = 1;
    clear_context_history_locked();
    records_.clear();
    stats_ = {};
}

void StoryFeedbackRouter::set_active_context(uint64_t session_generation, uint64_t mode_instance, bool replay_active) {
    std::lock_guard<std::mutex> lk(mu_);
    const bool context_changed =
        (session_generation != active_session_generation_) || (mode_instance != active_mode_instance_);
    active_session_generation_ = session_generation;
    active_mode_instance_ = mode_instance;
    replay_active_ = replay_active;
    if (context_changed) clear_context_history_locked();
}

void StoryFeedbackRouter::set_replay_active(bool replay_active) {
    std::lock_guard<std::mutex> lk(mu_);
    replay_active_ = replay_active;
}

uint64_t StoryFeedbackRouter::active_session_generation() const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_session_generation_;
}

uint64_t StoryFeedbackRouter::active_mode_instance() const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_mode_instance_;
}

bool StoryFeedbackRouter::replay_active() const {
    std::lock_guard<std::mutex> lk(mu_);
    return replay_active_;
}

void StoryFeedbackRouter::clear_context_history_locked() {
    op_key_fifo_.clear();
    op_key_set_.clear();
    feedback_id_fifo_.clear();
    feedback_id_set_.clear();
}

void StoryFeedbackRouter::remember_op_key_locked(DedupOpKey key) {
    if (key.op_key == kNoStoryOpKey) return;
    while (op_key_fifo_.size() >= max_dedup_history_) {
        op_key_set_.erase(op_key_fifo_.front());
        op_key_fifo_.pop_front();
    }
    op_key_fifo_.push_back(key);
    op_key_set_.insert(key);
}

void StoryFeedbackRouter::remember_feedback_id_locked(StoryFeedbackId id) {
    while (feedback_id_fifo_.size() >= max_dedup_history_) {
        feedback_id_set_.erase(feedback_id_fifo_.front());
        feedback_id_fifo_.pop_front();
    }
    feedback_id_fifo_.push_back(id);
    feedback_id_set_.insert(id);
}

void StoryFeedbackRouter::remember_record_locked(StoryFeedbackRecord rec) {
    while (records_.size() >= max_dedup_history_) records_.pop_front();
    records_.push_back(rec);
}

StoryFeedbackReceipt StoryFeedbackRouter::submit_impl(uint64_t gen, uint64_t mode, uint64_t origin_tick,
                                                      uint64_t op_key, StoryFeedbackId requested_id, uint8_t channel,
                                                      bool is_esc, sim::StoryUiEvent ui_kind, bool tactical,
                                                      commands::EventData ev, CommandAdmissionQueue& queue) {
    std::lock_guard<std::mutex> lk(mu_);
    StoryFeedbackReceipt receipt;
    receipt.origin_tick = origin_tick;
    receipt.op_key = op_key;
    receipt.feedback_id = requested_id;

    if (replay_active_) {
        receipt.result = StoryFeedbackResult::SuppressedReplay;
        ++stats_.suppressed_replay;
        return receipt;
    }
    if (gen != active_session_generation_) {
        receipt.result = StoryFeedbackResult::StaleGeneration;
        ++stats_.dropped_stale_gen;
        return receipt;
    }
    if (mode != active_mode_instance_) {
        receipt.result = StoryFeedbackResult::StaleMode;
        ++stats_.dropped_stale_mode;
        return receipt;
    }

    const DedupOpKey dedup_key{channel, op_key};
    if ((op_key != kNoStoryOpKey && op_key_set_.count(dedup_key) != 0) ||
        (requested_id != kNoStoryFeedbackId && feedback_id_set_.count(requested_id) != 0)) {
        receipt.result = StoryFeedbackResult::Duplicate;
        ++stats_.dropped_duplicate;
        return receipt;
    }

    AdmissionAck ack = queue.enqueue_gameplay_feedback(gen, mode, std::move(ev));
    receipt.admission = ack;
    if (ack.stage != AckStage::Accepted) {
        receipt.result = StoryFeedbackResult::RefusedQueue;
        ++stats_.refused_queue;
        return receipt;
    }

    StoryFeedbackId assigned_id = requested_id;
    if (assigned_id == kNoStoryFeedbackId) {
        assigned_id = next_feedback_id_++;
    } else if (assigned_id >= next_feedback_id_) {
        next_feedback_id_ = assigned_id + 1;
    }

    remember_op_key_locked(dedup_key);
    remember_feedback_id_locked(assigned_id);
    remember_record_locked(StoryFeedbackRecord{
        assigned_id,
        ack.id,
        gen,
        mode,
        origin_tick,
        op_key,
        is_esc,
        ui_kind,
        tactical,
    });

    receipt.result = StoryFeedbackResult::Submitted;
    receipt.feedback_id = assigned_id;
    ++stats_.submitted;
    return receipt;
}

StoryFeedbackReceipt StoryFeedbackRouter::submit_notification(const StoryFeedbackEnvelope& env,
                                                              CommandAdmissionQueue& queue) {
    if (static_cast<uint8_t>(env.notification.kind) >= static_cast<uint8_t>(sim::StoryUiEvent::Count)) {
        StoryFeedbackReceipt invalid;
        invalid.result = StoryFeedbackResult::Invalid;
        invalid.origin_tick = env.origin_tick;
        invalid.op_key = env.op_key;
        invalid.feedback_id = env.feedback_id;
        return invalid;
    }
    return submit_impl(env.session_generation, env.mode_instance, env.origin_tick, env.op_key, env.feedback_id,
                       static_cast<uint8_t>(env.notification.kind), false, env.notification.kind,
                       env.notification.tactical, story_ui_event(env.notification), queue);
}

StoryFeedbackReceipt StoryFeedbackRouter::submit_story_esc(uint64_t gen, uint64_t mode, uint64_t origin_tick,
                                                           uint64_t op_key, CommandAdmissionQueue& queue) {
    return submit_impl(gen, mode, origin_tick, op_key, kNoStoryFeedbackId, kEscChannel, true,
                       sim::StoryUiEvent::Count, false, story_esc_event(), queue);
}

std::optional<StoryFeedbackRecord> StoryFeedbackRouter::find_record_by_request(RequestId request_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = records_.rbegin(); it != records_.rend(); ++it) {
        if (it->request_id == request_id) return *it;
    }
    return std::nullopt;
}

std::optional<StoryFeedbackRecord> StoryFeedbackRouter::find_record_by_feedback_id(StoryFeedbackId feedback_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = records_.rbegin(); it != records_.rend(); ++it) {
        if (it->feedback_id == feedback_id) return *it;
    }
    return std::nullopt;
}

std::vector<StoryFeedbackRecord> StoryFeedbackRouter::recent_records() const {
    std::lock_guard<std::mutex> lk(mu_);
    return std::vector<StoryFeedbackRecord>(records_.begin(), records_.end());
}

StoryFeedbackStats StoryFeedbackRouter::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
}

}  // namespace alamo::game
