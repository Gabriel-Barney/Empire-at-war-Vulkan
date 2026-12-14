#include "alamo/game/game_audio_host.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"  // c_atof
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/hangar/contents.hpp"
#ifdef ALAMO_GAME_HAVE_AUDIO
#include "alamo/audio/audio_db.hpp"
#include "alamo/audio/audio_system.hpp"
#include "alamo/audio/game_audio.hpp"
#include "alamo/audio/game_audio_data.hpp"
#include "alamo/audio/miniaudio_backend.hpp"
#include "alamo/audio/sample_source.hpp"
#include "alamo/vfs/vfs.hpp"
#ifdef ALAMO_GAME_HAVE_LUA_AUDIO
#include "alamo/game/lua_audio.hpp"
#endif
#else
namespace alamo::audio {  // complete stand-ins for the owned pointers (no engine/audio in this build)
class AudioDatabase {};
class AudioSystem {};
class VoiceBackend {};
class SampleSource {};
class GameAudioData {};
class GameAudio {};
struct UnitSounds {};
}  // namespace alamo::audio
#endif

namespace alamo::game {

std::string_view GameAudioHost::control_point_line(int32_t prev, int32_t timer, int32_t leader, int32_t local_player, bool leader_is_enemy) {
    if (timer < 0 || leader < 0 || local_player < 0) return {};
    static constexpr struct {
        int32_t frames;
        const char* owned;
        const char* ally;
        const char* enemy;
    } kMarks[] = {
        {60 * 30, "SFXEvent_HUD_Reinforcement_Point_Owned_60_Seconds", "SFXEvent_HUD_Reinforcement_Point_Ally_Owned_60_Seconds",
         "SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_60_Seconds"},
        {30 * 30, "SFXEvent_HUD_Reinforcement_Point_Owned_30_Seconds", "SFXEvent_HUD_Reinforcement_Point_Ally_Owned_30_Seconds",
         "SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_30_Seconds"},
        {15 * 30, "SFXEvent_HUD_Reinforcement_Point_Owned_15_Seconds", "SFXEvent_HUD_Reinforcement_Point_Ally_Owned_15_Seconds",
         "SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_15_Seconds"},
        {5 * 30, "SFXEvent_HUD_Reinforcement_Point_Owned_05_Seconds", "SFXEvent_HUD_Reinforcement_Point_Ally_Owned_05_Seconds",
         "SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_05_Seconds"},
    };
    const bool armed_now = prev < 0 || timer > prev;
    for (const auto& m : kMarks) {
        const bool hit = armed_now ? (timer == m.frames || timer + 1 == m.frames) : (prev > m.frames && m.frames >= timer);
        if (!hit) continue;
        if (leader == local_player) return m.owned;
        return leader_is_enemy ? m.enemy : m.ally;
    }
    return {};
}

std::string_view GameAudioHost::garrison_line(int32_t unit_owner, int32_t local_player) {
    return local_player >= 0 && unit_owner == local_player ? std::string_view("SFXEvent_Bunker_Garrisoned") : std::string_view();
}

std::string_view GameAudioHost::health_warning_tag(float before, float after, float low, float critical, bool local_victim,
                                                   bool local_attacker) {
    const bool crit = before > critical && after <= critical;
    const bool lo = !crit && before > low && after <= low;
    if (!crit && !lo) return {};
    if (local_victim) return crit ? "SFXEvent_Health_Critical_Warning" : "SFXEvent_Health_Low_Warning";
    if (local_attacker) return crit ? "SFXEvent_Enemy_Damaged_Health_Critical_Warning" : "SFXEvent_Enemy_Damaged_Health_Low_Warning";
    return {};
}

std::string_view GameAudioHost::hardpoint_lost_tag(uint8_t kind, bool local_parent, bool parent_dying, bool last_of_kind,
                                                   bool weapons_left) {
    if (!local_parent || parent_dying) return {};
    if (kind >= 5 && kind <= 10 && !weapons_left) return "SFXEvent_Hardpoint_All_Weapons_Destroyed";
    return last_of_kind ? std::string_view("SFXEvent_Hardpoint_Destroyed") : std::string_view();
}

std::string_view GameAudioHost::battle_result_line(bool local_won, bool local_hostile, bool space, bool enemy_tsw, bool own_killer,
                                                   bool corruption) {
    if (local_won) {
        if (!space) {
            if (enemy_tsw) return "SFXEvent_HUD_Won_Land_Battle_Enemy_TSW_Present";
            return corruption ? "SFXEvent_HUD_Won_Tactical_Corruption_Mission" : "SFXEvent_HUD_Won_Land_Battle";
        }
        if (enemy_tsw) return own_killer ? "SFXEvent_HUD_Won_Space_Battle_Enemy_TSW_Present" : "Space_Forced_Retreat_Due_To_Superweapon";
        return corruption ? "SFXEvent_HUD_Won_Tactical_Corruption_Mission" : "SFXEvent_HUD_Won_Space_Battle";
    }
    if (!local_hostile) return {};
    if (enemy_tsw) return space ? "SFXEvent_HUD_Lost_Space_Battle_Enemy_TSW_Present" : "SFXEvent_HUD_Lost_Land_Battle_Enemy_TSW_Present";
    if (corruption) return "SFXEvent_HUD_Lost_Tactical_Corruption_Mission";
    return space ? "SFXEvent_HUD_Lost_Space_Battle" : "SFXEvent_HUD_Lost_Land_Battle";
}

std::string_view GameAudioHost::retreat_cancel_tag(bool space, bool local_retreats, bool by_player) {
    // ledger: consumes Faction.Space_Retreat_Cancel_SFXEvent
    if (space) return "Space_Retreat_Cancel_SFXEvent";
    // ledger: consumes Faction.Land_Retreat_Cancel_SFXEvent
    if (local_retreats && by_player) return "Land_Retreat_Cancel_SFXEvent";
    return {};
}

std::string_view GameAudioHost::retreat_begin_tag(bool local_retreats, bool local_hostile, bool space) {
    // ledger: consumes Faction.Land_Retreat_Begin_SFXEvent
    // ledger: consumes Faction.Space_Retreat_Begin_SFXEvent
    if (local_retreats) return space ? "Space_Retreat_Begin_SFXEvent" : "Land_Retreat_Begin_SFXEvent";
    // ledger: consumes Faction.Land_Retreat_Enemy_Begin_SFXEvent
    // ledger: consumes Faction.Space_Retreat_Enemy_Begin_SFXEvent
    if (local_hostile) return space ? "Space_Retreat_Enemy_Begin_SFXEvent" : "Land_Retreat_Enemy_Begin_SFXEvent";
    return {};
}

std::string_view GameAudioHost::move_into_field_tag(uint32_t dest_fields) {
    // ledger: consumes GameObjectType.SFXEvent_Move_Into_Asteroid_Field
    if ((dest_fields & 1u) != 0) return "SFXEvent_Move_Into_Asteroid_Field";  // tactical::abilities::kFieldAsteroid
    // ledger: consumes GameObjectType.SFXEvent_Move_Into_Nebula
    if ((dest_fields & 4u) != 0) return "SFXEvent_Move_Into_Nebula";  // kFieldNebula
    return {};
}

std::string_view GameAudioHost::special_weapon_tag(bool fired, bool own) {
    // ledger: consumes Faction.SFXEvent_HUD_Special_Weapon_Ready
    // ledger: consumes Faction.SFXEvent_HUD_Enemy_Special_Weapon_Ready
    if (!fired) return own ? "SFXEvent_HUD_Special_Weapon_Ready" : "SFXEvent_HUD_Enemy_Special_Weapon_Ready";
    // ledger: consumes Faction.SFXEvent_HUD_Special_Weapon_Firing
    // ledger: consumes Faction.SFXEvent_HUD_Enemy_Special_Weapon_Firing
    return own ? "SFXEvent_HUD_Special_Weapon_Firing" : "SFXEvent_HUD_Enemy_Special_Weapon_Firing";
}

std::string_view GameAudioHost::nth_field(std::span<const std::pair<std::string, std::string>> fields, std::string_view tag,
                                          int32_t index) {
    int32_t n = 0;
    for (const auto& [k, v] : fields) {
        if (!ascii_iequals(k, tag)) continue;
        if (n++ == index) return v;
    }
    return {};
}

std::string_view GameAudioHost::cough_event(std::string_view cough_override) {
    const std::string_view o = ascii_trim(cough_override);
    return o.empty() ? std::string_view("Unit_Infantry_Coughing") : o;
}

std::string_view GameAudioHost::base_shield_line(bool online, bool friendly) {
    // ledger: consumes Faction.SFXEvent_HUD_Base_Shield_Online
    // ledger: consumes Faction.SFXEvent_HUD_Enemy_Base_Shield_Online
    if (online) return friendly ? "SFXEvent_HUD_Base_Shield_Online" : "SFXEvent_HUD_Enemy_Base_Shield_Online";
    // ledger: consumes Faction.SFXEvent_HUD_Base_Shield_Offline
    // ledger: consumes Faction.SFXEvent_HUD_Enemy_Base_Shield_Offline
    return friendly ? "SFXEvent_HUD_Base_Shield_Offline" : "SFXEvent_HUD_Enemy_Base_Shield_Offline";
}

std::string_view GameAudioHost::strike_available_tag(bool bombard, bool local, bool friendly) {
    // ledger: consumes Faction.SFXEvent_Bombard_Available
    // ledger: consumes Faction.SFXEvent_Bombard_Ally_Available
    if (bombard) return local ? "SFXEvent_Bombard_Available" : friendly ? "SFXEvent_Bombard_Ally_Available" : "SFXEvent_Bombard_Enemy_Available";
    // ledger: consumes Faction.SFXEvent_Bombard_Enemy_Available
    // ledger: consumes Faction.SFXEvent_Bombing_Run_Available
    return local ? "SFXEvent_Bombing_Run_Available"  // ledger: consumes Faction.SFXEvent_Bombing_Run_Ally_Available
                 : friendly ? "SFXEvent_Bombing_Run_Ally_Available"
                            : "SFXEvent_Bombing_Run_Enemy_Available";  // ledger: consumes Faction.SFXEvent_Bombing_Run_Enemy_Available
}

GameAudioHost::ResultMusic GameAudioHost::result_music(int32_t local, int32_t winner, int32_t attacker, int32_t defender) {
    ResultMusic m;
    const int32_t loser = winner == attacker ? defender : attacker;
    if (local < 0 || winner < 0 || loser < 0) return m;
    m.play = true;
    m.won = local == winner;
    m.other = m.won ? loser : winner;
    return m;
}

GameAudioHost::PadLines GameAudioHost::pad_lines(PadLine kind, bool local) {
    PadLines l;
    switch (kind) {
        case PadLine::Started:
            if (local) l.type_tags = {"SFXEvent_Tactical_Build_Started", "SFXEvent_Build_Started"};
            l.faction_tag = "SFXEvent_Tactical_Object_Building_Started";  // ledger: consumes Faction.SFXEvent_Tactical_Object_Building_Started
            l.loop_tag = "SFXEvent_Tactical_Object_Building_Loop";  // ledger: consumes Faction.SFXEvent_Tactical_Object_Building_Loop
            break;
        case PadLine::Completed:
            if (local) l.type_tags = {"SFXEvent_Tactical_Build_Complete", "SFXEvent_Build_Complete"};
            l.faction_tag = "SFXEvent_Tactical_Object_Building_Complete";  // ledger: consumes Faction.SFXEvent_Tactical_Object_Building_Complete
            break;
        case PadLine::Sold:
            if (local) l.type_tags = {"SFXEvent_Sold_Tactical", ""};  // ledger: consumes GameObjectType.SFXEvent_Sold_Tactical
            l.faction_tag = "SFXEvent_Tactical_Object_Sold";  // ledger: consumes Faction.SFXEvent_Tactical_Object_Sold
            break;
    }
    return l;
}

int32_t GameAudioHost::land_damage_stage(std::span<const std::string_view> thresholds, float fraction) {
    int32_t stage = -1;
    for (size_t k = 0; k < thresholds.size(); ++k)
        if (fraction <= static_cast<float>(objects::c_atof(ascii_trim(thresholds[k])))) stage = static_cast<int32_t>(k);
    return stage;
}

GameAudioHost::ControlLines GameAudioHost::control_lines(bool friendly_old, bool friendly_new, bool hostile_old, bool hostile_new,
                                                         bool old_neutral, bool new_neutral) {
    ControlLines c;
    if (friendly_old || friendly_new)
        c.friendly = friendly_old ? "SFXEvent_Tactical_Lose_Friendly_Control" : "SFXEvent_Tactical_Gain_Friendly_Control";
    if (!old_neutral && hostile_old) c.enemy = "SFXEvent_Tactical_Lose_Enemy_Control";
    else if (!new_neutral && hostile_new) c.enemy = "SFXEvent_Tactical_Gain_Enemy_Control";
    return c;
}

std::string_view GameAudioHost::hardpoint_kind_event(std::span<const std::string_view> tokens, uint8_t kind) {
    static constexpr const char* kNames[13] = {
        "HARD_POINT_ENGINE",         "HARD_POINT_SHIELD_GENERATOR", "HARD_POINT_GRAVITY_WELL",  "HARD_POINT_FIGHTER_BAY",
        "HARD_POINT_TRACTOR_BEAM",   "HARD_POINT_WEAPON_LASER",     "HARD_POINT_WEAPON_MISSILE", "HARD_POINT_WEAPON_TORPEDO",
        "HARD_POINT_WEAPON_ION_CANNON", "HARD_POINT_WEAPON_MASS_DRIVER", "HARD_POINT_WEAPON_SPECIAL",
        "HARD_POINT_ENABLE_SPECIAL_ABILITY", "HARD_POINT_DUMMY_ART"};
    if (kind >= 13) return {};
    const auto is_kind = [](std::string_view t) { return t.size() > 11 && ascii_istarts_with(t, "HARD_POINT_"); };
    std::string_view hit;  // a later line for the same kind replaces an earlier one (one slot per kind)
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (!is_kind(tokens[i]) || !ascii_iequals(tokens[i], kNames[kind])) continue;
        hit = i + 1 < tokens.size() && !is_kind(tokens[i + 1]) ? tokens[i + 1] : std::string_view();
    }
    return hit;
}

