// Battle host side of the hangars, the skirmish station upgrade and the engine-loop requests
// (legacy docs/re/STATION_HANGARS_SOUND.md; engine/tactical/hangar: HangarSystem, EngineLoops, complete_station_upgrade).
//
//  * Setup: every battle type with SPAWN_SQUADRON gets a HangarDesc (Starting / Reserve_Spawned_Units_Tech_0..5,
//    Spawned_Squadron_Delay_Seconds, Is_Community_Property, station = DUMMY_STAR_BASE [port], DEPLOY_SQUAD through the
//    AbilitySystem); the spawn-list types, their members / team types and Next_Level_Base join the battle tables.
//  * Spawner creation: add_carrier(id, desc, frame, &rng) right after the unit's add_unit (attach order).
//  * Each tick after the combat tick and its events: HangarSystem::update, then the launch requests in order
//    (squadron: members at the bay origin with its facing, then the team container, spawned flag +0x3a2 |= 2; single
//    ship: rings r = 0 / 200 / 400 / 600 / 800 at 45 degree steps around the flyout point), bind_launch, the initial
//    order (escort: a guard of the carrier - a move to the carrier's position with the guard flag 0x02 and the
//    squadron's formation record {flags 0x02, goal object = the carrier}, so its auto targets are chased within
//    Guard_Chase_Range of the carrier, followed by the movement layer (object goal block); else a move to the flyout point), then
//    clear_requests().
//  * Removal: squadron container / single ship gone -> squadron_removed; carrier gone -> remove_carrier.
//  * Station upgrade (SpawnPurpose::StationUpgrade): spawn Next_Level_Base for S's owner at S, complete_station_upgrade,
//    tech +1 for the owner then each ally (battle-local [port]), S removed silently, the upgrade recorded for the host
//    (selection / control groups, announcement).
//  * Engine loops: mode_enter at creation, locomotor_service every SimpleSpace service (not fighters / squadrons),
//    engines offline / online from the ability events, remove on death / removal; the tick's requests are published
//    for the audio host (engine_loop_requests()). Land Walk-locomotor units get mode enter and walk_service;
//    HOLSTER_WEAPON heroes are attached before their mode enter and serviced every frame after the hangar services.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/movement/special_locomotors.hpp"
#include "alamo/tactical/movement/unit_params.hpp"
#include "alamo/tactical/services/stream_rng.hpp"  // counter-based streams

namespace alamo::sim {

namespace tc = alamo::tactical::combat;
namespace ta = alamo::tactical::abilities;
namespace mv = alamo::tactical::movement;
namespace th = alamo::tactical::hangar;

namespace {
Vec3 hg_sv(tactical::Vec3 v) { return Vec3{v.x, v.y, v.z}; }
std::string_view hg_trim(std::string_view s) { return ascii_trim(s); }
objects::BehaviorTypeId spawn_squadron_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("SPAWN_SQUADRON");
    return id;
}
objects::BehaviorTypeId star_base_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("DUMMY_STAR_BASE");
    return id;
}
objects::BehaviorTypeId dummy_upgrade_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("DUMMY_UPGRADE");
    return id;
}
bool hg_same(std::string_view a, std::string_view b) {
    return ascii_iequals(ascii_trim(a), ascii_trim(b));
}
// Starting / Reserve_Spawned_Units_Tech_0..5, one handle per tech slot.
constexpr const objects::ListTag* kStartingTech[] = {
    &objects::tags::Starting_Spawned_Units_Tech_0, &objects::tags::Starting_Spawned_Units_Tech_1,
    &objects::tags::Starting_Spawned_Units_Tech_2, &objects::tags::Starting_Spawned_Units_Tech_3,
    &objects::tags::Starting_Spawned_Units_Tech_4, &objects::tags::Starting_Spawned_Units_Tech_5};
constexpr const objects::ListTag* kReserveTech[] = {
    &objects::tags::Reserve_Spawned_Units_Tech_0, &objects::tags::Reserve_Spawned_Units_Tech_1,
    &objects::tags::Reserve_Spawned_Units_Tech_2, &objects::tags::Reserve_Spawned_Units_Tech_3,
    &objects::tags::Reserve_Spawned_Units_Tech_4, &objects::tags::Reserve_Spawned_Units_Tech_5};
static_assert(std::size(kStartingTech) == th::kTechSlots && std::size(kReserveTech) == th::kTechSlots);
}  // namespace

bool TacticalBattle::hg_is_spawner(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    return spawn_squadron_behavior() != objects::kNoBehavior && type < types.size() &&
           types.has_behavior(static_cast<objects::TypeIndex>(type), objects::BehaviorSet::Union, spawn_squadron_behavior());
}

