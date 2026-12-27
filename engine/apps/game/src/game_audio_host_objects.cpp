// ability, shield and hyperspace object SFX (GameAudioHost; rules: legacy docs/re/AUDIO.md §9.6).
#include "alamo/game/game_audio_host.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#ifdef ALAMO_GAME_HAVE_AUDIO
#include "alamo/audio/audio_system.hpp"
#include "alamo/audio/game_audio.hpp"
#include "alamo/audio/game_audio_data.hpp"
#endif

namespace alamo::game {

namespace {

// The trimmed text of the last direct child `tag` of sub-object field `f` ("" if none).
std::string_view child_text(const objects::ObjectTypeDatabase& db, objects::FieldIndex f, std::string_view tag) {
    const objects::FieldColumns& fc = db.fields();
    if (f >= fc.size()) return {};
    const objects::FieldIndex end = db.types().field_end[fc.type[f]];
    std::string_view out;
    for (objects::FieldIndex g = f + 1; g < end && fc.depth[g] > fc.depth[f]; ++g)
        if (fc.parent[g] == f && ascii_iequals(db.tag_name(g), tag)) out = fc.text[g];
    return out;
}

std::string_view name_attr(const objects::ObjectTypeDatabase& db, objects::FieldIndex f) {
    const objects::FieldColumns& fc = db.fields();
    if (f >= fc.size()) return {};
    for (uint32_t a = 0; a < fc.attr_count[f]; ++a) {
        const objects::XmlAttr& at = db.attributes()[fc.attr_begin[f] + a];
        if (ascii_iequals(at.name, "Name")) return ascii_trim(at.value);
    }
    return {};
}

}  // namespace

GameAudioHost::AbilitySfx GameAudioHost::ability_sfx(const objects::GameObjectTypes& types, objects::TypeIndex t,
                                                     uint8_t ability_type) {
    AbilitySfx out;
    if (t >= types.size()) return out;
    const objects::ObjectTypeDatabase& db = types.raw();
    // The Unit_Ability of this Type forwards to the special by GUI_Activated_Ability_Name (ABILITIES_HARDPOINTS 2.5).
    bool have_record = false;
    std::string_view special;
    if (ability_type != 0)
        for (const objects::FieldIndex f : types.get_sub_objects(t, "Unit_Abilities_Data")) {
            if (tactical::abilities::ability_type_from_name(ascii_trim(child_text(db, f, "Type"))) != ability_type) continue;
            have_record = true;
            special = ascii_trim(child_text(db, f, "GUI_Activated_Ability_Name"));
            break;
        }
    const std::span<const objects::FieldIndex> entries = types.get_sub_objects(t, "Abilities");
    objects::FieldIndex pick = objects::kNone;
    if (!special.empty()) {
        for (const objects::FieldIndex f : entries)
            if (ascii_iequals(name_attr(db, f), special)) {
                pick = f;
                break;
            }
    } else if (!have_record && entries.size() == 1) {
        pick = entries[0];  // [port] an auto-style special without a forwarding Unit_Ability: the type's only entry
    }
    if (pick == objects::kNone) return out;
    out.activate = std::string(ascii_trim(child_text(db, pick, "SFXEvent_Activate")));
    out.target_affected = std::string(ascii_trim(child_text(db, pick, "SFXEvent_Target_Affected")));
    return out;
}

GameAudioHost::AbilitySfx GameAudioHost::ability_sfx_named(const objects::GameObjectTypes& types, objects::TypeIndex t,
                                                           std::string_view ability) {
    AbilitySfx out;
    if (t >= types.size() || ability.empty()) return out;
    const objects::ObjectTypeDatabase& db = types.raw();
    for (const objects::FieldIndex f : types.get_sub_objects(t, "Abilities"))
        if (ascii_iequals(name_attr(db, f), ability)) {
            out.activate = std::string(ascii_trim(child_text(db, f, "SFXEvent_Activate")));
            out.target_affected = std::string(ascii_trim(child_text(db, f, "SFXEvent_Target_Affected")));
            break;
        }
    return out;
}

bool GameAudioHost::galactic_activation_presented(galactic::SpecialAbilityClass cls, bool local_user) {
    using C = galactic::SpecialAbilityClass;
    switch (cls) {
        case C::Sabotage:          // 0x5b1920
        case C::Hack:              // 0x61b520
        case C::SystemSpy:         // 0x70f510
        case C::SiphonCredits:              // 0x70e440
        case C::PlanetDestruction: return true;  // #330 0x707670
        case C::RemoveCorruption: return local_user;  // 0x5b13c0: the hero's owner is the local player
        default: return false;
    }
}

std::vector<GameAudioHost::GalacticActivation> GameAudioHost::galactic_activations(
    std::span<const galactic::GalacticEvent> batch, const std::function<galactic::SpecialAbilityClass(uint32_t)>& class_of,
    int32_t local_player) {
    using K = galactic::GalacticEventKind;
    std::vector<int32_t> caught;  // heroes of this batch's SabotageVigilance events
    for (const galactic::GalacticEvent& e : batch)
        if (e.kind == K::SabotageVigilance) caught.push_back(e.object);
    std::vector<GalacticActivation> out;
    for (const galactic::GalacticEvent& e : batch) {
        if ((e.kind != K::SpecialApplied && e.kind != K::SpecialPresented) || !class_of) continue;  // #330 SpecialPresented
        const galactic::SpecialAbilityClass cls = class_of(static_cast<uint32_t>(e.value));
        if (!galactic_activation_presented(cls, e.player == local_player)) continue;
        if (cls == galactic::SpecialAbilityClass::Sabotage && std::find(caught.begin(), caught.end(), e.object) != caught.end())
            continue;
        out.push_back({static_cast<uint32_t>(e.value), e.type, e.object, static_cast<uint32_t>(e.planet)});
    }
    return out;
}

bool GameAudioHost::non_hero_variant_active(const objects::GameObjectTypes& types, objects::TypeIndex member_type,
                                            const std::function<bool(uint8_t)>& active) {
    if (member_type >= types.size() || !active) return false;
    const objects::ObjectTypeDatabase& db = types.raw();
    const std::span<const objects::FieldIndex> recs = types.get_sub_objects(member_type, "Unit_Abilities_Data");
    for (size_t i = 0; i < recs.size() && i < 2; ++i) {
        const uint8_t t = tactical::abilities::ability_type_from_name(ascii_trim(child_text(db, recs[i], "Type")));
        if (t != 0 && active(t)) return true;
    }
    return false;
}

size_t GameAudioHost::pick_assist(std::span<const AssistCandidate> selection, uint64_t speaker, SimRng& rng) {
    if (selection.empty() || (selection.size() == 1 && selection.front().id == speaker)) return SIZE_MAX;
    // [port] tier 1: a selection of null entries only gives none, where retail would draw forever (a hang, fixed).
    if (std::none_of(selection.begin(), selection.end(), [](const AssistCandidate& c) { return c.id != 0; })) return SIZE_MAX;
    const int32_t last = static_cast<int32_t>(selection.size()) - 1;
    for (int speaker_draws = 0;;) {
        const size_t i = static_cast<size_t>(rng.range_int(0, last));
        if (selection[i].id == 0) continue;  // a null entry: drawn again, not counted
        if (selection[i].id != speaker) return i;
        if (++speaker_draws > 50) return SIZE_MAX;
    }
}

size_t GameAudioHost::group_count(const objects::ObjectStore& store, std::span<const uint32_t> ids) {
    size_t n = 0;
    for (const uint32_t id : ids) {
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(id));
        if (!store.alive(h)) continue;
        if (store.has_behavior(h, objects::beh::Team) || store.has_behavior(h, objects::beh::Fleet) ||
            store.has_behavior(h, objects::beh::Transport))
            continue;
        ++n;
    }
    return n;
}