std::string_view GameAudioHost::clash_win_speech(const tactical::combat::HeroClashData* data, uint32_t entry, bool first_won) {
    if (!data || entry >= data->entries.size()) return {};
    return first_won ? data->entries[entry].first_speech : data->entries[entry].second_speech;
}

std::string_view GameAudioHost::clash_conversation_line(uint32_t line) {
    return line < tactical::combat::kClashConversationLines ? tactical::combat::kClashConversationEvents[line] : std::string_view();
}

std::string_view GameAudioHost::weather_name(uint8_t type) {
    static constexpr const char* kNames[] = {"CLEAR", "RAIN", "SNOW", "SANDSTORM", "ASH"};  // LandModeClass::tLandWeather order
    return type < std::size(kNames) ? std::string_view(kNames[type]) : std::string_view("CLEAR");
}

bool GameAudioHost::base_attacked(bool victim_is_base, bool attacker_hostile, int32_t victim_owner, int32_t local_player,
                                  bool owner_is_ally, bool community_property) {
    if (!victim_is_base || !attacker_hostile || local_player < 0 || victim_owner < 0) return false;
    return victim_owner == local_player || (owner_is_ally && community_property);
}

std::string_view GameAudioHost::fire_event(std::string_view hardpoint_fire, std::string_view shooter_fire) {
    return hardpoint_fire.empty() ? shooter_fire : hardpoint_fire;
}