void TacticalBattle::hg_add_types() {
    // The types a spawner can launch (every tech slot), their Squadron_Units / Company_Units members and team types, and
    // the station chain (Next_Level_Base) join the battle tables before combat exists. Transitive, at most three rebuilds.
    if (!tables_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    for (int pass = 0; pass < 3; ++pass) {
        const size_t before = types_used_.size();
        auto use = [&](objects::TypeIndex t) {
            if (t == objects::kNone || t >= types.size()) return;
            const auto ut = static_cast<uint32_t>(t);
            if (std::find(types_used_.begin(), types_used_.end(), ut) == types_used_.end()) types_used_.push_back(ut);
        };
        // A launchable / buildable type with its Squadron_Units / Company_Units members and team types.
        auto use_members = [&](int32_t x, const std::vector<int32_t>& members) {
            for (const int32_t m : members) use(static_cast<objects::TypeIndex>(m));
            uint32_t ot = 0xFFFFFFFFu, bt = 0xFFFFFFFFu, squad = 0;
            if (bt_team(static_cast<uint32_t>(x), static_cast<uint32_t>(members.front()), ot, bt, squad)) {
                use(static_cast<objects::TypeIndex>(ot));
                use(static_cast<objects::TypeIndex>(bt));
            }
        };
        auto use_spawnable = [&](int32_t x) {
            if (x < 0) return;
            use(static_cast<objects::TypeIndex>(x));
            std::vector<int32_t> members, squadron;
            if (oi_company_members(x, members) && !members.empty()) use_members(x, members);
            // #327 t05: a space hangar launches a type with Squadron_Units as that squadron, Company_Units or not.
            if (space_ && hg_squadron_members(x, squadron) && squadron != members) use_members(x, squadron);
        };
        const std::vector<uint32_t> now = types_used_;
        for (const uint32_t t : now) {
            const auto ti = static_cast<objects::TypeIndex>(t);
            // The tactical production lists (every faction row; _Multiplayer in a skirmish, _Campaign otherwise, #660)
            // join the tables.
            for (const std::string_view tok : types.get(ti, buildable_list_tag())) {
                const objects::TypeIndex x = types.resolve_name(hg_trim(tok));
                if (x != objects::kNone) use_spawnable(static_cast<int32_t>(x));
            }
            if (hg_is_spawner(t))
                for (const auto* slots : {kStartingTech, kReserveTech})
                    for (uint32_t k = 0; k < th::kTechSlots; ++k) {
                        const th::SpawnList list = th::parse_spawn_list(types.get(ti, *slots[k]), [&types](std::string_view n) {
                            const objects::TypeIndex x = types.resolve_name(n);
                            return x == objects::kNone ? -1 : static_cast<int32_t>(x);
                        });
                        for (const th::SpawnEntry& e : list) use_spawnable(e.type);
                    }
            const std::string_view next = hg_trim(types.get(ti, objects::tags::Next_Level_Base));
            if (!next.empty()) use(types.resolve_name(next));
        }
        if (types_used_.size() == before) break;
        tables_extend();
    }
}

void TacticalBattle::hg_setup(TacticalMode& mode) {
    hg_mode_ = &mode;  // the HOLSTER_WEAPON attach of map-load objects runs before l1_setup
    const objects::GameObjectTypes& types = catalog_->types();
    engine_loops_.set_space_idle_movement_speed(catalog_->space_idle_movement_speed());
    hg_tech_bonus_.assign(bt_players_, 0);
    std::vector<th::HangarDesc> descs;
    hangar_desc_.assign(types.size(), -1);
    auto resolve = [&types](std::string_view n) {
        const objects::TypeIndex x = types.resolve_name(n);
        return x == objects::kNone ? -1 : static_cast<int32_t>(x);
    };
    for (const uint32_t t : types_used_) {
        if (!hg_is_spawner(t) || hangar_desc_[t] >= 0) continue;
        const auto ti = static_cast<objects::TypeIndex>(t);
        th::HangarDesc d;
        if (t < galaxy_->rules().types.size()) d.name = galaxy_->rules().types[t].name;
        for (uint32_t k = 0; k < th::kTechSlots; ++k) {
            d.starting[k] = th::parse_spawn_list(types.get(ti, *kStartingTech[k]), resolve);
            d.reserve[k] = th::parse_spawn_list(types.get(ti, *kReserveTech[k]), resolve);
        }
        // The schema types it as an int; the value as written (default "5.0") is read as a float.
        const std::string delay(hg_trim(types.get(ti, objects::tags::Spawned_Squadron_Delay_Seconds)));
        if (!delay.empty()) d.delay_seconds = std::strtof(delay.c_str(), nullptr);
        d.community_property = types.get(ti, objects::tags::Is_Community_Property);
        d.station = star_base_behavior() != objects::kNoBehavior &&
                    types.has_behavior(ti, objects::BehaviorSet::Union, star_base_behavior());
        // r3g t03 (STATION_HANGARS_SOUND §2.1 / §2.5 land): the spawn bones, their fly-out distances, the distance
        // without one ([port] the type's movement radius; retail: a model size) and Spawn_Garrison_On_Load.
        std::vector<std::string> bones;
        for (const std::string_view b : types.get(ti, objects::tags::Spawned_Squadron_Location_Bones))
            if (!hg_trim(b).empty()) bones.emplace_back(hg_trim(b));
        d.land_bones = static_cast<uint32_t>(bones.size());
        for (const std::string_view f : types.get(ti, objects::tags::Spawned_Squadron_Location_Flyout_Distances)) {
            const std::string v(hg_trim(f));
            if (!v.empty()) d.land_flyouts.push_back(std::strtof(v.c_str(), nullptr));
        }
        d.default_flyout = mv::unit_desc_from_type(types, t).radius;
        d.garrison_on_load = types.get(ti, objects::tags::Spawn_Garrison_On_Load);
        hg_land_bones_.push_back(std::move(bones));
        hangar_desc_[t] = static_cast<int32_t>(descs.size());
        descs.push_back(std::move(d));
    }
    th::HangarConfig hc;
    hc.skirmish = cfg_.skirmish;
    hc.land = !space_;  // r3g t03
    hangars_ = std::make_unique<th::HangarSystem>(*combat_, std::move(descs), hc);
    hangars_->set_abilities(abilities_.get());
    th::HangarHost h;
    h.tech_level = [this](int32_t p) { return hg_tech(p); };
    h.in_hyperspace = [this](tc::ObjectId id) { return l1_jumps_.departing(static_cast<objects::ObjectId>(id)); };
    // the skirmish start-force re-delivery list (SKIRMISH_SETUP §2.4; skirmish map battles only).
    if (skirmish_map()) h.pending_delivery = [this](int32_t p, bool pop) { return sk_pending_delivery(p, pop); };
    // the land structure clips (Structure Open / Hold / Close: static clip data from the model, the clip played on
    // the animation world when one is attached; the finish = one_shot_frames) and the spawn bones (bind-pose bone point
    // and the bone's x axis as the spawn facing, #44 t02). #57 t02: each play is index 0xFFFF (0x594880 / 0x593760), the
    // variant drawn (clip_variant: from the service's RNG, else the tick's, else - between ticks, a Lua despawn - the
    // host's synced RNG) and timed on that variant; Hold loops.
    h.clip = [this](tc::ObjectId id, int32_t anim_type, bool loop, SimRng* rng, uint32_t& finish) {
        if (!hg_mode_) return false;
        const auto oid = static_cast<objects::ObjectId>(id);
        const uint32_t v = clip_variant(*hg_mode_, oid, anim_type, rng ? rng : tick_.rng ? tick_.rng : bt_rng_);
        uint32_t frames = 0;
        float fps = 0.0f;
        if (!anim_clip_info(*hg_mode_, oid, anim_type, frames, fps, v) || !(fps > 0.0f)) return false;
        (void)play_clip(*hg_mode_, oid, static_cast<uint8_t>(anim_type), 0.0f, 1.0f, tick_.global_frame, loop, v);
        finish = loop ? 0u : clip_finish_frames(frames, fps);
        return true;
    };
    h.land_bone = [this](tc::ObjectId id, uint32_t bone, tactical::Vec3& pos, tactical::Vec3& facing) {
        if (!hg_mode_) return false;
        const objects::ObjectStore& st = hg_mode_->primary();
        const objects::ObjectHandle oh = st.find(static_cast<objects::ObjectId>(id));
        if (!st.exists(oh) || st.type(oh) >= hangar_desc_.size()) return false;
        const int32_t di = hangar_desc_[st.type(oh)];
        if (di < 0 || static_cast<size_t>(di) >= hg_land_bones_.size() || bone >= hg_land_bones_[static_cast<size_t>(di)].size()) return false;
        Vec3 p{};
        const std::string& name = hg_land_bones_[static_cast<size_t>(di)][bone];
        if (model_bone_point(st, oh, name, p) <= 0) return false;
        Vec3 f = st.facing(oh);
        // #44 t02 (the launch 0x594dc0 and the bulk spawn 0x593960, read 2026-11-23 [H], recorded on #44; replaces
        // R3G_ANIM_TIMED_RE §3's [port] note): the spawn facing is the bone's world x axis (its matrix column 0 turned into
        // Euler angles), not the structure's facing. Bind pose [M]: retail reads the live model instance, which may be
        // playing Structure Open. A bone axis with no planar part keeps the structure's facing.
        float ax = 0.0f, ay = 0.0f;
        if (catalog_->bone_x_axis(static_cast<uint32_t>(st.type(oh)), space_, true, name, ax, ay)) {
            float fx = f.x, fy = f.y;
            const float len2 = fx * fx + fy * fy;
            if (len2 > 0.0f) {
                const float inv = 1.0f / dmath::sqrt(len2);
                fx *= inv;
                fy *= inv;
            } else {
                fx = 1.0f;
                fy = 0.0f;
            }
            f = Vec3{fx * ax - fy * ay, fy * ax + fx * ay, 0.0f};  // unit-local (x forward, y left) -> world
        }
        pos = tactical::Vec3{p.x, p.y, p.z};
        facing = tactical::Vec3{f.x, f.y, 0.0f};
        return true;
    };
    // trl2 t06 (STATION_HANGARS_SOUND §2.4 items 2 and 7, read 2026-11-20 from 0x593350 / 0x594600):
    // item 2 - a campaign battle at a planet whose corruption is Corruption_Bribery (5): nothing launches unless the
    // battle planet's OWNER's faction has Benefits_From_Corruption (the planet object's +0x58, not the spawner's owner).
    // [port] a planet without an owning player does not block (retail reads through a null faction there).
    // item 7 - a spawn type the battle planet's type restricts (Planet_Restricted_Unit_Categories / _Types, 0x373490).
    // Item 1 (cinematic camera) stays unset: its second condition, controller int +0x380 (0x140b27d90) == 0, never holds
    // in retail (static init -1, End_Cinematic_Mode 0x2cbb80 resets it to -1, no other writer), so the gate is dead.
    // Bay bones: the hangar's own bind-pose frame of the attachment bone (HardpointDesc attach_x), no host hook.
    if (!cfg_.skirmish && req_.info.planet < galaxy_->planets().size() && galaxy_->planets()[req_.info.planet].is_planet) {
        const PlanetIndex bp = req_.info.planet;
        h.corruption_blocked = [this, bp](int32_t) {
            constexpr int8_t kCorruptionBribery = 5;
            const galactic::PlanetState& ps = galaxy_->planets()[bp];
            if (ps.corruption != kCorruptionBribery) return false;
            const int32_t po = ps.owner;
            if (po < 0 || static_cast<size_t>(po) >= galaxy_->players().size()) return false;
            const uint32_t f = galaxy_->players()[static_cast<size_t>(po)].faction;
            return f < galaxy_->rules().factions.size() && !galaxy_->rules().factions[f].benefits_from_corruption;
        };
        h.planet_restricted = [this, bp](int32_t type) {
            return type >= 0 && galaxy_->planet_restricts(bp, static_cast<uint32_t>(type));
        };
    }
    hangars_->set_host(std::move(h));
    contents_ = std::make_unique<th::ContentsSystem>();
    production_ = std::make_unique<th::TacticalProduction>();
}

int32_t TacticalBattle::hg_tech(int32_t player) const {
    int32_t t = 0;
    if (player >= 0 && static_cast<size_t>(player) < galaxy_->players().size())
        t = static_cast<int32_t>(galaxy_->players()[static_cast<size_t>(player)].tech_level);
    if (player >= 0 && static_cast<size_t>(player) < hg_tech_bonus_.size()) t += hg_tech_bonus_[static_cast<size_t>(player)];
    return t;
}

void TacticalBattle::hg_ability_host(tactical::abilities::AbilityHost& h) {
    h.squadron_deploy_ready = [this](tc::ObjectId carrier) { return hangars_ && hangars_->deploy_ready(carrier); };
    h.squadron_deploy = [this](tc::ObjectId carrier, uint32_t frame, float recharge) {
        if (hangars_) hangars_->deploy_squad(carrier, frame, recharge);
    };
    h.upgrade_container = [this](tc::ObjectId upgrade) { return contents_ ? contents_->container_of(upgrade) : tc::kNoObject; };
}

bool TacticalBattle::hg_engine_unit(const Unit& u) const {
    // SimpleSpace locomotor service (§3.3): space, movable, not a fighter / squadron member / hangar launch.
    if (!space_ || !u.movable || !movement_ || !movement_->has_unit(u.id)) return false;
    if (movement_->view(u.id).locomotor == mv::LocomotorKind::Fighter) return false;
    if ((u.flags_3a2 & 2u) != 0) return false;
    return rules_->type(parts_[u.participant].type).members.empty();
}

bool TacticalBattle::hg_walk_engine_unit(const Unit& u) const {
    // cu8g t01 (§3.3 last row): the land Walk locomotor (LocomotorKind::Default on land) calls the same switch.
    if (space_ || !u.movable || !movement_ || !movement_->has_unit(u.id)) return false;
    return movement_->view(u.id).locomotor == mv::LocomotorKind::Default;
}

const TacticalBattle::HgHolsterType* TacticalBattle::hg_holster_type(objects::TypeIndex t) {
    const objects::GameObjectTypes& types = catalog_->types();
    if (t >= types.size()) return nullptr;
    if (hg_holster_types_.size() != types.size()) hg_holster_types_.resize(types.size());
    HgHolsterType& h = hg_holster_types_[t];
    if (!h.known) {
        h.known = 1;
        constexpr uint32_t kFps = 30;
        h.desc.transition_frames = th::holster_frames(types.get(t, objects::tags::Holster_Transition_Time_In_Secs), kFps);
        h.desc.min_drawn_frames = th::holster_frames(types.get(t, objects::tags::Holster_Minimum_Drawn_Time_In_Secs), kFps);
        h.desc.disable_engine_loops = types.get(t, objects::tags::Holster_Disable_Engine_Loops);
        h.bone = std::string(hg_trim(types.get(t, objects::tags::Holster_Weapon_Bone_Name)));
        h.has_bone_name = h.bone.empty() ? 0 : 1;
    }
    return &h;
}

void TacticalBattle::hg_holster_attach(const Unit& u) {
    // Initialise (0x6355c0) / placed (0x635180): only for an object that carries HOLSTER_WEAPON in its current behaviour
    // list and whose model has Holster_Weapon_Bone_Name (BattleCatalog model data); else the behaviour does nothing.
    if (!hg_mode_) return;
    const objects::ObjectStore& st = hg_mode_->primary();
    if (!st.alive(u.h) || !st.has_behavior(u.h, objects::beh::HolsterWeapon)) return;
    const HgHolsterType* ht = hg_holster_type(st.type(u.h));
    if (!ht || !ht->has_bone_name) return;
    Vec3 unused{};
    if (model_bone_point(st, u.h, ht->bone, unused) <= 0) return;
    engine_loops_.holster_attach(u.id, frame_);
}

void TacticalBattle::saber_throw_service(TacticalMode& mode) {
    // cu8k t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.7 items 1, 2, 4): the throw at SWORD_THROW's half (kSaberThrowDelay [M]); from the
    // throw + 6 SWORD_CONTROL: the saber gone (expired / detonated) -> the ability ends now; within Catch_Dist (3D, the
    // thrower's position to the saber's) -> SWORD_CATCH (snap drawn now) and the end 11 frames later. A thrower that is
    // gone drops its record (the saber flies on as a projectile).
    if (sabers_.empty()) return;
    const objects::ObjectStore& st = mode.primary();
    size_t w = 0;
    for (size_t k = 0; k < sabers_.size(); ++k) {
        SaberThrowState& s = sabers_[k];
        const Unit* u = unit_by_id(s.thrower);
        bool keep = u && u->alive && !u->retreated && st.alive(u->h) && combat_ && combat_->has_unit(s.thrower);
        // r3h t01 (§2.7 item 2): SWORD_THROW finishes 5 frames after the throw -> SWORD_CONTROL (0x6d) loops (speed 1)
        // while the saber flies. [port] blend 0.1 (as the throw); SWORDSPIN (0x6f) on the saber needs a model row the
        // port's saber projectile does not have.
        if (keep && s.serial != 0 && s.end_frame == 0 && frame_ == s.throw_frame + 5) play_battle_clip(s.thrower, 0x6d, true, 1.0f, 0.1f);
        if (keep && s.serial == 0) {
            if (frame_ >= s.throw_frame) {
                // Spawn_Projectile 0x54ade0: shooter the thrower, target the recorded object, fire-at point T, max travel =
                // the Saber_Name type's Projectile_Max_Flight_Distance (+ radius + |dz|). [port] spawned at the thrower's
                // target point (position + Ranged_Target_Z_Adjust): retail's spawn point is about 19 units off (a bone).
                tc::SaberLaunch l;
                l.thrower = s.thrower;
                l.owner = combat_->owner(s.thrower);
                l.projectile = s.projectile >= 0 ? static_cast<uint32_t>(s.projectile) : 0xFFFFFFFFu;
                l.from = combat_->target_point(s.thrower);
                l.fire_at = tactical::Vec3{s.aim.x, s.aim.y, s.aim.z};
                l.target = s.target;
                s.serial = s.projectile >= 0 ? combat_->launch_saber(l, frame_) : 0u;
                if (s.serial == 0) {  // spawn failure: the ability ends
                    engine_loops_.saber_resolve(s.thrower, 0u, frame_);
                    keep = false;
                }
            }
        } else if (keep && s.end_frame != 0) {
            keep = frame_ < s.end_frame;
        } else if (keep && frame_ >= s.throw_frame + 6) {
            tactical::Vec3 sp;
            if (!combat_->saber_position(s.serial, sp)) {  // gone: end now (epsilon 0: the saber stepped before)
                engine_loops_.saber_resolve(s.thrower, 0u, frame_);
                keep = false;
            } else {
                const tactical::Vec3 me = combat_->position(s.thrower);
                const float dx = sp.x - me.x, dy = sp.y - me.y, dz = sp.z - me.z;
                if (s.catch_dist > 0.0f && dx * dx + dy * dy + dz * dz < s.catch_dist * s.catch_dist) {
                    s.end_frame = frame_ + 11u;  // SWORD_CATCH (30 frames at speed 3) finishes at the 10th advance after its play
                    engine_loops_.saber_resolve(s.thrower, frame_, s.end_frame);
                    play_battle_clip(s.thrower, 0x6e, false, 3.0f, 0.1f);  // SWORD_CATCH (0x6e), speed 3 [port: blend 0.1]
                }
            }
        }
        if (!keep) continue;
        if (w != k) sabers_[w] = sabers_[k];
        ++w;
    }
    sabers_.resize(w);
}

void TacticalBattle::hg_holster_service() {
    // Service 0x635750 (interval 1), ascending id. Engaged: a current attack target (0x397a40), a running Berserker (SAP
    // +0x2cc), the current clip ATTACK / SPINMOVE, or a hero clash (+0x3b4, kUnitHeroClash). cu8j t03
    // (CU8F_T01_T02_T07_RE §2.6 / §2.7): a thrown saber is in flight from the throw up to and including the ability's end
    // (the stand-in scheduled by saber_schedule); on the end frame the service still sees it in flight, so the held draw
    // transition clears and the hum is unsuppressed on the next frame, as in retail.
    if (!hg_mode_) return;
    const objects::ObjectStore& st = hg_mode_->primary();
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || !engine_loops_.has_holster(u.id) || !st.alive(u.h)) continue;
        const HgHolsterType* ht = hg_holster_type(st.type(u.h));
        if (!ht) continue;
        const bool engaged = (combat_ && combat_->has_unit(u.id) && combat_->current_target(u.id) != tc::kNoObject) ||
                             (abilities_ && abilities_->is_active(u.id, ta::kBerserker)) || anim_engaged_clip(u.id) ||
                             (combat_ && combat_->has_unit(u.id) && (combat_->flags(u.id) & tc::kUnitHeroClash) != 0);
        // the scheduled throw, then the service (the saber in flight from the throw to the ability's end), then
        // the catch snap (only a real catch) and the end.
        engine_loops_.saber_service(u.id, frame_, true);
        engine_loops_.holster_service(u.id, ht->desc, engaged, engine_loops_.saber_in_flight(u.id), frame_);
        engine_loops_.saber_service(u.id, frame_, false);
    }
}