ResponseResolve GameAudioHost::resolve_speaker(const objects::ObjectStore& store, objects::ObjectHandle speaker,
                                               objects::ObjectHandle container,
                                               std::span<const objects::ObjectId> members, bool container_stolen) {
    using Exit = ResponseResolve::Exit;
    ResponseResolve r;
    if (!store.exists(speaker)) return r;
    if (store.has_behavior(speaker, objects::beh::DummyGroundStructure) ||
        store.has_behavior(speaker, objects::beh::DummyOrbitalStructure)) {
        r.exit = Exit::Plain;
        return r;
    }
    objects::ObjectHandle o = speaker;
    if (store.exists(container)) {
        if (store.has_behavior(container, objects::beh::TacticalBuildObjects)) {
            r.exit = Exit::Plain;
            return r;
        }
        if (container_stolen) {
            r.exit = Exit::MoveLine;
            return r;
        }
        o = container;
    }
    if (store.has_behavior(o, objects::beh::Team)) {
        if (members.empty()) {
            r.exit = Exit::Silent;
            return r;
        }
        o = store.find(members.front());
    }
    if (store.exists(o)) r.plain_source_type = store.type(o);
    return r;
}

std::string_view GameAudioHost::attack_override_event(std::span<const std::string_view> tokens, std::string_view target_type_name,
                                                      const std::function<bool(std::string_view)>& known) {
    if (target_type_name.empty()) return {};
    for (size_t i = 0; i + 1 < tokens.size(); i += 2)
        if (ascii_iequals(tokens[i], target_type_name) && (!known || known(tokens[i + 1]))) return tokens[i + 1];
    return {};
}