std::string_view GameAudioHost::terrain_name(uint32_t type) {
    static constexpr const char* kNames[] = {"Temperate", "Arctic", "Desert", "Forest", "Swamp", "Volcanic", "Urban", "Space"};  // 0x5e8770
    return type < std::size(kNames) ? std::string_view(kNames[type]) : std::string_view();
}

std::vector<GameAudioHost::CorruptionSlot> GameAudioHost::corruption_slots(const objects::GameObjectTypes& types,
                                                                          objects::TypeIndex planet_type) {
    static constexpr const char* kFields[3][4] = {
        {"Corruption_1_Type", "Corruption_1_Mission_Commencing_Speech_Event", "Corruption_1_Success_Speech_Event",
         "Corruption_1_Failure_Speech_Event"},
        {"Corruption_2_Type", "Corruption_2_Mission_Commencing_Speech_Event", "Corruption_2_Success_Speech_Event",
         "Corruption_2_Failure_Speech_Event"},
        {"Corruption_3_Type", "Corruption_3_Mission_Commencing_Speech_Event", "Corruption_3_Success_Speech_Event",
         "Corruption_3_Failure_Speech_Event"},
    };
    static constexpr const char* kBinks[3][2] = {  // #331
        {"Corruption_1_Success_Bink_Hologram_Name", "Corruption_1_Failure_Bink_Hologram_Name"},
        {"Corruption_2_Success_Bink_Hologram_Name", "Corruption_2_Failure_Bink_Hologram_Name"},
        {"Corruption_3_Success_Bink_Hologram_Name", "Corruption_3_Failure_Bink_Hologram_Name"},
    };
    std::vector<CorruptionSlot> out;
    if (planet_type >= types.size()) return out;
    for (const auto& f : kFields) {
        if (ascii_trim(types.get_string(planet_type, f[0])).empty()) continue;
        CorruptionSlot s;
        s.type = types.get_enum(planet_type, f[0]);
        s.commencing = std::string(ascii_trim(types.get_string(planet_type, f[1])));
        s.success = std::string(ascii_trim(types.get_string(planet_type, f[2])));
        s.failure = std::string(ascii_trim(types.get_string(planet_type, f[3])));
        s.success_bink = std::string(ascii_trim(types.get_string(planet_type, kBinks[&f - kFields][0])));
        s.failure_bink = std::string(ascii_trim(types.get_string(planet_type, kBinks[&f - kFields][1])));
        out.push_back(std::move(s));
    }
    return out;
}

std::string_view GameAudioHost::corruption_speech_event(std::span<const CorruptionSlot> slots, int32_t type, CorruptionSpeech kind) {
    for (const CorruptionSlot& s : slots) {  // 0x3716f0 / 0x3713d0 / 0x371450: slots 1, 2, 3 in order, the first match
        if (s.type != type) continue;
        switch (kind) {
        case CorruptionSpeech::Commencing: return s.commencing;
        case CorruptionSpeech::Success: return s.success;
        case CorruptionSpeech::Failure: return s.failure;
        }
    }
    return {};
}

std::string_view GameAudioHost::corruption_bink(std::span<const CorruptionSlot> slots, int32_t type, CorruptionSpeech kind) {
    for (const CorruptionSlot& s : slots) {  // 0x371650 / 0x371370: slots 1, 2, 3 in order, the first match
        if (s.type != type) continue;
        return kind == CorruptionSpeech::Success ? std::string_view(s.success_bink)
               : kind == CorruptionSpeech::Failure ? std::string_view(s.failure_bink)
                                                   : std::string_view{};
    }
    return {};
}

GameAudioHost::ObjectMute GameAudioHost::object_mute(bool stealthed, bool script_hidden, bool fogged) {
    (void)stealthed;  // retail tests the hide bit, the model's hide bit and fog, never stealth (a tint / alpha effect)
    ObjectMute m;
    m.hidden = script_hidden;
    m.inaudible = script_hidden || fogged;
    return m;
}

Vec3 GameAudioHost::position_of(uint64_t id) const {
    const auto it = positions_.find(id);
    return it == positions_.end() ? Vec3{} : it->second;
}

#ifdef ALAMO_GAME_HAVE_AUDIO

namespace {
audio::UnitOrder order_of(UnitResponse k) {
    switch (k) {
        case UnitResponse::Select: return audio::UnitOrder::Select;
        case UnitResponse::Move: return audio::UnitOrder::Move;  // #50 t02: the group line is GameAudio::unit_response's
        case UnitResponse::FleetMove: return audio::UnitOrder::FleetMove;
        case UnitResponse::Attack: return audio::UnitOrder::Attack;
        case UnitResponse::Guard: return audio::UnitOrder::Guard;
    }
    return audio::UnitOrder::Select;
}
}  // namespace