void TacticalBattle::hg_adopt(const Unit& u, SimRng& rng) {
    hg_holster_attach(u);  // before mode enter, so a holster hero starts suppressed (no hum)
    if (hg_engine_unit(u) || hg_walk_engine_unit(u)) engine_loops_.mode_enter(u.id, frame_);
    if (!hangars_ || u.type >= hangar_desc_.size() || hangar_desc_[u.type] < 0) return;
    if (hangars_->add_carrier(u.id, static_cast<uint32_t>(hangar_desc_[u.type]), frame_, &rng)) {
        hg_used_ = true;
        if (hg_spawn_off_) hangars_->set_spawn_enabled(u.id, false);  // bkg3 b0028: +0x3CB = 0 (tactical_battle.hpp)
    }
}

void TacticalBattle::hg_unit_removed(objects::ObjectId id) {
    engine_loops_.remove(id);
    if (contents_) {
        // Any removal leaves its container; a container's contents go with it (removed next frame [port: the original's
        // eject / kill policy for station contents is not specified]) and its build orders are refunded.
        if (contents_->remove(id)) prod_used_ = true;
        for (const objects::ObjectId o : contents_->remove_container(id)) {
            hg_orphans_.push_back(o);
            prod_used_ = true;
        }
    }
    if (production_)
        for (const th::BuildOrder& o : production_->builder_removed(id)) {
            hg_refund(o.id, o.built_fraction());
            prod_used_ = true;
        }
    if (!hangars_) return;
    if (hangars_->has_carrier(id)) hangars_->remove_carrier(id);
    if (hangars_->carrier_of(id) != tc::kNoObject) hangars_->squadron_removed(id, frame_);
}

// SP5 (read old, write new, commit in index order): the per-unit inputs (which service, speed / hyperspace or moving) come
// from const reads and are gathered in parallel into per-unit slots; EngineLoops (sorted records, an op list) is then
// serviced serially in unit order, as before.
void TacticalBattle::hg_engine_service() {
    struct In {
        uint8_t kind = 0;  // 0 none, 1 SimpleSpace locomotor service, 2 land Walk service
        bool flag = false;  // kind 1: in hyperspace (departing); kind 2: moving
        float speed = 0.0f;
    };
    const auto n = static_cast<uint32_t>(units_.size());
    std::vector<In> in(n);
    const auto fill = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (!u.alive || u.retreated) continue;
            if (hg_engine_unit(u)) {
                in[i] = {1, l1_jumps_.departing(u.id), movement_->view(u.id).speed};
            } else if (hg_walk_engine_unit(u)) {
                // cu8g t01 [port]: the Walk "moving" test is untraced (§3.3 [M]); an order in progress or speed, as kUnitMoving.
                const mv::UnitView v = movement_->view(u.id);
                in[i] = {2, v.has_goal || v.speed > 0.0f, 0.0f};
            }
        }
    };
    if (tick_.pf && n >= svc_parallel_min_) (*tick_.pf)(n, kSvcParallelGrain, fill);
    else fill(0, n);
    for (uint32_t i = 0; i < n; ++i) {
        if (in[i].kind == 1) engine_loops_.locomotor_service(units_[i].id, in[i].speed, in[i].flag, frame_);
        else if (in[i].kind == 2) engine_loops_.walk_service(units_[i].id, in[i].flag, frame_);
    }
}

bool TacticalBattle::hg_squadron_members(int32_t type, std::vector<int32_t>& members) const {
    members.clear();
    const objects::GameObjectTypes& types = catalog_->types();
    if (type < 0 || static_cast<size_t>(type) >= types.size()) return false;
    for (const std::string_view n : types.get(static_cast<objects::TypeIndex>(type), objects::tags::Squadron_Units)) {
        const objects::TypeIndex m = types.resolve_name(ascii_trim(n));
        if (m != objects::kNone) members.push_back(static_cast<int32_t>(m));
    }
    return !members.empty();
}