std::string_view GameAudioHost::unit_ability_line(const objects::GameObjectTypes& types, objects::TypeIndex t, uint8_t ability_type,
                                                  std::string_view tag) {
    if (t >= types.size() || ability_type == 0) return {};
    const objects::ObjectTypeDatabase& db = types.raw();
    const std::span<const objects::FieldIndex> recs = types.get_sub_objects(t, "Unit_Abilities_Data");
    for (size_t i = 0; i < recs.size(); ++i) {
        if (tactical::abilities::ability_type_from_name(ascii_trim(child_text(db, recs[i], "Type"))) != ability_type) continue;
        const size_t pick = i == 0 ? 0 : 1;  // 0x374b90(type, 0 or 1): ability #0 -> record 0, any other -> record 1
        return pick < recs.size() ? ascii_trim(child_text(db, recs[pick], tag)) : std::string_view();
    }
    return {};
}

std::string_view GameAudioHost::ability_record_line(const objects::GameObjectTypes& types, objects::TypeIndex t, uint8_t ability_type,
                                                    std::string_view tag) {
    if (t >= types.size() || ability_type == 0) return {};
    const objects::ObjectTypeDatabase& db = types.raw();
    for (const objects::FieldIndex r : types.get_sub_objects(t, "Unit_Abilities_Data"))
        if (tactical::abilities::ability_type_from_name(ascii_trim(child_text(db, r, "Type"))) == ability_type)
            return ascii_trim(child_text(db, r, tag));
    return {};
}

bool GameAudioHost::special_ability_loop_on_target(uint8_t ability_type) {
    return ability_type == tactical::abilities::kEnergyWeapon || ability_type == tactical::abilities::kSuperLaser;
}

std::string_view GameAudioHost::special_line(const objects::GameObjectTypes& types, objects::TypeIndex t, std::string_view element,
                                             std::string_view field) {
    if (t >= types.size()) return {};
    const objects::ObjectTypeDatabase& db = types.raw();
    for (const objects::FieldIndex f : types.get_sub_objects(t, "Abilities"))
        if (ascii_iequals(db.tag_name(f), element)) return ascii_trim(child_text(db, f, field));
    return {};
}

namespace {
// The names of a category list ("Bomber | AntiCapital", "Hero, Super"), in order.
std::vector<std::string_view> category_names(std::string_view text) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ',' || text[i] == '|' || text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
                                   text[i] == '\n'))
            ++i;
        size_t j = i;
        while (j < text.size() && text[j] != ',' && text[j] != '|' && text[j] != ' ' && text[j] != '\t' && text[j] != '\r' &&
               text[j] != '\n')
            ++j;
        if (j > i) out.push_back(text.substr(i, j - i));
        i = j;
    }
    return out;
}
}  // namespace