bool GameAudioHost::init(const GameData& data, AudioBackendKind kind, uint32_t seed, std::string* err) {
    rng_.seed(seed);
    if (kind == AudioBackendKind::Off) return true;
    db_ = std::make_unique<audio::AudioDatabase>();
    if (!db_->load(*data.files)) {
        if (err) *err = "SFXEventFiles.xml missing";
        db_.reset();
        return false;
    }
    game_data_ = std::make_unique<audio::GameAudioData>();
    game_data_->load(*data.files);
    // the health warning thresholds (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Health_Low_Warning family").
    health_low_ = data.db.constants().shared.health_low_percent_threshold.value_or(health_low_);  // GameConstants::shared
    health_critical_ = data.db.constants().get_float("Health_Critical_Percent_Threshold", health_critical_);
    audio::GameSampleConfig sc;
    if (data.vfs) sc.sfx_megs = audio::GameSampleSource::default_sfx_megs(*data.vfs, sc.language);
    samples_ = std::make_unique<audio::GameSampleSource>(*data.files, sc);
    if (kind == AudioBackendKind::Device) {
        std::string e;
        backend_ = audio::MiniaudioBackend::create(*samples_, audio::MiniaudioConfig{}, &e);
        if (!backend_) {
            if (err) *err = "device: " + e;
            return false;
        }
    } else {
        const audio::SampleSource* s = samples_.get();
        backend_ = std::make_unique<audio::NullBackend>([s](const audio::SampleRef& r) -> std::optional<double> {
            if (!s->exists(r)) return std::nullopt;
            return 1.0;  // [port] nominal length: the null backend only needs a deterministic duration
        });
    }
    system_ = std::make_unique<audio::AudioSystem>(*db_, *backend_, rng_);
    system_->on_speech_done([this](const std::string& event, bool) { speech_done_.push_back(event); });  // L1/S4 wave 1
    game_ = std::make_unique<audio::GameAudio>(*system_, *game_data_, rng_);
    game_->set_object_query([this](uint64_t owner) -> std::optional<audio::AudioSystem::ObjectAudio> {
        const auto it = positions_.find(owner);
        if (it == positions_.end()) return std::nullopt;
        audio::AudioSystem::ObjectAudio a;
        a.position = it->second;
        a.audible = inaudible_.find(owner) == inaudible_.end();  // §3.5 item 8: fog / hidden mute, no stop (#225)
        a.hidden = hidden_.find(owner) != hidden_.end();          // legacy docs/re/AUDIO.md §1.6: a cinematic unmutes fog only
        return a;
    });
    return true;
}

const audio::UnitSounds& GameAudioHost::sounds(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    auto it = sounds_.find(t);
    if (it != sounds_.end()) return *it->second;
    return *sounds_.emplace(t, std::make_unique<audio::UnitSounds>(type_sounds(types, t))).first->second;
}

audio::UnitSounds GameAudioHost::type_sounds(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    audio::UnitSounds out;
    audio::UnitSounds* s = &out;
    if (t != objects::kNone && t < types.size()) {
        static constexpr const char* kTags[audio::kUnitOrderCount] = {
            "SFXEvent_Select",     "SFXEvent_Move",        "SFXEvent_Fleet_Move", "SFXEvent_Attack",       "SFXEvent_Guard",
            "",                    "",                     "",                    "",                      "",  // #50 t02: retail-unused
            "SFXEvent_Group_Move", "SFXEvent_Group_Attack", "SFXEvent_Assist_Move", "SFXEvent_Assist_Attack"};
        for (size_t i = 0; i < audio::kUnitOrderCount; ++i) s->response[i] = std::string(types.get_string(t, kTags[i]));
        s->unit_lost = std::string(types.get_string(t, "SFXEvent_Unit_Lost"));
        // #50 t02: the resolvers' non-hero-ability variants (GameAudio::unit_response picks them).
        s->select_with_non_hero_ability = std::string(types.get_string(t, "SFXEvent_Select_With_Non_Hero_Ability"));
        s->move_with_non_hero_ability = std::string(types.get_string(t, "SFXEvent_Move_With_Non_Hero_Ability"));
        s->attack_with_non_hero_ability = std::string(types.get_string(t, "SFXEvent_Attack_With_Non_Hero_Ability"));
        s->fire = std::string(types.get_string(t, "SFXEvent_Fire"));
        s->death_start = std::string(types.get_string(t, "Death_SFXEvent_Start_Die"));
        s->death_end = std::string(types.get_string(t, "Death_SFXEvent_End_Die"));
        s->ambient_loop = std::string(types.get_string(t, "SFXEvent_Ambient_Loop"));
        s->ambient_moving = std::string(types.get_string(t, "SFXEvent_Ambient_Moving"));
        // #49: the delay between two ambient-moving one-shots (5-10 s for the fighters' fly-bys). Without them the timer
        // drew 0 and every moving fighter restarted its fly-by every frame, starving the other sounds of voices.
        s->ambient_moving_min_seconds = types.get_float(t, "SFXEvent_Ambient_Moving_Min_Delay_Seconds");
        s->ambient_moving_max_seconds = types.get_float(t, "SFXEvent_Ambient_Moving_Max_Delay_Seconds");
        s->engine_idle_loop = std::string(types.get_string(t, "SFXEvent_Engine_Idle_Loop"));
        s->engine_moving_loop = std::string(types.get_string(t, "SFXEvent_Engine_Moving_Loop"));
        s->engine_cinematic_focus_loop = std::string(types.get_string(t, "SFXEvent_Engine_Cinematic_Focus_Loop"));
        s->projectile_detonate = std::string(types.get_string(t, "Projectile_SFXEvent_Detonate"));
    }
    return out;
}

void GameAudioHost::ui(std::string_view event) {
    if (game_ && !event.empty() && game_->gui_sfx(event)) ++stats_.ui;
}

void GameAudioHost::speech(std::string_view event) {
    if (game_ && !event.empty() && game_->speech(event)) ++stats_.speech;
}

uint32_t GameAudioHost::hologram_speech(std::string_view event) {
    if (!game_ || event.empty()) return 0;
    const uint32_t ticket = game_->speech(event);
    if (ticket != 0) ++stats_.speech;
    return ticket;
}

bool GameAudioHost::speech_pending(uint32_t ticket) const { return system_ && ticket != 0 && system_->speech_pending(ticket); }

std::string GameAudioHost::current_speech() const { return system_ ? system_->current_speech() : std::string{}; }

void GameAudioHost::faction_sfx(std::string_view faction_tag) {
    if (!game_) return;
    ++stats_.feedback;
    game_->faction_sfx(faction_tag);
}

void GameAudioHost::battle_pending(bool land) {
    if (!game_) return;
    ++stats_.battle_pending;
    pending_played_ = true;
    game_->battle_pending(land);
}

void GameAudioHost::set_tutorial_player(bool on) {
    if (system_) system_->set_hud_vo_blocked(on);
}