objects::ObjectId TacticalBattle::hg_spawn(TacticalMode& mode, int32_t type, int32_t owner, Vec3 origin, Vec3 facing, Vec3 ring_center,
                                          bool launched, SimRng& rng, std::vector<objects::ObjectId>& ordered, bool space_launch) {
    // A launched / produced unit: a squadron (company members at `origin` with `facing`, ids ascending, then its team
    // container) or a single ship on the first free ring spot around `ring_center`. Returns the object the hangar binds
    // (team container, else the first member / the ship); `ordered` gets the movable units for the initial order.
    objects::ObjectStore& store = mode.primary();
    objects::ObjectId bound = objects::kNoObjectId;
    std::vector<int32_t> members;
    const bool squadron = space_launch ? hg_squadron_members(type, members) : oi_company_members(type, members) && !members.empty();
    if (squadron) {
        // Squadron: the members at the bay origin with its facing (ids ascending), then the team container.
        std::vector<objects::ObjectHandle> hs;
        for (const int32_t m : members) {
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(m);
            sp.owner = owner;
            sp.position = origin;
            sp.facing = facing;
            const objects::ObjectHandle h = mode.spawn(sp, 1.0f);
            if (h) hs.push_back(h);
        }
        if (hs.empty()) return objects::kNoObjectId;
        uint32_t team_obj = 0xFFFFFFFFu, team_beh = 0xFFFFFFFFu, squad = 0;
        uint32_t ci = 0xFFFFFFFFu;
        if (bt_team(static_cast<uint32_t>(type), static_cast<uint32_t>(store.type(hs.front())), team_obj, team_beh, squad)) {
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(team_obj);
            sp.owner = owner;
            sp.position = origin;
            sp.facing = facing;
            const objects::ObjectHandle ch = store.create(sp);
            if (store.alive(ch)) {
                Container ct;
                ct.id = store.id(ch);
                ct.h = ch;
                ct.team = true;
                ct.type = team_beh;
                ct.owner = owner;
                ct.squad_type = static_cast<uint32_t>(type);  // S7 fighters: Squadron_Formation_Error_Tolerance
                ci = static_cast<uint32_t>(containers_.size());
                containers_.push_back(ct);
                ++stats_.containers;
            }
        }
        std::vector<tc::ObjectId> group;
        for (const objects::ObjectHandle h : hs) {
            const objects::ObjectId id = store.id(h);
            if (bt_adopt_built(mode, h, owner, 1.0f, &rng, false, ci) == 0xFFFFFFFFu) {
                store.destroy(h);
                continue;
            }
            if (Unit* u = unit_by_id(id)) {
                // q6 land end chain: a company without a team type (e.g. Boba_Fett_Team_Land_MP, one hero) has no
                // container, so bt_adopt_built left its members immobile (only map / team members move there). They move
                // like oi_spawn_unit's single units. Land production no longer comes here (SKIRMISH_SETUP §3.1: it
                // goes to the pool and lands through deploy, which moves such members); [port] kept for hangar launches.
                const objects::TypeIndex mt = store.type(h);
                if (ci == 0xFFFFFFFFu && !u->movable && movement_ && mode.movable(h) &&
                    catalog_->types().has_behavior(mt, objects::BehaviorSet::Union, objects::beh::Locomotor)) {
                    const auto ut = static_cast<uint32_t>(mt);
                    mv::UnitDesc md = mv::unit_desc_from_type(catalog_->types(), ut);
                    md.locomotor = mv::locomotor_kind_from_type(catalog_->types(), ut, space_ ? mv::MoveMode::Space : mv::MoveMode::Land);
                    const Vec3 p = store.position(h), f = store.facing(h);
                    md.id = id;
                    md.pos = {p.x, p.y};
                    md.z = p.z;
                    md.yaw_deg = dmath::atan2(f.y, f.x) * (180.0f / dmath::kPiF);
                    md.owner = owner;
                    mv_type_extents(md, ut);  // s78n t20
                    movement_->add_unit(md);
                    u->movable = true;
                }
                if (launched) u->flags_3a2 = static_cast<uint8_t>(u->flags_3a2 | 2u);  // hangar spawned (+0x3a2 |= 2)
                if (u->movable) ordered.push_back(id);
            }
            group.push_back(id);
        }
        if (ci != 0xFFFFFFFFu) {
            if (group.empty()) {
                containers_[ci].removed = true;
                store.destroy(containers_[ci].h);
            } else {
                abilities_->add_container(containers_[ci].id, desc_of(team_beh), owner, group, frame_, &rng);
                // cu8j t02 (MOVEMENT §4.7.3): SpawnSquadron 0x593960 runs the team helper 0x2a5a60, which adopts the
                // container (0x39bcb0, return 0x2a61d5): one ctor draw when it qualifies (space: a fighter member).
                (void)mv_adopt(mode, containers_[ci].h, rng);
                bound = containers_[ci].id;
            }
        } else if (!group.empty()) {
            bound = group.front();  // [port] no team type: the first member stands for the squadron
        }
    } else {
        // Single ship: the first free spot on rings r = 0, 200, ..., 800 around the flyout point, 45 degree steps
        // [port: "free" = no live battle unit within 100 units].
        Vec3 at = ring_center;
        bool found = false;
        for (int ring = 0; ring <= 4 && !found; ++ring) {
            const int steps = ring == 0 ? 1 : 8;
            for (int k = 0; k < steps && !found; ++k) {
                const float a = static_cast<float>(k) * (dmath::kPiF / 4.0f);
                const float rr = 200.0f * static_cast<float>(ring);
                const Vec3 p{ring_center.x + rr * dmath::cos(a), ring_center.y + rr * dmath::sin(a), ring_center.z};
                bool free = true;
                for (const Unit& u : units_) {
                    if (!u.alive || u.retreated || !store.alive(u.h)) continue;
                    const Vec3 q = store.position(u.h);
                    const float dx = q.x - p.x, dy = q.y - p.y;
                    if (dx * dx + dy * dy < 100.0f * 100.0f) {
                        free = false;
                        break;
                    }
                }
                if (free) {
                    at = p;
                    found = true;
                }
            }
        }
        // #327 t05 (0x595650 [H]): a space launch tests every ring spot and creates the ship only on one that passes; with
        // none free nothing is created (the unbound launch rolls back in HangarSystem::clear_requests).
        if (!found && space_launch) return objects::kNoObjectId;
        const objects::ObjectId id = oi_spawn_unit(mode, type, at, facing, owner);
        if (id == objects::kNoObjectId) return objects::kNoObjectId;
        bound = id;
        if (const Unit* u = unit_by_id(id); u && u->movable) ordered.push_back(id);
    }
    return bound;
}

void TacticalBattle::hg_tick(TacticalMode& mode, SimRng& rng) {
    if (!hangars_) return;
    // with the Hangar stream on, each carrier's entry / bay draws come from its own counter-based stream.
    if (svc_streams_ & (1u << static_cast<uint32_t>(tactical::services::StreamId::Hangar))) {
        const tactical::hangar::HangarSystem::StreamOf own = [this](tactical::hangar::ObjectId carrier) {
            return tactical::services::stream_rng(cfg_.session_seed, frame_, tactical::services::StreamId::Hangar,
                                                  static_cast<uint64_t>(static_cast<uint32_t>(carrier)));
        };
        hangars_->update(frame_, rng, &own);
    } else {
        hangars_->update(frame_, rng);
    }
    objects::ObjectStore& store = mode.primary();
    const std::vector<th::LaunchRequest> launches(hangars_->launches().begin(), hangars_->launches().end());
    for (const th::LaunchRequest& r : launches) {
        if (r.type < 0) continue;
        if (r.land) {  // a land structure's unit
            hg_land_launch(mode, r, rng);
            continue;
        }
        std::vector<objects::ObjectId> ordered;
        const objects::ObjectId bound =
            hg_spawn(mode, r.type, r.owner, hg_sv(r.origin), hg_sv(r.facing), hg_sv(r.flyout), true, rng, ordered, true);
        if (bound == objects::kNoObjectId) continue;
        hangars_->bind_launch(r.serial, bound);
        ++hg_launches_;
        std::vector<int32_t> squad_members;
        const bool squadron = hg_squadron_members(r.type, squad_members);  // #327 t05: Squadron_Units only (0x594dc0)
        // #50 t06 (§2.5 [H]): a single ship's launch (the faction's Reinforcements_Enroute_SFXEvent for the local player).
        if (!squadron) present(PresentationEventKind::HangarLaunch, r.owner, bound, r.type, 0);
        // Initial order (STATION_HANGARS_SOUND §2.5): escort -> guard the carrier (order kind 3 with the carrier as target;
        // block flags 0x02, slot goal = the carrier, Guard_Chase_Range, followed by the movement layer); else (a
        // station, or the carrier already gone) a formation move to the flyout point. S7 t25 (FIGHTER_FLYING §4.10 E): a
        // single launched ship (no Squadron_Units) gets no move order.
        if (!ordered.empty() && squadron) {
            const Unit* c = r.escort ? unit_by_id(r.carrier) : nullptr;
            if (c && c->alive && !c->retreated && store.alive(c->h)) {
                const Vec3 to = store.position(c->h);
                // the move carries the carrier as its object goal (Coordinator::Move_To kind 3): the movement
                // layer follows it (A1_READINGS §33.4.1).
                exec_move(mode, ordered, to.x, to.y, rng, mv::kNoFacing, false, mv::kMoveFlagGuardMove, false, c->id);
                fighter_order(ordered, mv::kMoveFlagGuardMove, Vec3{to.x, to.y, 0.0f}, c->id);
            } else {
                const Vec3 to = hg_sv(r.flyout);
                exec_move(mode, ordered, to.x, to.y, rng, mv::kNoFacing, false);
            }
        }
    }
    hangars_->clear_requests();
    // r3g t03 (signal 10): a land unit that has finished its exit move has left its structure (Close).
    for (const objects::ObjectId id : hangars_->leaving_units())
        if (hg_move_done(id)) hangars_->unit_left(id, frame_);
}

void TacticalBattle::hg_land_launch(TacticalMode& mode, const tactical::hangar::LaunchRequest& r, SimRng& rng) {
    // r3g t03 (0x594dc0 land branch): the unit (or a company: its members at the spawn point, then the team container) at
    // the spawn point with the spawn facing, spawned flag, then a move to the fly-out point (along the facing).
    // #44 t02 (Spawn_Garrison_On_Load, 0x593960 [H]): the bulk spawn (no leaving unit) creates its units at the fly-out
    // point itself, with the same facing, and gives them no move.
    const Vec3 at = r.leaving ? hg_sv(r.origin) : hg_sv(r.flyout);
    std::vector<objects::ObjectId> ordered;
    objects::ObjectId bound = objects::kNoObjectId;
    std::vector<int32_t> members;
    if (oi_company_members(r.type, members) && !members.empty()) {
        bound = hg_spawn(mode, r.type, r.owner, at, hg_sv(r.facing), at, true, rng, ordered);
    } else {
        bound = oi_spawn_unit(mode, r.type, at, hg_sv(r.facing), r.owner);
        if (Unit* u = unit_by_id(bound)) {
            u->flags_3a2 = static_cast<uint8_t>(u->flags_3a2 | 2u);  // spawned (+0x3a2 |= 2)
            if (u->movable) ordered.push_back(bound);
        }
    }
    if (bound == objects::kNoObjectId) return;
    hangars_->bind_launch(r.serial, bound);
    ++hg_launches_;
    if (r.leaving && !ordered.empty()) exec_move(mode, ordered, r.flyout.x, r.flyout.y, rng, mv::kNoFacing, false);
}