std::string_view GameAudioHost::retreat_refusal_tag(bool land, int32_t code) {
    switch (code) {
        case 1:
        case 2:
        case 5:
            if (land) return "Land_Retreat_Not_Allowed_SFXEvent";  // ledger: consumes Faction.Land_Retreat_Not_Allowed_SFXEvent
            return "Space_Retreat_Not_Allowed_SFXEvent";           // ledger: consumes Faction.Space_Retreat_Not_Allowed_SFXEvent
        case 3:
            if (land) return "Land_Retreat_Not_Allowed_Reason_1_SFXEvent";  // ledger: consumes Faction.Land_Retreat_Not_Allowed_Reason_1_SFXEvent
            return "Space_Retreat_Not_Allowed_Reason_1_SFXEvent";           // ledger: consumes Faction.Space_Retreat_Not_Allowed_Reason_1_SFXEvent
        case 4:
            if (land) return "Land_Retreat_Not_Allowed_Reason_2_SFXEvent";  // ledger: consumes Faction.Land_Retreat_Not_Allowed_Reason_2_SFXEvent
            return "Space_Retreat_Not_Allowed_Reason_2_SFXEvent";           // ledger: consumes Faction.Space_Retreat_Not_Allowed_Reason_2_SFXEvent
        case 6:
            if (land) return "Land_Retreat_Not_Allowed_Reason_3_SFXEvent";  // ledger: consumes Faction.Land_Retreat_Not_Allowed_Reason_3_SFXEvent
            return "Space_Retreat_Not_Allowed_Reason_3_SFXEvent";           // ledger: consumes Faction.Space_Retreat_Not_Allowed_Reason_3_SFXEvent
        default: return {};
    }
}

bool GameAudioHost::turret_turning(bool seen, float prev_yaw, float prev_elevation, float yaw, float elevation) {
    return seen && (yaw != prev_yaw || elevation != prev_elevation);
}

GameAudioHost::SpawnLine GameAudioHost::spawn_line(uint8_t ability) {
    namespace ta = tactical::abilities;
    switch (ability) {
        // the field table files it under Tractor_Beam_Attack_Ability; the XML parent is Summon_Ability (SummonAbility 0x71cff0)
        case ta::kSummon: return {"Summon_Ability", "SFXEvent_Unit_Summoned", false};  // ledger: consumes Tractor_Beam_Attack_Ability.SFXEvent_Unit_Summoned
        case ta::kRadioactiveContaminate:  // slot 4 0x7128a0, attached to the spawned object
            return {"Radioactive_Contaminate_Ability", "SFXEvent_Radioactive", false};  // ledger: consumes Radioactive_Contaminate_Ability.SFXEvent_Radioactive
        // [M] BuzzDroidsBehavior 0x6379a0 plays it on the droid object; the port at its creation
        case ta::kBuzzDroids: return {"Buzz_Droids_Ability", "Activate_SFX", true};  // ledger: consumes Buzz_Droids_Ability.Activate_SFX
        default: return {};
    }
}

std::vector<std::string> GameAudioHost::command_rankings(std::string_view text) {
    std::vector<std::string> out;
    for (const std::string_view n : category_names(text)) out.emplace_back(n);
    return out;
}

size_t GameAudioHost::command_rank(std::span<const std::string> rankings, std::string_view category_mask) {
    const std::vector<std::string_view> have = category_names(category_mask);
    for (size_t r = 0; r < rankings.size(); ++r)
        for (const std::string_view c : have)
            if (ascii_iequals(c, rankings[r])) return r;
    return rankings.size();
}

bool GameAudioHost::point_contested(bool reinforcement_point, int32_t owner, int32_t local, float prev_progress, float progress,
                                    int32_t pending) {
    return reinforcement_point && local >= 0 && owner == local && !(prev_progress > 0.0f) && progress > 0.0f && pending >= 0 &&
           pending != owner;
}

bool GameAudioHost::plays_target_ability_line(uint8_t a) {
    return a == 19 || (a >= 23 && a <= 26) || a == 28 || a == 35 || a == 36 || a == 42 || a == 39;
}

int32_t GameAudioHost::tsw_threshold_crossed(float prev_eta, float eta) {
    for (const int32_t t : {60, 30, 15, 5})
        if (prev_eta > static_cast<float>(t) && eta <= static_cast<float>(t)) return t;
    return 0;
}