void GameAudioHost::set_fog_test(std::function<bool(uint64_t)> hidden) {
    if (!game_) return;
    if (!hidden) {
        game_->set_position_fogged({});
        return;
    }
    game_->set_position_fogged([h = std::move(hidden)](const Vec3&, uint64_t parent) { return parent != 0 && h(parent); });
}

void GameAudioHost::galactic_resume() {
    if (!game_ || scene_ != MusicScene::Galactic) return;
    pending_played_ = false;
    game_->enter_galactic();
}

void GameAudioHost::movie_started(bool movie_music, bool halt_music) {
    if (!game_) return;
    if (halt_music) {
        game_->halt_game_music();
        movie_halted_ = true;
        movie_music_on_ = false;
        ++stats_.movie_halts;
    }
    if (movie_music && !halt_music) {  // [port] a halted movie plays no music of its own
        game_->movie_music(kCreditsMusicEvent);
        if (system_ && system_->music_mode() == audio::music_mode::kMovie) {
            movie_music_on_ = true;
            ++stats_.movie_music;
        }
    }
}

void GameAudioHost::movie_cue(std::string_view music_event) {
    if (!game_ || music_event.empty()) return;
    const bool before = system_ && system_->music_mode() == audio::music_mode::kMovieCue;
    game_->movie_music_cue(music_event);
    ++stats_.movie_cues;
    if (system_ && system_->music_mode() == audio::music_mode::kMovieCue && !before) movie_music_on_ = true;
}

void GameAudioHost::movie_ended() {
    if (!game_) return;
    if (movie_music_on_ && game_->movie_music_end()) ++stats_.movie_restores;
    movie_music_on_ = false;
    if (movie_halted_) {  // Halt_Game_Music: the silence ends with the movie, nothing else started meanwhile
        movie_halted_ = false;
        if (system_ && system_->current_music().empty()) {
            system_->resume_mode_based_music(false);
            ++stats_.movie_restores;
        }
    }
}

uint32_t GameAudioHost::options_sfx_test() { return game_ ? game_->sfx_2d("GUI_Audio_Options_SFX_Test") : 0u; }
bool GameAudioHost::options_speech_test() { return game_ && game_->audio().play_speech_file("Test_Speech_ENG.MP3"); }
void GameAudioHost::options_test_stop() {
    if (game_) game_->audio().stop_speech_stream();
}

void GameAudioHost::negative_feedback() {
    if (!game_) return;
    ++stats_.feedback;
    game_->negative_feedback();
}

void GameAudioHost::unit_response(const objects::GameObjectTypes& types, objects::TypeIndex type, uint64_t object, UnitResponse kind,
                                  bool group, int32_t owner, uint32_t dest_fields, int32_t hardpoint_kind, bool non_hero_ability,
                                  std::span<const AssistCandidate> assist, const ResponseResolve& resolve) {
    if (!game_) return;
    // The mode's "excluded set" = the retreat coordinator's retreating units (STRATEGIC_GAPS §7.4 [M]): no response.
    if (owner >= 0 && owner == retreating_player_) {
        ++stats_.excluded;
        return;
    }
    const audio::UnitOrder order = order_of(kind);
    uint32_t lead = 0;         // the response's instance (0: none started)
    bool overridden = false;  // a hard point or field line was chosen: it replaces the rest of the chain, started or not
    const auto play_override = [&](std::string_view line) {
        audio::UnitSounds s = sounds(types, type);
        s.response[static_cast<size_t>(order)] = std::string(line);
        lead = game_->unit_response(object, s, order, position_of(object), false);
        overridden = true;
    };
    // ledger: consumes GameObjectType.SFXEvent_Attack_Hardpoint
    if (kind == UnitResponse::Attack && hardpoint_kind >= 0 && hardpoint_kind < 13 && type != objects::kNone && type < types.size())
        if (const std::string_view ev = hardpoint_kind_event(types.get_list(type, "SFXEvent_Attack_Hardpoint"),
                                                             static_cast<uint8_t>(hardpoint_kind));
            !ev.empty())
            play_override(ev);  // step 1 of the response chain: the hard point line first
    if (!overridden && kind == UnitResponse::Move)
        if (const std::string_view tag = move_into_field_tag(dest_fields); !tag.empty())
            if (const std::string_view ev = types.get_string(type, tag); !ev.empty())
                play_override(ev);  // the field line replaces the move response (0x3738b0), before the group line
    if (!overridden) {
        // #327 t03 (0x373820, the resolvers 0x3739a0 / 0x373700 / 0x3738b0 [H]): GameAudio::unit_response takes the group
        // line first, then the variant, then the plain line; the resolver's choice goes into that plain slot.
        audio::UnitSounds s = sounds(types, type);
        bool variant = non_hero_ability;
        if (kind == UnitResponse::Select || kind == UnitResponse::Move || kind == UnitResponse::Attack) {
            using Exit = ResponseResolve::Exit;
            std::string& plain = s.response[static_cast<size_t>(order)];
            if (resolve.exit != Exit::Normal) variant = false;
            if (resolve.exit == Exit::MoveLine) plain = s.response[static_cast<size_t>(audio::UnitOrder::Move)];
            else if (resolve.exit == Exit::Silent) plain.clear();
            else if (resolve.exit == Exit::Normal && resolve.plain_source_type < types.size())
                if (const std::string& line = sounds(types, resolve.plain_source_type).response[static_cast<size_t>(order)];
                    !line.empty())
                    plain = line;  // the member's plain line before the speaker's
            // ledger: consumes GameObjectType.SFXEvent_Attack_Override
            if (kind == UnitResponse::Attack && resolve.attack_target < types.size() && type < types.size()) {
                const auto known = [this](std::string_view e) { return system_->database().find_sfx(e) != audio::kNoEvent; };
                if (const std::string_view ev = attack_override_event(types.get_list(type, "SFXEvent_Attack_Override"),
                                                                      types.name(resolve.attack_target), known);
                    !ev.empty()) {
                    plain = std::string(ev);  // before the resolver and its exits, after the group line
                    variant = false;
                }
            }
        }
        lead = game_->unit_response(object, s, order, position_of(object), group, variant);
    }
    if (lead == 0) return;
    ++stats_.responses;
    // #50 t02 (0x44547 / 0x44753 [H]): the assist step, after whichever line started.
    if (kind != UnitResponse::Move && kind != UnitResponse::Attack) return;
    const size_t pick = pick_assist(assist, object, rng_);
    if (pick == SIZE_MAX) return;
    const AssistCandidate& assistant = assist[pick];
    if (assistant.type == type || assistant.vehicle_thief || assistant.type == objects::kNone || assistant.type >= types.size())
        return;
    const audio::UnitOrder assist_order = kind == UnitResponse::Move ? audio::UnitOrder::AssistMove : audio::UnitOrder::AssistAttack;
    const std::string& line = sounds(types, assistant.type).response[static_cast<size_t>(assist_order)];
    if (!line.empty() && system_->set_chain_override(lead, line)) ++stats_.assists;
}