bool TacticalBattle::hg_move_done(objects::ObjectId id) const {
    // [port] signal 10 = the object's move finished: no goal left on the mover, or on every live member of a container.
    if (!movement_) return true;
    if (movement_->has_unit(id)) {
        const mv::UnitView v = movement_->view(id);
        return !v.has_goal && !v.pushed;
    }
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || u.container >= containers_.size() || containers_[u.container].id != id) continue;
        if (!movement_->has_unit(u.id)) continue;
        const mv::UnitView v = movement_->view(u.id);
        if (v.has_goal || v.pushed) return false;
    }
    return true;
}

void TacticalBattle::hg_station_upgrade(TacticalMode& mode, const tactical::abilities::SpawnRequest& q) {
    // legacy docs/re/STATION_HANGARS_SOUND.md §1.2 steps 2-11 (host order, ability SpawnPurpose::StationUpgrade).
    const objects::GameObjectTypes& types = catalog_->types();
    objects::ObjectStore& store = mode.primary();
    Unit* s = unit_by_id(q.source);
    if (!s || !s->alive || s->retreated || !store.alive(s->h)) return;
    const objects::TypeIndex next = types.resolve_name(hg_trim(types.get(static_cast<objects::TypeIndex>(s->type), objects::tags::Next_Level_Base)));
    if (next == objects::kNone || next >= types.size()) return;  // top level: no upgrade
    const objects::ObjectHandle sh = s->h;
    const int32_t owner = store.owner(sh);
    const Vec3 pos = store.position(sh), facing = store.facing(sh);
    // 3. S' for S's owner at S's position / facing: its own creation draws (hardpoints, SAP init, hangar first-due).
    const objects::ObjectId sid = q.source;
    const objects::ObjectId nid = oi_spawn_unit(mode, static_cast<int32_t>(next), pos, facing, owner);
    if (nid == objects::kNoObjectId) return;
    // 4, 9, 10 (hangar part): hardpoint copy by index, spawn flag, S dropped from the hangar.
    th::complete_station_upgrade(*combat_, hangars_.get(), sid, nid, frame_);
    // 5. contents S -> S' (list order; the upgrade object itself moves with them).
    if (contents_ && contents_->move_all(sid, nid) > 0) prod_used_ = true;
    // 7-8. tech +1 for the upgrade object's owner, then every ally in player order [port: battle-local bonus]; each
    // bumped player's build orders at S continue at S' (progress kept).
    const objects::ObjectHandle uh = store.find(q.target);
    const int32_t o = store.alive(uh) ? store.owner(uh) : owner;
    auto bump = [&](int32_t p) {
        ++hg_tech_bonus_[static_cast<size_t>(p)];
        if (production_ && production_->retarget(p, sid, nid) > 0) prod_used_ = true;
    };
    if (o >= 0 && static_cast<size_t>(o) < hg_tech_bonus_.size()) {
        bump(o);
        for (size_t p = 0; p < hg_tech_bonus_.size(); ++p)
            if (static_cast<int32_t>(p) != o && !combat_->is_enemy(o, static_cast<int32_t>(p))) bump(static_cast<int32_t>(p));
    }
    // 6 / 11: the host copies selection and control groups and plays the announcement (station_upgrades()).
    hg_upgrades_.push_back(StationUpgrade{sid, nid, o});
    // 10. S removed silently (no death clone, explosion or survivors); its contents list is empty after the move.
    if (contents_)
        for (const objects::ObjectId left : contents_->remove_container(sid)) hg_orphans_.push_back(left);
    if (Unit* again = unit_by_id(sid)) bt_kill_silently(mode, again->h);
    hg_used_ = true;
}

// ---- station contents / skirmish tactical production (contents.hpp HOST WIRING) ----

bool TacticalBattle::hg_type_buildable(int32_t player, objects::TypeIndex type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (!production_enabled() || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return false;
    if (type == objects::kNone || type >= types.size()) return false;
    // mcx4 t04 (check 0x497140, first test [H]; SKIRMISH_SETUP §7): the type's Tactical_Production_Queue (+0xa30) must be
    // Tactical_Units (2) or Tactical_Upgrades (3); the default -1 (and Land / Space) is never built in a battle.
    if (hg_queue_of(type) < 0) return false;
    if (std::find(types_used_.begin(), types_used_.end(), static_cast<uint32_t>(type)) == types_used_.end()) return false;
    // skm1 t02 (0x288b80): named heroes (+0x13 Is_Named_Hero) only with the heroes option bit 0x1, skirmish super weapons
    // (+0x1c Is_Skirmish_Tactical_Super_Weapon) only with bit 0x4 (BattleConfig::skirmish_options, skirmish battles).
    if (cfg_.skirmish && cfg_.skirmish_options.set) {
        if (!cfg_.skirmish_options.heroes && types.get(type, objects::tags::Is_Named_Hero)) return false;
        if (!cfg_.skirmish_options.super_weapons && types.get(type, objects::tags::Is_Skirmish_Tactical_Super_Weapon)) return false;
    }
    return true;
}

namespace {
// The builder type's buildable-list entries in `faction`'s row (buildable_list_tag, #660): the tokens naming a type
// after the faction's row marker; a token naming no type is a row marker.
// hg_same(a, b) == (hg_match_key(a) == hg_match_key(b)): trimmed, upper case.
std::string hg_match_key(std::string_view s) {
    std::string k(ascii_trim(s));
    for (char& c : k) c = ascii_to_upper(c);
    return k;
}
// The match keys of those tokens.
std::vector<std::string> hg_row_tokens(const objects::GameObjectTypes& types, const objects::ListTag& tag, objects::TypeIndex builder_type,
                                       const std::string& faction) {
    std::vector<std::string> out;
    bool in_row = false;
    for (const std::string_view tok : types.get(builder_type, tag)) {
        if (types.resolve_name(hg_trim(tok)) == objects::kNone) {
            in_row = hg_same(tok, faction);
            continue;
        }
        if (in_row) out.push_back(hg_match_key(tok));
    }
    return out;
}
}  // namespace

void TacticalBattle::hg_builders(const objects::ObjectStore& st, int32_t player, std::span<const objects::TypeIndex> types_in,
                                 std::vector<std::vector<objects::ObjectId>>& out, HgRowCache* rows) const {
    out.assign(types_in.size(), {});
    // the types passing the tests before the builder and the type-only ones after its list (price and time, #663); the
    // builders are the player's own (tactical_builders), so the list row is the player's faction
    std::vector<size_t> ok;
    for (size_t i = 0; i < types_in.size(); ++i)
        if (hg_type_buildable(player, types_in[i]) && hg_type_priced(types_in[i])) ok.push_back(i);
    if (ok.empty()) return;
    const objects::GameObjectTypes& types = catalog_->types();
    std::string faction;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(player)].faction;
    if (f < galaxy_->rules().factions.size()) faction = galaxy_->rules().factions[f].name;
    // the types by name match key (two types may share one)
    std::unordered_map<std::string, std::vector<size_t>> by_name;
    for (const size_t i : ok)
        by_name[hg_match_key(types_in[i] < galaxy_->rules().types.size() ? std::string_view(galaxy_->rules().types[types_in[i]].name)
                                                                         : std::string_view())]
            .push_back(i);
    // hg_build_check's unit test: the last units_ entry with the id decides (reverse order, stable sort, first kept)
    std::vector<std::pair<objects::ObjectId, bool>> unit_live;
    unit_live.reserve(units_.size());
    for (auto u = units_.rbegin(); u != units_.rend(); ++u) unit_live.emplace_back(u->id, u->alive && !u->retreated);
    std::stable_sort(unit_live.begin(), unit_live.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    unit_live.erase(std::unique(unit_live.begin(), unit_live.end(), [](const auto& a, const auto& b) { return a.first == b.first; }),
                    unit_live.end());
    // per builder type: the indexes of `types_in` its faction row lists (the tests are all-of: the cheap ones first)
    std::unordered_map<objects::TypeIndex, std::vector<size_t>> lists;
    HgRowCache local;
    HgRowCache& row_cache = rows ? *rows : local;
    const auto listed_for = [&](objects::TypeIndex bt) -> const std::vector<size_t>& {
        auto it = lists.find(bt);
        if (it == lists.end()) {
            const uint64_t key = (static_cast<uint64_t>(bt) << 32) | f;
            auto row = row_cache.find(key);
            if (row == row_cache.end()) row = row_cache.emplace(key, hg_row_tokens(types, buildable_list_tag(), bt, faction)).first;
            std::vector<size_t> listed;  // each type once, whatever the number of tokens naming it
            for (const std::string& tok : row->second)
                if (const auto n = by_name.find(tok); n != by_name.end()) listed.insert(listed.end(), n->second.begin(), n->second.end());
            std::sort(listed.begin(), listed.end());
            listed.erase(std::unique(listed.begin(), listed.end()), listed.end());
            it = lists.emplace(bt, std::move(listed)).first;
        }
        return it->second;
    };
    // The player's active objects that are live battle units: walked from the units (fewer than the player's objects;
    // the store's owned_by(player) holds exactly the objects it owns, and the lists are sorted below).
    for (const auto& [id, live] : unit_live) {
        if (!live) continue;
        const objects::ObjectHandle h = st.find(id);
        if (!st.active(h) || !st.alive(h) || st.owner(h) != player) continue;
        for (const size_t i : listed_for(st.type(h))) out[i].push_back(id);
    }
    for (std::vector<objects::ObjectId>& v : out) std::sort(v.begin(), v.end());
}

uint8_t TacticalBattle::hg_build_check(const objects::ObjectStore& st, int32_t player, objects::ObjectId builder,
                                       objects::TypeIndex type) const {
    if (!hg_type_buildable(player, type)) return 1;
    const objects::GameObjectTypes& types = catalog_->types();
    // #663 (0x497140 [H]): the builder is the player's or an ally's (0x39a2c0: relation 0, bt_allied).
    const objects::ObjectHandle bh = st.find(builder);
    if (!st.alive(bh)) return 1;
    const int32_t builder_owner = st.owner(bh);
    if (builder_owner != player && !bt_allied(player, builder_owner)) return 1;
    bool unit = false;
    for (const Unit& u : units_)
        if (u.id == builder) unit = u.alive && !u.retreated;
    if (!unit) return 1;
    // The builder type's buildable list (buildable_list_tag, #660), the row of the builder owner's faction (#663, 0x497140
    // [H]: an ally's builder offers its own faction's row).
    std::string faction;
    if (builder_owner >= 0 && static_cast<size_t>(builder_owner) < galaxy_->players().size()) {
        const uint32_t f = galaxy_->players()[static_cast<size_t>(builder_owner)].faction;
        if (f < galaxy_->rules().factions.size()) faction = galaxy_->rules().factions[f].name;
    }
    const std::string name = type < galaxy_->rules().types.size() ? galaxy_->rules().types[type].name : std::string();
    bool listed = false, in_row = false;
    for (const std::string_view tok : types.get(st.type(bh), buildable_list_tag())) {
        if (types.resolve_name(hg_trim(tok)) == objects::kNone) {
            in_row = hg_same(tok, faction);
            continue;
        }
        listed = listed || (in_row && hg_same(tok, name));
    }
    if (!listed) return 1;
    if (!hg_type_priced(type)) return 1;  // #663
    return hg_build_limits(st, player, type);
}

// #663 (0x497140 [H]): the price 0x496d80 (tactical_price) and the build time 0x496f00 (Tactical_Build_Time_Seconds x the
// GC Tactical_Build_Time_Multiplier; the AI and corruption factors are > 0) must both be > 0. [port] tested after the list
// (retail: after the build limits): parity tier 1, the same types are buildable (only the port's HUD block code of a type
// failing both differs).
bool TacticalBattle::hg_type_priced(objects::TypeIndex type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (tactical_price(type) <= 0) return false;
    return static_cast<float>(types.get(type, objects::tags::Tactical_Build_Time_Seconds)) * catalog_->tactical_build_time_multiplier() > 0.0f;
}

namespace {
uint64_t hg_count_key(objects::TypeIndex type, int32_t owner) {
    return (static_cast<uint64_t>(type) << 32) | static_cast<uint32_t>(owner);
}
}  // namespace

uint32_t TacticalBattle::HgTypeCounts::get(objects::TypeIndex type, int32_t owner) const {
    const uint64_t k = hg_count_key(type, owner);
    const auto it = std::lower_bound(n.begin(), n.end(), k, [](const std::pair<uint64_t, uint32_t>& e, uint64_t x) { return e.first < x; });
    return it != n.end() && it->first == k ? it->second : 0u;
}

TacticalBattle::HgTypeCounts TacticalBattle::hg_type_counts(const objects::ObjectStore& st) {
    std::vector<uint64_t> keys;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h)) keys.push_back(hg_count_key(st.type(h), st.owner(h)));
    std::sort(keys.begin(), keys.end());
    HgTypeCounts c;
    for (const uint64_t k : keys) {
        if (c.n.empty() || c.n.back().first != k) c.n.emplace_back(k, 0u);
        ++c.n.back().second;
    }
    return c;
}