std::string_view GameAudioHost::tsw_speech_tag(int32_t threshold, bool enemy) {
    switch (threshold) {
        case 60:
            if (enemy) return "SpeechEvent_Super_Weapon_Enemy_Moving_Range_60_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Enemy_Moving_Range_60_Seconds
            return "SpeechEvent_Super_Weapon_Moving_Range_60_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Moving_Range_60_Seconds
        case 30:
            if (enemy) return "SpeechEvent_Super_Weapon_Enemy_Moving_Range_30_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Enemy_Moving_Range_30_Seconds
            return "SpeechEvent_Super_Weapon_Moving_Range_30_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Moving_Range_30_Seconds
        case 15:
            if (enemy) return "SpeechEvent_Super_Weapon_Enemy_Moving_Range_15_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Enemy_Moving_Range_15_Seconds
            return "SpeechEvent_Super_Weapon_Moving_Range_15_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Moving_Range_15_Seconds
        case 5:
            if (enemy) return "SpeechEvent_Super_Weapon_Enemy_Moving_Range_05_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Enemy_Moving_Range_05_Seconds
            return "SpeechEvent_Super_Weapon_Moving_Range_05_Seconds";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Moving_Range_05_Seconds
        default:
            if (enemy) return "SpeechEvent_Super_Weapon_Enemy_Moved_Into_Range";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Enemy_Moved_Into_Range
            return "SpeechEvent_Super_Weapon_Moved_Into_Range";  // ledger: consumes Faction.SpeechEvent_Super_Weapon_Moved_Into_Range
    }
}

std::string_view GameAudioHost::toggle_line_tag(bool on, bool local_hostile) {
    // ledger: consumes Faction.SFXEvent_GUI_Toggle_Non_Hero_Ability_On
    // ledger: consumes Faction.SFXEvent_GUI_Toggle_Non_Hero_Ability_Off
    if (on) return local_hostile ? "SFXEvent_GUI_Enemy_Toggle_Non_Hero_Ability_On" : "SFXEvent_GUI_Toggle_Non_Hero_Ability_On";
    // ledger: consumes Faction.SFXEvent_GUI_Enemy_Toggle_Non_Hero_Ability_On
    // ledger: consumes Faction.SFXEvent_GUI_Enemy_Toggle_Non_Hero_Ability_Off
    return local_hostile ? "SFXEvent_GUI_Enemy_Toggle_Non_Hero_Ability_Off" : "SFXEvent_GUI_Toggle_Non_Hero_Ability_Off";
}

std::string_view GameAudioHost::departure_sfx(std::string_view type_retreat_jump, std::string_view faction_exit) {
    return !type_retreat_jump.empty() ? type_retreat_jump : faction_exit;
}

int GameAudioHost::shield_transition(int was_up, float fraction) {
    const bool up = fraction > 0.0f;
    if (was_up < 0) return 0;  // first sight: no transition
    if (was_up != 0 && !up) return 1;
    if (was_up == 0 && up) return 2;
    return 0;
}

#ifdef ALAMO_GAME_HAVE_AUDIO

uint32_t GameAudioHost::hyperspace_arrival(uint64_t object, std::string_view owner_faction, const Vec3& position) {
    if (!game_ || owner_faction.empty()) return 0;
    const audio::FactionAudio* f = game_data_->find_faction(owner_faction);
    const std::string_view ev = f ? f->get("SFXEvent_Arrive_From_Hyperspace") : std::string_view{};
    const uint32_t id = ev.empty() ? 0u : game_->object_sfx(object, ev, position);
    if (id != 0) ++stats_.object_sfx;
    return id;
}

