#include "alamo/game/game_audio_host.hpp"

#include <map>

#include "alamo/core/ascii.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"  // c_atof
#ifdef ALAMO_GAME_HAVE_AUDIO
#include "alamo/audio/audio_db.hpp"
#include "alamo/audio/audio_system.hpp"
#include "alamo/audio/game_audio.hpp"
#include "alamo/audio/game_audio_data.hpp"

namespace alamo::game {
namespace {
Vec3 v3(const tactical::Vec3& v) { return {v.x, v.y, v.z}; }
}  // namespace

uint32_t GameAudioHost::animation_sounds(std::span<const AnimSound> list) {
    if (!game_) return 0;
    uint32_t n = 0;
    for (const AnimSound& a : list)
        if (!a.event.empty() && game_->object_sfx(a.object, a.event, a.position) != 0) ++n;
    stats_.anim_sounds += n;
    return n;
}

uint32_t GameAudioHost::self_destruct_lines(std::span<const SelfDestructCue> counting) {
    if (!game_) return 0;
    uint32_t n = 0;
    std::map<int64_t, std::string> now;
    for (const SelfDestructCue& c : counting) {
        if (c.event.empty()) continue;
        const int64_t key = static_cast<int64_t>(c.object);
        if (self_destructs_.find(key) == self_destructs_.end() && game_->object_sfx(c.object, c.event, c.position) != 0) ++n;
        now.emplace(key, std::string(c.event));
    }
    for (const auto& [id, ev] : self_destructs_)
        if (now.find(id) == now.end()) game_->stop_object_sfx(static_cast<uint64_t>(id), ev);
    self_destructs_ = std::move(now);
    stats_.anim_sounds += n;
    return n;
}

uint32_t GameAudioHost::spin_away_deaths(std::span<const SpinDeath> deaths, const objects::GameObjectTypes& types) {
    if (!game_) return 0;
    uint32_t n = 0;
    for (const SpinDeath& d : deaths) {
        if (d.type == objects::kNone || d.type >= types.size() || !spun_.insert(d.object).second) continue;
        // ledger: consumes GameObjectType.Spin_Away_On_Death_SFXEvent_Start_Die
        const std::string_view ev = types.get_string(d.type, "Spin_Away_On_Death_SFXEvent_Start_Die");
        if (!ev.empty() && game_->object_sfx(d.object, ev, d.position) != 0) ++n;
    }
    stats_.anim_sounds += n;
    return n;
}

uint32_t GameAudioHost::unit_died(const objects::GameObjectTypes& types, objects::ObjectId object, objects::TypeIndex type,
                                  const Vec3& position, bool local_owner, int32_t clone_type, uint64_t clone) {
    if (!game_) return 0;
    const std::string_view start =
        clone_type >= 0 && static_cast<size_t>(clone_type) < types.size() ? sounds(types, static_cast<objects::TypeIndex>(clone_type)).death_start
                                                                          : std::string_view();
    const uint32_t id = game_->unit_death(static_cast<uint64_t>(object), start, position, clone);
    const audio::UnitSounds& s = sounds(types, type);
    if (local_owner && !s.unit_lost.empty() && game_->sfx_2d(s.unit_lost) != 0) ++stats_.unit_lost_lines;
    return id;
}

bool GameAudioHost::unit_sighted(const objects::GameObjectTypes& types, objects::TypeIndex type, bool enemy) {
    if (!game_ || type == objects::kNone || type >= types.size()) return false;
    bool played = false;
    // ledger: consumes GameObjectType.Play_SFXEvent_On_Sighting
    if (types.get_bool(type, "Play_SFXEvent_On_Sighting") && spotted_types_.insert(static_cast<int32_t>(type)).second) {
        played = game_->unit_type_spotted(types.raw().types().name[type]) != 0;
    } else if (!enemy_spotted_done_ && enemy) {
        enemy_spotted_done_ = true;
        played = game_->enemy_spotted() != 0;
    }
    if (played) ++stats_.sighting_lines;
    return played;
}

void GameAudioHost::weather(std::string_view type, float intensity, bool local_affected) {
    if (game_) game_->set_weather(type, intensity, local_affected);
}

bool GameAudioHost::combat(bool local_involved, bool local_base_attacked, const Vec3& victim) {
    if (!game_ || (!local_involved && !local_base_attacked)) return false;
    audio::CombatEvent ce;
    ce.local_player_involved = local_involved;
    ce.local_base_attacked = local_base_attacked;
    const bool announced = game_->combat(ce);
    ++stats_.combat_notes;
    if (announced) base_pings_.push_back(victim);  // #479: the radar ping shares the announcement's gate
    return announced;
}

void GameAudioHost::super_weapon_report(bool present) {
    const bool first = !battle_reported_;
    battle_reported_ = true;
    if (game_) game_->set_super_weapon_present(present, first);
}

void GameAudioHost::tsw_audio(std::span<const TswCue> cues, const objects::GameObjectTypes& types) {
    if (!game_) return;
    for (const TswCue& c : cues) {
        if (c.type == objects::kNone || c.type >= types.size()) continue;
        const uint64_t id = static_cast<uint64_t>(c.object);
        const Vec3 p = v3(c.position);
        switch (c.kind) {
            case TswCue::Kind::Firing:
                game_->object_sfx(id, types.get_string(c.type, "TSW_SFXEvent_Activate_Voice"), p);
                game_->object_sfx(id, types.get_string(c.type, "TSW_SFXEvent_Weapon_Power_Up"), p);
                game_->super_weapon_activation(types.get_string(c.type, "TSW_MusicEvent_Activation_Start"));
                ++stats_.tsw_activations;
                break;
            case TswCue::Kind::AttackAnim:
                game_->weapon_fire(id, sounds(types, c.type).fire, p);
                ++stats_.tsw_fires;
                break;
            case TswCue::Kind::PlanetDestroyed:
                game_->unit_death(id, sounds(types, c.type).death_start, p);
                ++stats_.tsw_planet_deaths;
                break;
            case TswCue::Kind::LobChargeup:  // S8 t31
                game_->object_sfx(id, types.get_string(c.type, "Lobbing_Superweapon_SFXEvent_Chargeup"), p);
                ++stats_.lob_chargeups;
                break;
            case TswCue::Kind::LobCharged:
                game_->object_sfx(id, types.get_string(c.type, "Lobbing_Superweapon_SFXEvent_Fire"), p);
                ++stats_.lob_charged;
                break;
        }
    }
}

}  // namespace alamo::game
#endif