uint8_t TacticalBattle::hg_build_limits(const objects::ObjectStore& st, int32_t player, objects::TypeIndex type,
                                        const HgTypeCounts* counts) const {
    const objects::GameObjectTypes& types = catalog_->types();
    // Tactical_Build_Prerequisites: every listed type owned alive by the player [port: all-of].
    for (const std::string_view tok : types.get(type, objects::tags::Tactical_Build_Prerequisites)) {
        const objects::TypeIndex pre = types.resolve_name(hg_trim(tok));
        if (pre == objects::kNone) continue;
        bool have = false;
        if (counts) {
            have = counts->get(pre, player) > 0;
        } else {
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.active(h) && st.type(h) == pre && st.owner(h) == player) {
                    have = true;
                    break;
                }
        }
        if (!have) return 4;
    }
    // mcx4 t04 (check 0x497140, SKIRMISH_SETUP §7 [H]): the lifetime limits. Build_Limit_Lifetime_Per_Player (+0x888) and
    // Build_Limit_Lifetime_For_All_Allies (+0x88c): 0 refuses; > 0 refuses once the lifetime count (player +0x198, read by
    // 0x281c70) reaches it - the player's own count, or the sum over the player and its allies. [port] the lifetime count
    // is the galactic campaign's built count (GalacticSim player `built`) plus this battle's completed builds; 0x281c70's
    // company / squadron member terms (+0x958, +0x938, +0x978) are not added.
    auto lifetime = [&](int32_t p) -> int64_t {
        int64_t n = production_->built_count(p, static_cast<int32_t>(type));
        if (p >= 0 && static_cast<size_t>(p) < galaxy_->players().size())
            for (const auto& [bt, k] : galaxy_->players()[static_cast<size_t>(p)].built)
                if (bt == static_cast<uint32_t>(type)) n += k;
        return n;
    };
    const int32_t life_own = types.get(type, objects::tags::Build_Limit_Lifetime_Per_Player);  // default -1: none
    if (life_own == 0 || (life_own > 0 && lifetime(player) >= life_own)) return 5;
    const int32_t life_allies = types.get(type, objects::tags::Build_Limit_Lifetime_For_All_Allies);  // default -1: none
    if (life_allies == 0) return 5;
    if (life_allies > 0) {
        int64_t n = 0;
        for (uint32_t p = 0; p < bt_players_; ++p)
            if (static_cast<int32_t>(p) == player || (combat_ && !combat_->is_enemy(player, static_cast<int32_t>(p)))) n += lifetime(static_cast<int32_t>(p));
        if (n >= life_allies) return 5;
    }
    // Build_Limit_Current_For_All_Allies: live objects of the player and allies plus their queued orders.
    const int32_t limit = types.get(type, objects::tags::Build_Limit_Current_For_All_Allies);  // default -1: none
    if (limit > 0) {
        auto allied = [&](int32_t o) { return o == player || (o >= 0 && combat_ && !combat_->is_enemy(player, o)); };
        uint32_t n = 0;
        if (counts) {
            for (auto it = std::lower_bound(counts->n.begin(), counts->n.end(), hg_count_key(type, 0),
                                            [](const std::pair<uint64_t, uint32_t>& e, uint64_t x) { return (e.first >> 32) < (x >> 32); });
                 it != counts->n.end() && (it->first >> 32) == static_cast<uint64_t>(type); ++it)
                if (allied(static_cast<int32_t>(static_cast<uint32_t>(it->first)))) n += it->second;
        } else {
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.active(h) && st.type(h) == type && allied(st.owner(h))) ++n;
        }
        for (uint32_t p = 0; p < bt_players_; ++p)
            if (allied(static_cast<int32_t>(p))) n += production_->count_type(static_cast<int32_t>(p), static_cast<int32_t>(type));
        if (n >= static_cast<uint32_t>(limit)) return 5;
    }
    // skai t10 (STRATEGIC_GAPS 23, the galactic rule; SKAI_T06_LAND_RUNS 3 item 6: retail fields one Han_Solo_Team_Land_MP,
    // the port landed a second while the first lived): Build_Limit_Current_Per_Player 0 -> fail; > 0 -> the player's live
    // count + queued orders < limit. [port] Live count = the player's battle participants of that type (one per galactic-level
    // object: a company counts once) that wait in the reinforcement pool or are on the field with a live unit.
    const int32_t per_player = types.get(type, objects::tags::Build_Limit_Current_Per_Player);  // default -1: none
    if (per_player == 0) return 5;
    if (per_player > 0) {
        uint32_t n = production_->count_type(player, static_cast<int32_t>(type));
        for (const Participant& q : parts_)
            if (q.owner == player && q.type == static_cast<uint32_t>(type) && ((q.reserve && !q.deployed) || (q.deployed && q.alive > 0))) ++n;
        if (n >= static_cast<uint32_t>(per_player)) return 5;
    }
    return 0;
}

std::vector<TacticalBattle::BuildOptionInfo> TacticalBattle::station_build_options(const objects::ObjectStore& st, int32_t player,
                                                                                   objects::ObjectId builder) const {
    std::vector<BuildOptionInfo> out;
    if (!production_enabled() || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return out;
    const objects::ObjectHandle bh = st.find(builder);
    if (!st.alive(bh) || st.owner(bh) != player) return out;
    const objects::GameObjectTypes& types = catalog_->types();
    std::string faction;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(player)].faction;
    if (f < galaxy_->rules().factions.size()) faction = galaxy_->rules().factions[f].name;
    const float credits = credits_get_ ? credits_get_(player) : 0.0f;
    bool in_row = false;
    for (const std::string_view tok : types.get(st.type(bh), buildable_list_tag())) {
        const objects::TypeIndex t = types.resolve_name(hg_trim(tok));
        if (t == objects::kNone) {
            in_row = hg_same(tok, faction);
            continue;
        }
        if (!in_row) continue;
        BuildOptionInfo o;
        o.type = static_cast<int32_t>(t);
        o.cost = tactical_price(t);  // #660: 0x496d80's base price 0x3743f0 (campaign: _Campaign, else _Multiplayer)
        for (const th::BuildOrder& q : production_->queue(player))
            if (q.builder == builder && q.type == o.type) ++o.queued;
        const uint8_t c = hg_build_check(st, player, builder, t);
        if (c == 1) continue;  // not buildable here (e.g. outside the battle tables)
        o.block = c != 0 ? c : (static_cast<float>(o.cost) > credits ? uint8_t{3} : uint8_t{0});
        if (o.block == 0 && hg_queue_full(player, t)) o.block = 1;  // QueueFull (build bar item 4)
        out.push_back(o);
    }
    return out;
}