uint32_t GameAudioHost::galactic_ability_effect(const objects::GameObjectTypes& types, objects::TypeIndex t, std::string_view ability,
                                                uint64_t user, uint64_t planet, const Vec3& position) {
    if (!game_) return 0;
    const AbilitySfx s = ability_sfx_named(types, t, ability);
    // #331 (0x48e4d0 [H]): an Is_2D event (SFXEvent +0x2a) plays 2D, unattached (0x2d5290); any other 3D on its object
    // (0x2d5320, GameAudio::object_sfx).
    const auto play = [this](uint64_t object, std::string_view ev, const Vec3& at) -> uint32_t {
        const audio::AudioDatabase& db = system_->database();
        const uint32_t i = db.find_sfx(ev);
        if (i != audio::kNoEvent && db.sfx()[i].is_2d) return game_->sfx_2d(ev);
        return game_->object_sfx(object, ev, at);
    };
    uint32_t n = 0;
    if (!s.activate.empty() && play(user, s.activate, position) != 0) ++n;
    if (planet != 0 && !s.target_affected.empty() && play(planet, s.target_affected, position) != 0) ++n;
    stats_.object_sfx += n;
    return n;
}

uint32_t GameAudioHost::stealth_reveal() {
    if (!game_) return 0;
    const uint32_t id = game_->sfx_2d("SFX_Stealth_Reveal");  // 0x2d5010(name, 0, 0, 0): no extra SFX update
    if (id != 0) ++stats_.stealth_reveals;
    return id;
}

uint32_t GameAudioHost::cinematic_arrival(uint64_t object, int32_t owner, const Vec3& position) {
    if (owner < 0 || static_cast<size_t>(owner) >= player_factions_.size()) return 0;
    return hyperspace_arrival(object, player_factions_[static_cast<size_t>(owner)], position);
}

uint32_t GameAudioHost::cinematic_engine_flyby(const objects::GameObjectTypes& types, objects::TypeIndex type, uint64_t object,
                                               const Vec3& position) {
    if (!game_ || type >= types.size()) return 0;
    const std::string_view ev = ascii_trim(types.get_string(type, "SFXEvent_Ambient_Moving"));
    return ev.empty() ? 0u : game_->object_sfx(object, ev, position);
}

uint32_t GameAudioHost::cinematic_engine_loop(const objects::GameObjectTypes& types, objects::TypeIndex type, uint64_t object,
                                              const Vec3& position, bool on, bool ambient) {
    if (!game_ || type >= types.size()) return 0;
    const std::string_view loop = ascii_trim(types.get_string(type, "SFXEvent_Engine_Cinematic_Focus_Loop"));
    uint32_t id = 0;
    if (!loop.empty()) {
        if (on) id = game_->object_sfx(object, loop, position);
        else game_->stop_object_sfx(object, loop);
    }
    if (ambient) (void)cinematic_engine_flyby(types, type, object, position);  // the ambient block runs for on and off
    return id;
}

void GameAudioHost::ability_button_line(const objects::GameObjectTypes& types, objects::TypeIndex t, uint8_t ability_type, bool activate) {
    if (!game_) return;
    // ledger: consumes Unit_Ability.SFXEvent_GUI_Unit_Ability_Activated
    // ledger: consumes Unit_Ability.SFXEvent_GUI_Unit_Ability_Deactivated
    const std::string_view ev =
        unit_ability_line(types, t, ability_type, activate ? "SFXEvent_GUI_Unit_Ability_Activated" : "SFXEvent_GUI_Unit_Ability_Deactivated");
    if (!ev.empty() && game_->gui_sfx(ev) != 0) ++stats_.ability_lines;
}

#else  // no engine/audio: inactive host

void GameAudioHost::ability_button_line(const objects::GameObjectTypes&, objects::TypeIndex, uint8_t, bool) {}
uint32_t GameAudioHost::hyperspace_arrival(uint64_t, std::string_view, const Vec3&) { return 0; }
uint32_t GameAudioHost::stealth_reveal() { return 0; }
uint32_t GameAudioHost::galactic_ability_effect(const objects::GameObjectTypes&, objects::TypeIndex, std::string_view, uint64_t,
                                                uint64_t, const Vec3&) {
    return 0;
}
uint32_t GameAudioHost::cinematic_arrival(uint64_t, int32_t, const Vec3&) { return 0; }
uint32_t GameAudioHost::cinematic_engine_flyby(const objects::GameObjectTypes&, objects::TypeIndex, uint64_t, const Vec3&) { return 0; }
uint32_t GameAudioHost::cinematic_engine_loop(const objects::GameObjectTypes&, objects::TypeIndex, uint64_t, const Vec3&, bool, bool) {
    return 0;
}

#endif

}  // namespace alamo::game