void GameAudioHost::battle_end(bool won, std::string_view other_faction) {
    if (!game_) return;
    game_->tactical_result_music(won, other_faction);  // modes 9 / 10 (MCX4_T13_RE_ANSWERS)
    ++stats_.battle_end_music;
}

void GameAudioHost::sim_tick() {
    if (game_) game_->sim_tick();
}

void GameAudioHost::music(MusicScene scene, std::string_view faction, bool space, std::string_view environment) {
    if (!game_) return;
    if (!faction.empty()) game_->set_local_faction(faction);
    if (scene == scene_) return;
    const MusicScene before = scene_;
    scene_ = scene;
    const bool pending = pending_played_;
    pending_played_ = false;
    ++stats_.scenes;
    if (before == MusicScene::Battle || before == MusicScene::Galactic) game_->leave_mode();
    // aud8 t05: object positions are fed only during battles; the battle's are dropped with it, so a later Lua
    // Play_SFX_Event (galactic, front end) is not placed where its object id was in the battle.
    if (before == MusicScene::Battle) positions_.clear();
    switch (scene) {
        case MusicScene::None: game_->leave_mode(); break;
        case MusicScene::MainMenu: game_->enter_front_end(); break;
        case MusicScene::Galactic: game_->enter_galactic(); break;
        case MusicScene::LoadScreen:
            if (!pending) game_->battle_pending(!space);  // the prompt played it already
            game_->battle_load_screen(true);
            break;
        case MusicScene::Battle: {
            game_->battle_load_screen(false);
            audio::TacticalSetup ts;
            ts.land = !space;
            ts.environment = std::string(environment);
            game_->enter_tactical(ts);
            break;
        }
    }
}

void GameAudioHost::set_listener(const Vec3& eye, const Vec3& look_at, bool cinematic, bool fog_skip) {
    if (!game_) return;
    Vec3 f{look_at.x - eye.x, look_at.y - eye.y, look_at.z - eye.z};
    const float len = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
    f = len > 0.0f ? Vec3{f.x / len, f.y / len, f.z / len} : Vec3{0.0f, 1.0f, 0.0f};
    audio::CameraState c;
    c.position = eye;
    c.look_at = look_at;
    c.forward = f;
    c.up = {0.0f, 0.0f, 1.0f};
    c.cinematic = cinematic;
    c.fog_skip = fog_skip;
    game_->set_camera(c);
}

// --- OI host: audio game-state flags and the device latency ---
void GameAudioHost::set_flags(bool modal, bool attract) {
    if (modal == modal_ && attract == attract_) return;
    if (attract && !attract_) ++stats_.attract_starts;
    const bool attract_changed = attract != attract_;
    modal_ = modal;
    gui_only_ = attract;  // #226 (retail answer on #205): the attract demo's start sets +0x94, its end clears it
    attract_ = attract;
    ++stats_.flag_changes;
    if (!system_) return;
    system_->set_modal_dialog(modal);
    system_->set_gui_only(gui_only_);
    system_->set_attract_mode(attract);
    // STRATEGIC_GAPS §7.4: the music lock is set when the attract loop starts and cleared by the front-end action that
    // ends it [port: the attract demo ending]; while set, unforced front-end (mode 13) music is refused.
    if (attract_changed) system_->set_music_lock(attract);
}

double GameAudioHost::output_latency_seconds() const { return backend_ ? backend_->output_latency_seconds() : 0.0; }
// --- end OI host ---

void GameAudioHost::set_volumes(float master, float sfx, float speech, float music) {
    if (!system_) return;
    system_->set_bus_level(audio::AudioBus::Master, master);
    system_->set_bus_level(audio::AudioBus::Sfx, sfx);
    system_->set_bus_level(audio::AudioBus::Speech, speech);
    system_->set_bus_level(audio::AudioBus::Music, music);
}

void GameAudioHost::update(double dt) {
    if (game_ && app_active_) game_->update(dt);  // step 14 runs only while the application is active
}

bool GameAudioHost::structure_music(std::string_view type_name, bool alt, bool shift) {
    if (!system_ || !alt || !shift) return false;
    const auto type_is = [&](const char* a, const char* b) { return ascii_iequals(type_name, a) || ascii_iequals(type_name, b); };
    // [name-ok: the original compares these literal type and event names in 0x44890; the shipped data has no field for them]
    const char* event = type_is("Ground_Hutt_Palace_E", "Ground_Hutt_Palace_R") ? "Structure_Hutt_Palace_Music_Event"
                        : type_is("Ground_Cantina_E", "Ground_Cantina_R")      ? "Structure_Cantina_Music_Event"
                                                                                 : nullptr;
    if (!event) return false;
    // [port] tier 3: the original's "no mode" is -1 and its mode 0 (the debug list) is a real mode; the port's mode 0
    // means none. The debug list never plays in a game, so both read as "none" here.
    const uint8_t m = system_->music_mode();
    return system_->play_music(event, m == audio::music_mode::kNone ? audio::music_mode::kTacticalAmbient : m, false, true);
}

bool GameAudioHost::corruption_speech(CorruptionSpeech kind, std::span<const CorruptionSlot> slots, int32_t type) {
    if (!game_ || !system_) return false;
    const std::string_view event = corruption_speech_event(slots, type, kind);
    if (kind == CorruptionSpeech::Commencing) {
        if (event.empty()) {
            // ledger: consumes Faction.SFXEvent_Tactical_Corruption_Mission_Commencing
            faction_sfx("SFXEvent_Tactical_Corruption_Mission_Commencing");
            return true;
        }
        game_->conversations().cancel_all();  // the SFX and speech conversations, then all speech (legacy docs/re/AUDIO.md §9.7)
        system_->stop_all_speech();
    }
    if (event.empty()) return false;
    const uint64_t before = stats_.speech;
    speech(event);
    return stats_.speech != before;
}

void GameAudioHost::planet_revealed() {
    if (!game_ || !db_) return;
    const std::string& event = db_->constants().sfx_planet_revealed;
    if (event.empty()) return;
    ++stats_.planet_reveals;
    ui(event);
}

void GameAudioHost::set_app_active(bool active) {
    if (active == app_active_) return;
    app_active_ = active;
    if (!active) ++stats_.deactivations;
    if (!system_) return;
    if (active) {
        system_->resume_music();
        system_->resume_sfx_speech();  // #227
    } else {
        system_->pause_music();
        system_->pause_sfx_speech();  // #227 (retail answer on #205): SFX and speech voices held, GUI SFX queue
    }
}