void TacticalBattle::hg_refund(uint32_t order, float done) {
    for (const HgOrderCost& c : hg_order_cost_)
        if (c.order == order) {
            // #222 (legacy docs/re/BKG1_RE_ANSWERS.md §7.3 [H]): cancel 0x498820 refunds 0x499000(entry), the full price for
            // a payer charged up front (a FoC human) and clamp(1 - remaining / total, 0, 1) x price for one that is not
            // (0x289050 true: every AI player, whose plan escrow paid), through Add_Credits with the AI notify on
            // (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md Q3).
            const float refund = c.ai ? std::clamp(done, 0.0f, 1.0f) * c.cost : c.cost;
            if (refund > 0.0f) credits_add_notified(c.player, refund);
            break;
        }
    hg_forget(order);
}

void TacticalBattle::hg_forget(uint32_t order) {
    for (size_t i = 0; i < hg_order_cost_.size(); ++i)
        if (hg_order_cost_[i].order == order) {
            hg_order_cost_.erase(hg_order_cost_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
}

commands::RejectReason TacticalBattle::hg_production_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev, bool ai) {
    using R = commands::RejectReason;
    if (!production_enabled()) return R::Unhandled;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::ObjectStore& st = mode.primary();
    const uint32_t loc = ev.u("location");
    if (loc == commands::kNoObject || loc > 0x7FFFFFFFu) return R::InvalidTarget;
    const auto builder = static_cast<objects::ObjectId>(loc);
    const auto p = static_cast<int32_t>(player);
    if (ev.u("cancel") != 0) {
        // The index-th order of the player at this builder (queue order).
        uint32_t k = 0;
        const uint32_t want = ev.u("index");
        for (const th::BuildOrder& o : production_->queue(p)) {
            if (o.builder != builder) continue;
            if (k++ != want) continue;
            const uint32_t id = o.id;
            const float done = o.built_fraction();
            present(PresentationEventKind::ProductionCanceled, p, builder, o.type, id);  // ref2 t02 (before cancel drops o)
            production_->cancel(id);
            hg_refund(id, done);
            prod_used_ = hg_used_ = true;
            return R::None;
        }
        return R::InvalidTarget;
    }
    const auto type = static_cast<objects::TypeIndex>(ev.u("type_index"));
    if (!hg_buildable(st, p, builder, type)) return R::NotAllowed;
    if (hg_queue_full(p, type)) return R::NotAllowed;  // a human's queue holds Max_Build_Queue entries
    // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §7.3 item 3): enqueue 0x496a20 tests and takes the full cost only when 0x289050
    // is false (a FoC human); an AI player's entry is not charged here: its plan paid the price at accept into an escrow
    // that this accepted enqueue draws down (tactical_ai.cpp). The entry still keeps the price, for the cancel refund (#222).
    const auto cost = static_cast<float>(tactical_price(type));  // #660: 0x496d80's base price 0x3743f0 (campaign: _Campaign)
    if (!ai && cost > 0.0f) {
        const float have = credits_get_ ? credits_get_(p) : 0.0f;
        if (have < cost) return R::CannotAfford;
        if (credits_add_) credits_add_(p, -cost);
    }
    // 0x496f00: Tactical_Build_Time_Seconds x the AI difficulty multiplier for a non-human AI player (Space_ /
    // Land_Build_Time_Multiplier, set by BattleAi), in the order of SKIRMISH_SETUP §3 [H]: seconds x GC
    // Tactical_Build_Time_Multiplier (shipped 1.0) x the AI multiplier. [port] The build-time modifiers (list 10)
    // are not applied. mcx4 t07 (Q7.2): in a campaign battle the faction's
    // Corruption_Tactical_Production_Time_Multipliers entry (planet corrupted ? 1 : 0) multiplies the time (#660: reached by
    // a campaign battle's production; a skirmish has no factor). [port] Corruption_Tactical_Production_Price_Multipliers is not
    // applied (FoC ships 1.0, 1.0: parity tier 1, the same price). 0x496d80's own price factor applies only
    // while a tactical price modifier is active for the type; the port has no such modifier map, so it is not applied.
    float seconds = static_cast<float>(types.get(type, objects::tags::Tactical_Build_Time_Seconds));  // int field
    seconds = seconds * catalog_->tactical_build_time_multiplier();
    if (static_cast<size_t>(p) < ai_build_time_mult_.size()) seconds *= ai_build_time_mult_[static_cast<size_t>(p)];
    if (!cfg_.skirmish && galaxy_)
        seconds *= galaxy_->tactical_corruption_multiplier(req_.info.planet, p, galactic::GalacticSim::TacticalCorruption::ProductionTime);
    const uint32_t id = production_->enqueue(p, builder, static_cast<int32_t>(type), seconds, frame_, static_cast<uint8_t>(hg_queue_of(type)));
    hg_order_cost_.push_back(HgOrderCost{id, p, cost, ai});
    present(PresentationEventKind::ProductionBegin, p, builder, static_cast<int32_t>(type), id);  // ref2 t02
    prod_used_ = hg_used_ = true;
    return R::None;
}

void TacticalBattle::track_upgrade(bool add, objects::ObjectHandle h, const objects::ObjectStore& store) {
    // #459: campaign battles only (the persistence gate of the pads, 0x42f160).
    if (!upgrade_track_ || cfg_.skirmish || req_.sandbox || !store.exists(h)) return;
    upgrade_track_(add, store.owner(h), static_cast<uint32_t>(store.type(h)));
}

void TacticalBattle::hg_remove_silently(objects::ObjectId id, const objects::ObjectStore& store) {
    if (contents_ && contents_->remove(id)) prod_used_ = true;
    if (unit_by_id(id)) return;  // battle units: bt_kill_silently does the rest
    if (abilities_ && abilities_->has_object(id)) abilities_->remove(id);
    for (size_t i = 0; i < hg_upgrade_objs_.size(); ++i)
        if (hg_upgrade_objs_[i].id == id) {
            // #459 (0x379df0 -> 0x4bb690): an upgrade object that loses its container leaves the planet's records.
            track_upgrade(false, hg_upgrade_objs_[i].h, store);
            hg_upgrade_objs_.erase(hg_upgrade_objs_.begin() + static_cast<std::ptrdiff_t>(i));
            prod_used_ = true;
            break;
        }
}

void TacticalBattle::hg_production(TacticalMode& mode, SimRng& rng) {
    objects::ObjectStore& store = mode.primary();
    // Contents of containers removed last frame: removed silently [port].
    if (!hg_orphans_.empty()) {
        const std::vector<objects::ObjectId> orphans = std::move(hg_orphans_);
        hg_orphans_.clear();
        for (const objects::ObjectId id : orphans) {
            // mcx4 t04 (REMAINING_GAPS §1.4 callers, kill path 0x391310 [H]; STATION_HANGARS_SOUND §2.9: Kill kills the
            // contents list): in a skirmish an object with Tactical_Destruction_Decrements_Tech_Level that dies lowers its
            // owner's tech level by 1 (the owner only, no ally sweep). [M] the orphaned contents of a dead container count
            // as killed. ledger: consumes GameObjectType.Tactical_Destruction_Decrements_Tech_Level
            if (cfg_.skirmish) {
                const objects::ObjectHandle oh = store.find(id);
                if (store.alive(oh) && catalog_->types().get(store.type(oh), objects::tags::Tactical_Destruction_Decrements_Tech_Level)) {
                    const int32_t ow = store.owner(oh);
                    if (ow >= 0 && static_cast<size_t>(ow) < hg_tech_bonus_.size()) --hg_tech_bonus_[static_cast<size_t>(ow)];
                }
            }
            hg_remove_silently(id, store);
            bt_kill_silently(mode, store.find(id));
        }
    }
    if (!production_enabled()) return;
    const objects::GameObjectTypes& types = catalog_->types();
    production_->update(frame_);
    const std::vector<th::BuildOrder> done(production_->completed().begin(), production_->completed().end());
    production_->clear_completed();
    for (const th::BuildOrder& o : done) {
        prod_used_ = hg_used_ = true;
        hg_forget(o.id);
        const Unit* b = unit_by_id(o.builder);
        if (!b || !b->alive || b->retreated || !store.alive(b->h) || o.type < 0) continue;  // builder gone: dropped
        present(PresentationEventKind::ProductionCompleted, o.player, o.builder, o.type, o.id);  // ref2 t02
        const auto t = static_cast<objects::TypeIndex>(o.type);
        const Vec3 pos = store.position(b->h), facing = store.facing(b->h);
        if (dummy_upgrade_behavior() != objects::kNoBehavior && types.has_behavior(t, objects::BehaviorSet::Union, dummy_upgrade_behavior())) {
            // DUMMY_UPGRADE: an object of the player in the builder's contents (no combat unit); its Skirmish_Automatic
            // ability (e.g. Starbase_Upgrade_Ability) is scheduled by add_container.
            objects::SpawnParams sp;
            sp.type = t;
            sp.owner = o.player;
            sp.position = pos;
            sp.facing = facing;
            const objects::ObjectHandle h = store.create(sp);
            if (!store.alive(h)) continue;
            const objects::ObjectId id = store.id(h);
            contents_->add(o.builder, id);
            const std::vector<tc::ObjectId> none;
            abilities_->add_container(id, desc_of(static_cast<uint32_t>(t)), o.player, none, frame_, &rng);
            hg_upgrade_objs_.push_back(HgUpgradeObject{id, h});
            track_upgrade(true, h, store);  // #459 (0x498170 -> 0x4b7090): the planet's persistent upgrade objects
            // s78n t20 fix (SKIRMISH_SETUP §3 "Completion (0x498f70)": signal 0x22 is raised for every finished build,
            // before the DUMMY_UPGRADE branch; AI_GALACTIC_3 §1.11: the AI build task waits for it): the upgrade's
            // completion is reported too (no pool entry). Without it a land task force whose to-produce list holds an
            // upgrade never finished Produce_Force - Tactical_Multiplayer_Build_Land_Units_Generic (not removable by
            // the goal system) then held its plan for the rest of the battle and its player built no more units.
            // [port] land only: in space the AI claims the new object of the type (claim_produced).
            if (!space_) {
                ProductionDone d;
                d.player = o.player;
                d.type = static_cast<uint32_t>(t);
                records_.production_done_.push_back(d);
            }
        } else if (!space_) {
            // q6 t19 (SKIRMISH_SETUP §3 / §3.1 item 1): a finished land build never spawns. 0x27fad0 appends the type to
            // the player's reinforcement pool; the human / AI Reinforce drops it later through its landing object
            // (Company_Transport_Unit, A1_READINGS §35). Signal 0x22 (production_done) tells the AI build task.
            ProductionDone d;
            d.player = o.player;
            d.type = static_cast<uint32_t>(t);
            (void)add_built_reserve(o.player, d.type, d.key);
            records_.production_done_.push_back(d);
        } else {
            // Space: the normal tactical spawn at the builder [port: SKIRMISH_SETUP §3 puts space builds in the pool too;
            // no initial order].
            std::vector<objects::ObjectId> ordered;
            (void)hg_spawn(mode, o.type, o.player, pos, facing, pos, false, rng, ordered);
        }
        // mcx4 t04 (build service 0x498170 [H], REMAINING_GAPS §1.4): a finished build of a type with
        // Tactical_Build_Increments_Tech_Level sets every player allied with the builder's owner (itself included) that
        // has the same faction to the owner's tech level + 1 (FoC: the skirmish EC_ / RC_ / UC_Level_*_Tech_Upgrade).
        if (types.get(t, objects::tags::Tactical_Build_Increments_Tech_Level)) hg_raise_tech(o.player);
    }
}

int32_t TacticalBattle::hg_queue_of(objects::TypeIndex type) const {
    const int32_t q = catalog_->types().get(type, objects::tags::Tactical_Production_Queue);
    return q == 2 || q == 3 ? q - 2 : -1;  // the build manager's queue index (+0 / +0x18)
}

bool TacticalBattle::hg_queue_full(int32_t player, objects::TypeIndex type) const {
    // mcx4 t04 (SKIRMISH_SETUP §3 [H], build bar item 4): a human player's queue for the type's Tactical_Production_Queue
    // takes fewer than GC Max_Build_Queue entries; an AI player is not limited.
    if (!production_ || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return false;
    if (!galaxy_->players()[static_cast<size_t>(player)].human) return false;
    const int32_t q = hg_queue_of(type);
    if (q < 0) return false;
    const int32_t cap = galaxy_->rules().constants.max_build_queue;
    return static_cast<int64_t>(production_->count_queue(player, static_cast<uint8_t>(q))) >= static_cast<int64_t>(cap);
}

void TacticalBattle::hg_raise_tech(int32_t player) {
    if (player < 0 || static_cast<size_t>(player) >= hg_tech_bonus_.size() || static_cast<size_t>(player) >= galaxy_->players().size()) return;
    const int32_t next = hg_tech(player) + 1;
    const uint32_t faction = galaxy_->players()[static_cast<size_t>(player)].faction;
    for (size_t p = 0; p < hg_tech_bonus_.size() && p < galaxy_->players().size(); ++p) {
        const auto pi = static_cast<int32_t>(p);
        if (pi != player && (!combat_ || combat_->is_enemy(player, pi))) continue;  // 0x2823e0: allied (itself included)
        if (galaxy_->players()[p].faction != faction) continue;
        hg_tech_bonus_[p] = next - static_cast<int32_t>(galaxy_->players()[p].tech_level);
    }
    prod_used_ = true;
}

void TacticalBattle::set_garrison_spawn(objects::ObjectId id, bool on) {
    if (!hangars_ || !hangars_->has_carrier(id)) return;
    hangars_->set_spawn_enabled(id, on);
    hg_used_ = true;
}

void TacticalBattle::hg_publish_engine_requests() {
    records_.engine_loop_requests_.assign(engine_loops_.requests().begin(), engine_loops_.requests().end());
    engine_loops_.clear_requests();
}

void TacticalBattle::hg_hash(StateHasher& h) const {
    if (hangars_) hangars_->hash(h);
    h.u32(hg_launches_);
    h.u32(static_cast<uint32_t>(hg_tech_bonus_.size()));
    for (const int32_t t : hg_tech_bonus_) h.i32(t);
    if (!prod_used_) return;  // station contents / tactical production (absent until used)
    if (contents_) contents_->hash(h);
    if (production_) production_->hash(h);
    h.u32(static_cast<uint32_t>(hg_order_cost_.size()));
    for (const HgOrderCost& c : hg_order_cost_) {
        h.u32(c.order);
        h.i32(c.player);
        h.f32(c.cost);
        h.boolean(c.ai);
    }
    h.u32(static_cast<uint32_t>(hg_upgrade_objs_.size()));
    for (const HgUpgradeObject& u : hg_upgrade_objs_) h.i32(u.id);
}

}  // namespace alamo::sim

namespace alamo::sim {

// ---- planet-bonus upgrade objects (legacy docs/re/GALAB_ABILITIES_RE.md §4.3) ----------------------------------------

void TacticalBattle::ga_add_types() {
    if (cfg_.skirmish) {  // no galactic planets behind a skirmish
        ga_upgrades_.clear();
        corruption_upgrades_.clear();
    }
    if (!tables_ || (ga_upgrades_.empty() && corruption_upgrades_.empty())) return;
    const size_t before = types_used_.size();
    for (const auto* list : {&ga_upgrades_, &corruption_upgrades_})
        for (const auto& [player, t] : *list) {
            (void)player;
            if (std::find(types_used_.begin(), types_used_.end(), t) == types_used_.end()) types_used_.push_back(t);
        }
    if (types_used_.size() != before) tables_extend();
}

void TacticalBattle::ga_spawn_upgrades(TacticalMode& mode) {
    // 0x2afc10 per battle player [H]: each listed type that has no Previous_Upgrade_Level_Type (type +0xa60) and is not
    // yet owned by the player at that level or a later one (the Next_Upgrade_Level_Type chain, type +0xa70) is created
    // for the player at the origin (0x29f810). The affiliation test (0x3751a0) was applied when the list was made.
    // [port] The object joins the ability system like a produced DUMMY_UPGRADE (add_container), so its automatic
    // abilities apply; it is tracked with the production upgrades (hashed and saved with them).
    // #68: then the per-planet corruption upgrades (set_corruption_upgrades), with no level or ownership test.
    if (!ga_spawn_ || !abilities_) {  // a battle rebuilt by a save load (its objects come from the save), or no abilities
        ga_upgrades_.clear();
        corruption_upgrades_.clear();
        return;
    }
    const objects::GameObjectTypes& types = catalog_->types();
    objects::ObjectStore& store = mode.primary();
    const auto owns_level = [&](int32_t player, uint32_t t) {
        for (int guard = 0; guard < 16 && t < types.size(); ++guard) {
            for (const objects::ObjectHandle h : store.all_objects())
                if (store.alive(h) && store.owner(h) == player && static_cast<uint32_t>(store.type(h)) == t) return true;
            const objects::TypeIndex next =
                types.resolve_name(hg_trim(types.get(static_cast<objects::TypeIndex>(t), objects::tags::Next_Upgrade_Level_Type)));
            if (next == objects::kNone) break;
            t = static_cast<uint32_t>(next);
        }
        return false;
    };
    const auto spawn = [&](int32_t player, uint32_t t) {  // 0x29f810 at the origin
        objects::SpawnParams sp;
        sp.type = static_cast<objects::TypeIndex>(t);
        sp.owner = player;
        sp.position = Vec3{};
        sp.facing = Vec3{1.0f, 0.0f, 0.0f};
        const objects::ObjectHandle h = store.create(sp);
        if (!store.alive(h)) return;
        const objects::ObjectId id = store.id(h);
        const std::vector<tc::ObjectId> none;
        abilities_->add_container(id, desc_of(t), player, none, frame_, bt_rng_);
        hg_upgrade_objs_.push_back(HgUpgradeObject{id, h});
        prod_used_ = true;
    };
    for (const auto& [player, t] : ga_upgrades_) {
        if (t >= types.size()) continue;
        const auto ti = static_cast<objects::TypeIndex>(t);
        if (!hg_trim(types.get(ti, objects::tags::Previous_Upgrade_Level_Type)).empty()) continue;
        if (owns_level(player, t)) continue;
        spawn(player, t);
    }
    for (const auto& [player, t] : corruption_upgrades_)
        if (t < types.size()) spawn(player, t);
    ga_upgrades_.clear();
    corruption_upgrades_.clear();
}

// #478: the skirmish_upgrade sidebar's inputs (see the header). Presentation only: nothing here is written.
void TacticalBattle::sidebar_feed(int32_t player, SidebarFeed& out) const {
    out = {};
    if (!l1_mode_ || !catalog_ || !galaxy_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::ObjectStore& st = l1_mode_->primary();
    const auto mine = [&](int32_t owner) { return owner >= 0 && bt_relation(owner, player) == 0; };
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.alive(h) || !mine(st.owner(h)) || !st.has_behavior(h, objects::beh::DummyUpgrade)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t < types.size() && types.get_bool(t, objects::tags::Show_In_Sidebar_When_Complete)) out.completed.push_back(t);
    }
    if (production_) {
        const auto& ps = galaxy_->players();
        for (size_t p = 0; p < ps.size(); ++p) {
            if (!mine(static_cast<int32_t>(p))) continue;
            bool seen[2] = {false, false};
            for (const tactical::hangar::BuildOrder& o : production_->queue(static_cast<int32_t>(p))) {
                if (o.queue > 1 || seen[o.queue]) continue;
                seen[o.queue] = true;  // the queue's head only (0x497580(q, 0))
                if (o.type < 0 || static_cast<size_t>(o.type) >= types.size()) continue;
                const auto t = static_cast<objects::TypeIndex>(o.type);
                if (types.has_behavior(t, objects::BehaviorSet::Generic, objects::beh::DummyUpgrade) &&
                    types.get_bool(t, objects::tags::Show_In_Sidebar_While_Building))
                    out.building.emplace_back(t, o.built_fraction());
            }
        }
    }
    if (!space_) {
        const tactical::combat::WeatherSystem& w = l1_weather_;
        const tactical::combat::WeatherData* d = w.data();
        // 0x468860: the current type's record above intensity 0.5, else the first (clear) record. [port] Only while the
        // weather runs.
        if (w.active() && d)
            out.weather_icon = d->modifiers[w.intensity() > 0.5f ? static_cast<size_t>(w.type()) : size_t{0}].icon;
    } else if (!cfg_.skirmish) {
        out.interdicted = retreat_refusal(player) == 3;
    }
}

}  // namespace alamo::sim