uint32_t GameAudioHost::production(const objects::GameObjectTypes& types, objects::TypeIndex type, Production kind, bool tactical) {
    if (!game_ || type == objects::kNone || type >= types.size()) return 0;
    uint32_t id = 0;
    const std::array<std::string_view, 3> tags = production_tags(kind, tactical);
    // ledger: consumes GameObjectType.SFXEvent_Tactical_Build_Started
    // ledger: consumes GameObjectType.SFXEvent_Tactical_Build_Complete
    for (size_t i = 0; i < tags.size(); ++i) {
        // ledger: consumes GameObjectType.SFXEvent_Tactical_Build_Cancelled
        const std::string_view ev = tags[i].empty() ? std::string_view() : types.get_string(type, tags[i]);
        if (ev.empty()) continue;
        id = i == 0 ? game_->speech(ev) : game_->gui_sfx(ev);  // the Build_Speech_* line is speech (queued)
        if (id) ++stats_.production_sfx;
        break;
    }
    if (kind == Production::Complete && !tactical) {  // no build music in a battle [port: as before]
        const std::string_view music = types.get_string(type, "Build_Music_Completed");
        if (!music.empty()) {
            game_->build_complete(music);  // mode 4, the previous music resumes after it
            ++stats_.build_music;
        }
    }
    return id;
}

uint32_t GameAudioHost::fleet_departure(bool local_owner, bool local_sees) {
    if (!game_ || !(local_owner || local_sees)) return 0;
    const uint32_t id = game_->gui_sfx(kFleetHyperspaceEvent);
    if (id) ++stats_.fleet_jumps;
    return id;
}

void GameAudioHost::campaign_end(bool won, std::string_view enemy_faction) {
    if (!game_) return;
    // mcx4 t13 (MCX4_T13_RE_ANSWERS "Faction.Music_Event_Strategic_Win family" [H]): retail never reads the faction's
    // Music_Event_Strategic_Win / _Lose; the end dialogs play Audio.xml Music_Event_Battle_End_Summary_Screen_<Win/Lose>
    // in music mode 16 (0x87770 / 0x88050). The winner's faction no longer picks a row.
    (void)enemy_faction;
    game_->battle_summary_screen(won);
    ++stats_.campaign_end_music;
}

void GameAudioHost::set_log_limit(size_t limit) {
    if (system_) system_->set_log_limit(limit);
}

void GameAudioHost::apply_presentation(const std::vector<lua::PresentationEvent>& events, uint32_t* next_seq) {
#ifdef ALAMO_GAME_HAVE_LUA_AUDIO
    if (game_ && next_seq)
        apply_presentation_audio(*game_, events, next_seq, [this](int32_t id) -> std::optional<Vec3> {
            const auto it = positions_.find(static_cast<uint64_t>(id));
            if (it == positions_.end()) return std::nullopt;
            return it->second;
        });
#else
    (void)events;
    (void)next_seq;
#endif
}

#else  // no engine/audio: inactive host

bool GameAudioHost::init(const GameData&, AudioBackendKind kind, uint32_t seed, std::string* err) {
    rng_.seed(seed);
    if (kind != AudioBackendKind::Off && err) *err = "built without engine/audio";
    return kind == AudioBackendKind::Off;
}
const audio::UnitSounds& GameAudioHost::sounds(const objects::GameObjectTypes&, objects::TypeIndex) {
    static const audio::UnitSounds none;
    return none;
}
void GameAudioHost::ui(std::string_view) {}
void GameAudioHost::speech(std::string_view) {}
uint32_t GameAudioHost::hologram_speech(std::string_view) { return 0; }
bool GameAudioHost::speech_pending(uint32_t) const { return false; }
std::string GameAudioHost::current_speech() const { return {}; }
void GameAudioHost::faction_sfx(std::string_view) {}
void GameAudioHost::negative_feedback() {}
uint32_t GameAudioHost::options_sfx_test() { return 0; }
bool GameAudioHost::options_speech_test() { return false; }
void GameAudioHost::options_test_stop() {}
void GameAudioHost::battle_pending(bool) { pending_played_ = true; }  // same bookkeeping as with audio
void GameAudioHost::galactic_resume() { pending_played_ = false; }
void GameAudioHost::set_tutorial_player(bool) {}
void GameAudioHost::set_fog_test(std::function<bool(uint64_t)>) {}
void GameAudioHost::movie_started(bool movie_music, bool halt_music) {  // same bookkeeping as with audio (no music here)
    movie_halted_ = halt_music;
    movie_music_on_ = movie_music && !halt_music;
}
void GameAudioHost::movie_cue(std::string_view) {}
void GameAudioHost::movie_ended() { movie_music_on_ = movie_halted_ = false; }
void GameAudioHost::unit_response(const objects::GameObjectTypes&, objects::TypeIndex, uint64_t, UnitResponse, bool, int32_t, uint32_t,
                                  int32_t, bool, std::span<const AssistCandidate>, const ResponseResolve&) {}
void GameAudioHost::battle_tick(const sim::TacticalBattle&, const objects::ObjectStore&, const objects::GameObjectTypes&, int32_t,
                                const std::function<bool(objects::ObjectId)>&) {}
void GameAudioHost::battle_end(bool, std::string_view) {}
void GameAudioHost::tsw_audio(std::span<const TswCue>, const objects::GameObjectTypes&) {}
void GameAudioHost::sim_tick() {}
uint32_t GameAudioHost::animation_sounds(std::span<const AnimSound>) { return 0; }
uint32_t GameAudioHost::spin_away_deaths(std::span<const SpinDeath>, const objects::GameObjectTypes&) { return 0; }
uint32_t GameAudioHost::unit_died(const objects::GameObjectTypes&, objects::ObjectId, objects::TypeIndex, const Vec3&, bool, int32_t,
                                  uint64_t) {
    return 0;
}
bool GameAudioHost::unit_sighted(const objects::GameObjectTypes&, objects::TypeIndex, bool) { return false; }
uint32_t GameAudioHost::death_clone_ends(const objects::ObjectStore&, const objects::GameObjectTypes&, bool) { return 0; }
uint32_t GameAudioHost::self_destruct_lines(std::span<const SelfDestructCue>) { return 0; }
uint32_t GameAudioHost::weapon_fired(uint64_t, std::string_view, std::string_view, const Vec3&) { return 0; }
void GameAudioHost::weather(std::string_view, float, bool) {}
bool GameAudioHost::combat(bool, bool, const Vec3&) { return false; }
void GameAudioHost::super_weapon_report(bool) { battle_reported_ = true; }
void GameAudioHost::music(MusicScene scene, std::string_view, bool, std::string_view) {
    if (scene != scene_) pending_played_ = false;
    scene_ = scene;
}
void GameAudioHost::set_listener(const Vec3&, const Vec3&, bool, bool) {}
void GameAudioHost::set_flags(bool modal, bool attract) {  // same bookkeeping as with audio
    if (modal == modal_ && attract == attract_) return;
    if (attract && !attract_) ++stats_.attract_starts;
    modal_ = modal;
    gui_only_ = attract;
    attract_ = attract;
    ++stats_.flag_changes;
}
double GameAudioHost::output_latency_seconds() const { return 0.0; }
void GameAudioHost::set_volumes(float, float, float, float) {}
void GameAudioHost::update(double) {}
bool GameAudioHost::structure_music(std::string_view, bool, bool) { return false; }
bool GameAudioHost::corruption_speech(CorruptionSpeech, std::span<const CorruptionSlot>, int32_t) { return false; }
void GameAudioHost::planet_revealed() {}
void GameAudioHost::set_app_active(bool active) {  // same bookkeeping as with audio
    if (active == app_active_) return;
    app_active_ = active;
    if (!active) ++stats_.deactivations;
}
uint32_t GameAudioHost::production(const objects::GameObjectTypes&, objects::TypeIndex, Production, bool) { return 0; }
uint32_t GameAudioHost::fleet_departure(bool, bool) { return 0; }
void GameAudioHost::campaign_end(bool, std::string_view) {}
void GameAudioHost::set_log_limit(size_t) {}
void GameAudioHost::apply_presentation(const std::vector<lua::PresentationEvent>&, uint32_t*) {}

#endif

// Shared by both builds: production() is a no-op without engine/audio.
void GameAudioHost::on_events(const sim::PresentationEvents& events, const objects::GameObjectTypes& types, int32_t local_player) {
    using K = sim::PresentationEventKind;
    for (const sim::PresentationEvent& e : events) {
        if (e.kind == K::UnitDied) {  // #327 t06: every player's death; Unit_Lost for the local player's
            if (e.type < 0 || static_cast<size_t>(e.type) >= types.size()) continue;
            const uint64_t clone = e.clone != objects::kNoObjectId ? static_cast<uint64_t>(e.clone) : 0u;
            // #357: a spin-away clone's phase 1 plays no Death_SFXEvent_Start_Die (its SpinAwayEnded does)
            if (unit_died(types, e.object, static_cast<objects::TypeIndex>(e.type), Vec3{e.x, e.y, e.z},
                          local_player >= 0 && e.player == local_player, e.spin ? -1 : e.clone_type, clone) != 0)
                ++stats_.deaths;
            continue;
        }
        if (e.kind == K::SpinAwayEnded) {  // #357: the wreck's end (0x58d430 -> 0x58cf90 phase 0 [H]): the clone's Start_Die
            if (e.clone_type < 0 || static_cast<size_t>(e.clone_type) >= types.size() || e.clone == objects::kNoObjectId) continue;
            const auto clone = static_cast<uint64_t>(e.clone);
            if (unit_died(types, e.clone, static_cast<objects::TypeIndex>(e.clone_type), Vec3{e.x, e.y, e.z}, false, e.clone_type, clone) != 0)
                ++stats_.deaths;
            continue;
        }
        if (local_player < 0 || e.player != local_player || e.type < 0) continue;
        const auto t = static_cast<objects::TypeIndex>(e.type);
        switch (e.kind) {
            case K::ProductionBegin: production(types, t, Production::Begin, true); break;
            case K::ProductionCanceled: production(types, t, Production::Cancel, true); break;
            case K::ProductionCompleted: production(types, t, Production::Complete, true); break;
            case K::HangarLaunch:  // #50 t06 (STATION_HANGARS_SOUND §2.5 [H]): 2D, the local faction's line
                faction_sfx("Reinforcements_Enroute_SFXEvent");
                ++stats_.hangar_enroute_lines;
                break;
            case K::UnitDied:
            case K::SpinAwayEnded: break;  // above
        }
    }
}

std::array<std::string_view, 3> GameAudioHost::production_tags(Production kind, bool tactical) {
    switch (kind) {
        case Production::Begin:
            return {"Build_Speech_Underway", tactical ? "SFXEvent_Tactical_Build_Started" : "", "SFXEvent_Build_Started"};
        case Production::Cancel:
            return {"Build_Speech_Stopped", tactical ? "SFXEvent_Tactical_Build_Cancelled" : "", "SFXEvent_Build_Cancelled"};
        case Production::Complete:
            return {"Build_Speech_Completed", tactical ? "SFXEvent_Tactical_Build_Complete" : "", "SFXEvent_Build_Complete"};
    }
    return {};
}

std::string_view GameAudioHost::production_tag(Production kind) {
    switch (kind) {
        case Production::Begin: return "SFXEvent_Build_Started";
        case Production::Cancel: return "SFXEvent_Build_Cancelled";
        case Production::Complete: return "SFXEvent_Build_Complete";
    }
    return {};
}

// Shared by both builds: the same bookkeeping with and without engine/audio (nothing reads it without).
void GameAudioHost::battle_reset() {
    last_serial_ = 0;
    delayed_shots_.clear();   // trl2 t08
    hardpoint_fire_.clear();  // hardpoint indices are per battle
    victory_seen_ = false;    // mcx4 t13 batch D
    last_retreater_ = -1;     // mcx4 t13 batch E
    base_shield_state_.clear();  // mcx4 t13 batch I
    unit_room_ = true;           // mcx4 t13 batch J
    strike_avail_.clear();       // mcx4 t13 batch M
    sighted_.clear();            // mcx4 t13 batch N
    spotted_types_.clear();
    enemy_spotted_done_ = false;
    land_damage_stage_.clear();  // mcx4 t13 batch O
    pad_loops_.clear();          // mcx4 t13 batch P
    spun_.clear();               // mcx4 t13 batch Q
    death_clones_.clear();       // #61
    death_clones_ended_.clear();
    self_destructs_.clear();
    tsw_approach_.clear();       // mcx4 t13 batch S
    point_progress_.clear();     // mcx4 t13 batch U
    turret_turn_.clear();        // mcx4 t13
    ability_loop_.clear();       // mcx4 t13 (the battle's objects and their sounds go with it)
    intro_decided_ = false;   // a new battle decides its intro again
    object_events_reset();    // aud1 t05
    intro_frame_ = 0;
    have_serial_ = false;
    spawned_.clear();
    inaudible_.clear();
    hidden_.clear();
    battle_reported_ = false;
    clash_ends_seen_ = 0;
    clash_lines_seen_ = 0;
    upgrades_seen_ = 0;
    cp_timer_ = -1;
    retreating_player_ = -1;
}

void GameAudioHost::set_object_positions(std::vector<std::pair<uint64_t, Vec3>> positions) {
    positions_.clear();
    for (const auto& [id, p] : positions) positions_[id] = p;
}

std::vector<std::string> GameAudioHost::take_speech_done() {
    std::vector<std::string> v;
    v.swap(speech_done_);
    return v;
}

GameAudioHost::GameAudioHost() = default;
GameAudioHost::~GameAudioHost() {
    game_.reset();    // GameAudio references the system, the data and the RNG
    system_.reset();  // before the backend / database / samples it references
    backend_.reset();
}

}  // namespace alamo::game
