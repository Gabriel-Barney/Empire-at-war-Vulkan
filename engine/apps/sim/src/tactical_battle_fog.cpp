// Fog of war hookup of TacticalBattle (owner: fog agent; legacy docs/re/FOG_OF_WAR.md, engine/tactical/fog).
// Kept in its own file so the other battle hooks (A1, L1/S4) stay separate. Fog never draws RNG and is not hashed
// into the frame CRC.
#include "tactical_battle_common.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"

#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"

#ifdef ALAMO_LUA_HAVE_FOG
#include "alamo/lua/fog_bridge.hpp"  // bind_script_fog
#endif

namespace alamo::sim {

namespace fw = alamo::tactical::fog;

tactical::Aabb TacticalBattle::map_extents(const TacticalMode& mode, ExtentsUse use) const {
    if (use == ExtentsUse::Perception && !kPerceptionTracedExtents) return mode.bounds();  // the pre-#54 stand-in
    // Land (0x3b8020): the terrain box (land_terrain_box, cached at setup, #156). Space (0x4d7780): the playable box.
    // [port] A land map without terrain (synthetic test maps) keeps the playable box instead of retail's zero box (no grids).
    if (space_ || !map_state_.land_box) return mode.bounds();
    return *map_state_.land_box;
}

std::optional<tactical::Aabb> TacticalBattle::land_terrain_box(const terrain::Terrain& t) {
    // 0x3b8020: x / y = [0, W x 20] x [0, H x 20] with W, H the vertex grid size; z = [zmin, zmax] over every vertex
    // height, both started at 0.
    if (!t.present || t.width == 0 || t.height == 0) return std::nullopt;
    float zmin = 0.0f, zmax = 0.0f;
    for (const int16_t h : t.heights) {
        const float z = static_cast<float>(h) * terrain::kHeightScale;
        zmin = std::min(zmin, z);
        zmax = std::max(zmax, z);
    }
    return tactical::Aabb{{0.0f, 0.0f, zmin},
                          {static_cast<float>(t.width) * terrain::kVertexSpacing, static_cast<float>(t.height) * terrain::kVertexSpacing, zmax}};
}

void TacticalBattle::fog_begin(TacticalMode& mode, uint32_t players) {
    fog_state_.enabled = false;
    fog_state_.mode = &mode;
    if (!cfg_.fog) return;
    fog_state_.reveal_beh = objects::behavior_type_id("REVEAL");
    fog_state_.hide_beh = objects::behavior_type_id("HIDE_WHEN_FOGGED");
    fog_state_.team_beh = objects::beh::Team;
    fw::FogSetup s;
    s.mode = space_ ? fw::FogMode::Space : fw::FogMode::Land;
    // The mode's map extents (vf +0x1f8, FOG_OF_WAR §1.2 [H]): space the playable box, land the whole terrain box
    // [0, 20 W] x [0, 20 H]. The BattleAi threat grid reads the same box (AI_TACTICAL_PERCEPTION §4.1): both take
    // map_extents(mode, Perception). #54 switched them together; the foc-land AI sweep is recorded on the issue.
    const tactical::Aabb b = map_extents(mode, ExtentsUse::Perception);
    s.box = {b.min.x, b.min.y, b.max.x, b.max.y};
    s.constants = catalog_->fog_constants();
    s.fow_active = fog_state_.global_active;
    s.render_option = fog_state_.global_render;
    const int32_t neutral = galaxy_->neutral_player();  // first player of an Is_Neutral faction: no grid
    for (uint32_t p = 0; p < players; ++p) {
        fw::FogPlayer fp;
        fp.id = static_cast<int32_t>(p);
        fp.grid = fp.id != neutral;
        fp.human = p < galaxy_->players().size() && galaxy_->players()[p].human;
        s.players.push_back(fp);
    }
    fog_state_.start(s);
    // #1069 (FOW_Object_Hidden 0x35f470 and RevealObject 0x35d1b0 -> 0x39a230 -> 0x2823e0 [H]): the fog's "allied" is
    // relation 0 (player +0x370[other] == 0). A relation-2 (Is_Neutral) player is nobody's ally, so its REVEAL objects hide
    // in the fog and reveal nothing for the others.
    for (uint32_t a = 0; a < players; ++a)
        for (uint32_t o = 0; o < players; ++o)
            if (a != o)
                fog_state_.system.set_relation(static_cast<int32_t>(a), static_cast<int32_t>(o),
                                  bt_relation(static_cast<int32_t>(a), static_cast<int32_t>(o)) == 0 ? 0 : 1);
    fog_state_.enabled = true;
    // the setup reveal's "powered" = the target player's base power (TACTICAL_GAPS §7.3, Base_Power_Ability).
    fog_state_.system.set_base_power([this](int32_t player) { return combat_ && combat_->has_base_power(player); });
    // fog follow-up (S9): Force Sight channelling = Reveal_All for the owner, undone at its end (FOG_OF_WAR §3.3).
    fog_state_.pings.clear();
    abilities_->set_fog_reveal_all([this](int32_t player, bool on) {
        if (!fog_state_.enabled) return;
        if (on) fog_state_.system.reveal_all(player);
        else fog_state_.system.undo_reveal_all(player);
    });
}

void TacticalBattle::fog_after_deploy(TacticalMode& mode) {
    if (!fog_state_.enabled) return;
    const objects::ObjectStore& store = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::BehaviorTypeId obstacle = objects::behavior_type_id("SPACE_OBSTACLE");
    // Dense mask (0x35e870): every object (GOM order) whose type is a nebula / asteroid field / ion storm with a
    // SPACE_OBSTACLE behaviour: circle at position + Space_Obstacle_Offset, radius Space_Obstacle_Radius.
    std::vector<fw::FogOfWar::DenseCircle> dense;
    // Battle scale (0x35cd90): 1 + sum of Reveal_Range_Modifier over one side's objects whose type has
    // Modifies_Reveal_Range (GOM order), clamped [0.25, 1]. TACTICAL_GAPS §5.3: land sums the attacker's objects and
    // scales the defender's reveals, space sums the defender's and scales the attacker's.
    const fw::BattleScaleSides sides = fw::battle_scale_sides(fog_state_.system.mode(),req_.info.attacker, req_.info.defender);
    std::vector<float> mods;
    for (const objects::ObjectHandle h : store.all_objects()) {
        if (!store.active(h)) continue;  // death clones skipped
        const objects::TypeIndex t = store.type(h);
        if (t >= types.size()) continue;
        if (obstacle != objects::kNoBehavior && store.has_behavior(h, obstacle) &&
            (types.get(t, objects::tags::Is_Asteroid_Field) || types.get(t, objects::tags::Is_Impassable_Asteroid) || types.get(t, objects::tags::Is_Ion_Storm) ||
             types.get(t, objects::tags::Is_Nebula))) {
            const Vec3 p = store.position(h);
            const std::array<float, 4> off = types.get(t, objects::tags::Space_Obstacle_Offset);
            dense.push_back({p.x + off[0], p.y + off[1], types.get(t, objects::tags::Space_Obstacle_Radius)});
        }
        if (store.owner(h) == sides.summed && types.get(t, objects::tags::Modifies_Reveal_Range))
            mods.push_back(types.get(t, objects::tags::Reveal_Range_Modifier));
    }
    fog_state_.system.set_dense_obstacles(dense);
    fog_state_.system.set_battle_scale(sides.scaled, fw::battle_reveal_scale(mods));
    // OI fog: land setup phase (SetupPhaseEnabled, False in FoC / TR) starts with the battle.
    if (!space_ && fog_state_.system.constants().setup_phase_enabled) fog_begin_setup_phase();
}

fw::FogObject TacticalBattle::fog_object_of(const objects::ObjectStore& store, objects::ObjectHandle h) const {
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = store.type(h);
    fw::FogObject o;
    o.owner = store.owner(h);
    const Vec3 p = store.position(h);
    o.x = p.x;
    o.y = p.y;
    o.z = p.z;
    if (t < types.size()) {
        // Land: Land_FOW_Reveal_Range x weather factor (Int-final: the L1 weather system's Sight_Range_Modifier for the
        // type's Weather_Category, 1.0 while I <= 0.5 / no weather; 1.0 too when the owner is not
        // weather-affected, FOG_OF_WAR §3.1.1 / TACTICAL_GAPS §7.4); space: Space_FOW_Reveal_Range.
        const bool weather = !abilities_ || abilities_->weather_affected(o.owner);
        o.sight_range = space_ ? types.columns().space_fow_reveal_range[t]
                        : weather ? types.columns().land_fow_reveal_range[t] * weather_.current().sight_modifier(types.get(t, objects::tags::Weather_Category))
                                  : types.columns().land_fow_reveal_range[t];
        o.dense_multiplier = std::clamp(types.get(t, objects::tags::Dense_FOW_Reveal_Range_Multiplier), 0.0f, 1.0f);
    }
    const objects::ObjectId id = store.id(h);
    if (combat_ && combat_->has_unit(id)) o.object_modifier = combat_->modifier(id, tactical::combat::ModList::RevealRange);
    // FOWF t02 (FOG_OF_WAR §3.1 [H]): the footprint box is the type model's local collision bound (ModelClass vf +0x58 =
    // alHModel +0x120: centre offset and half extents, not scaled or rotated); no model -> radius 10 at the position.
    // [port] Without model data for the type (no model files, synthetic data): the mode's per-type half extent around the
    // position, as before.
    if (fog_state_.mode) {
        const TacticalMode::ModelRef& m = fog_state_.mode->model_ref(t, true);
        if (m.known) {
            o.has_model = m.model != nullptr;
            if (m.model) {
                o.box_cx = m.model->bound_c.x;
                o.box_cy = m.model->bound_c.y;
                o.box_hx = m.model->bound_h.x;
                o.box_hy = m.model->bound_h.y;
            }
        } else {
            const tactical::Aabb bb = fog_state_.mode->extent_box(h);
            o.has_model = true;
            o.box_cx = 0.5f * (bb.min.x + bb.max.x) - p.x;
            o.box_cy = 0.5f * (bb.min.y + bb.max.y) - p.y;
            o.box_hx = 0.5f * (bb.max.x - bb.min.x);
            o.box_hy = 0.5f * (bb.max.y - bb.min.y);
        }
    }
    return o;
}

// FOWF t02 (FOG_OF_WAR §5.2 [H]): the 8 points of the oriented 2-D footprint rectangle 0x38de80 of Multisample_FOW_Check.
// Half extents 0x396850 (TACTICAL_COMBAT §5.4.6 port spec item 3). 0x371be0: Scale_Factor x
// Custom_Hard_X/YExtent when both > 0; else a type without a model name for the mode -> (0, 0), even with one custom
// set; else each non-positive one from the type model's |collision bound half extent| x Scale_Factor. A Deploys walker
// in Walk state 0x18 / 0x19 takes the 0x371d20 pair (deployed_half_extents; no FoC effect). Centre = position + the
// rotated Scale_Factor x Custom_Hard_X/YExtent_Offset. [port] The axes come from the normalised facing vector (the
// original takes cos / sin of the yaw in degrees); for a named model without model data (not loaded, or a run without
// model files) the mode's per-type half extent stands in for the model part. s78n t09 (§5.4.6 item 4.1): a
// movement-backed land squad container's half extents are its joint box 0x404450 (no member: 0, 0); other TEAM objects
// use their type's extents.
void TacticalBattle::fog_footprint_samples(const objects::ObjectStore& store, objects::ObjectHandle h, float* xy) const {
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = store.type(h);
    const float scale = types.scale_factor(t);
    const float ex = types.get(t, objects::tags::Custom_Hard_XExtent), ey = types.get(t, objects::tags::Custom_Hard_YExtent);
    float hx = scale * ex, hy = scale * ey;
    std::vector<tactical::abilities::SquadSlot> squad;
    float jiggle = 0.0f;
    Vec3 squad_facing{};
    if (squad_joint_slots(store, store.id(h), squad, jiggle, squad_facing)) {
        hx = hy = 0.0f;
        if (!squad.empty()) tactical::abilities::squad_joint_half_extents(squad, jiggle, hx, hy);
    } else {
        if (!(ex > 0.0f) || !(ey > 0.0f)) {
            if (catalog_->files() && ascii_trim(types.get(t, space_ ? objects::tags::Space_Model_Name : objects::tags::Land_Model_Name)).empty()) {
                hx = hy = 0.0f;  // no model for the mode (0x3729f0 null)
            } else {
                float mx = 0.0f, my = 0.0f;
                const TacticalMode::ModelRef& m = fog_state_.mode->model_ref(t, false);
                if (m.known) {
                    if (m.model) {
                        mx = std::fabs(m.model->bound_h.x);
                        my = std::fabs(m.model->bound_h.y);
                    }
                } else {
                    const tactical::Aabb bb = fog_state_.mode->extent_box(h);
                    mx = 0.5f * (bb.max.x - bb.min.x) / scale;
                    my = 0.5f * (bb.max.y - bb.min.y) / scale;
                }
                if (!(ex > 0.0f)) hx = scale * mx;
                if (!(ey > 0.0f)) hy = scale * my;
            }
        }
        deployed_half_extents(t, store.id(h), hx, hy);  // 0x371d20 while deploying / deployed
    }
    const Vec3 f = store.facing(h);
    float ax = 1.0f, ay = 0.0f;
    if (const float len2 = f.x * f.x + f.y * f.y; len2 > 0.0f) {
        const float inv = 1.0f / std::sqrt(len2);
        ax = f.x * inv;
        ay = f.y * inv;
    }
    const float bx = -ay, by = ax;  // b = (-sin, cos)
    const float ox = scale * types.get(t, objects::tags::Custom_Hard_XExtent_Offset);
    const float oy = scale * types.get(t, objects::tags::Custom_Hard_YExtent_Offset);
    const Vec3 p = store.position(h);
    const float cx = p.x + ox * ax + oy * bx, cy = p.y + ox * ay + oy * by;
    // c +- hx a +- hy b (corners), then c + hx a, c - hy b, c - hx a, c + hy b.
    static constexpr float k[8][2] = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}, {1, 0}, {0, -1}, {-1, 0}, {0, 1}};
    for (size_t i = 0; i < 8; ++i) {
        xy[2 * i] = cx + k[i][0] * hx * ax + k[i][1] * hy * bx;
        xy[2 * i + 1] = cy + k[i][0] * hx * ay + k[i][1] * hy * by;
    }
}

void TacticalBattle::fog_decay() {
    // Common tick step 3, the overrun reveal (FOG_OF_WAR §3.3), runs only in the networked game types: not ported (CU7).
    fog_state_.decay(frame_);
}

// REVEAL services (object-service step): live units in ascending id; dead / retreated ones leave (vf15), garrisoned
// ones undo (vf6 step 2). Order does not matter (FogOfWar is order-independent).
// SP5 (read old, write new, commit in index order): each unit's inputs - leave / service / nothing, setup-only, garrisoned
// and its FogObject - are built in parallel into its own slot (const reads of the store, types, combat, garrison and
// weather; the only cache touched is the unit's own combat modifier cache). FogOfWar::service_sources then applies them as
// one batch in unit order (the re-reveals' cell lists in parallel, every grid change serially in unit order). The
// model-cache entries fog_object_of fills lazily (TacticalMode::model_ref) are filled first, serially.
void TacticalBattle::fog_service_sources(const objects::ObjectStore& store) {
    using Op = fw::FogOfWar::SourceOp;
    const auto n = static_cast<uint32_t>(units_.size());
    std::vector<Op> ops(n);
    std::vector<uint8_t> use(n, 0);
    const bool reveal = fog_state_.reveal_beh != objects::kNoBehavior;
    std::vector<objects::ObjectId> suspended;  // #1171: arriving ships whose REVEAL is suspended (sorted)
    for (const ArrivalRec& r : deployment_.arrivals)
        if (r.reveal_suspended) suspended.push_back(r.id);
    std::sort(suspended.begin(), suspended.end());
    if (fog_state_.mode && reveal)  // exactly the units fog_object_of runs for (live, REVEAL): the same entries it would fill
        for (const Unit& u : units_)
            if (u.alive && !u.retreated && store.alive(u.h) && store.has_behavior(u.h, fog_state_.reveal_beh))
                (void)fog_state_.mode->model_ref(store.type(u.h), true);
    const auto fill = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            Op& x = ops[i];
            x.id = u.id;
            if (!(u.alive && !u.retreated && store.alive(u.h))) {
                x.remove = true;
                use[i] = fog_state_.system.has_source(u.id) ? 1 : 0;
                continue;
            }
            if (!reveal || !store.has_behavior(u.h, fog_state_.reveal_beh)) continue;
            // #1171: a hyperspace arrival suspends the REVEAL behaviour (frames 1 to 119): not serviced, the source as it was.
            if (std::binary_search(suspended.begin(), suspended.end(), u.id)) continue;
            const objects::TypeIndex t = store.type(u.h);
            use[i] = 1;
            x.setup_only = t < catalog_->types().size() && catalog_->types().get(t, objects::tags::Reveal_During_Setup_Phase_Only);
            x.contained = garrison_.garrisoned(u.id);  // OI fog: obj +0x3a7 (garrisoned / contained)
            x.obj = fog_object_of(store, u.h);
        }
    };
    const ParallelFor serial = serial_for;
    const ParallelFor& pf = services_.tick.pf && n >= services_.parallel_min ? *services_.tick.pf : serial;
    pf(n, kSvcParallelGrain, fill);
    std::vector<Op> batch;
    batch.reserve(n);
    for (uint32_t i = 0; i < n; ++i)
        if (use[i]) batch.push_back(std::move(ops[i]));
    fog_state_.system.service_sources(batch, pf);
}

void TacticalBattle::fog_service(TacticalMode& mode) {
    if (!fog_state_.enabled) return;
    const objects::ObjectStore& store = mode.primary();
    fog_state_.system.set_frame(frame_);
    // Int-final: weather FowDirty (intensity crossed 0.5 / phase type changed, L1_S4_REMAINING §3.2 step 2): every REVEAL
    // source re-reveals with its new sight radius on this service.
    if (fog_state_.weather_dirty) {
        fog_state_.weather_dirty = false;
        fog_state_.system.mark_sources_dirty();
    }
    // OI fog: REVEAL vf26 from the post-shot hook (TACTICAL_GAPS §5.1): every shot this tick flashes the shooter's
    // footprint on the target owner's grid (owner at fire time). The shooter needs a REVEAL behaviour (vf26 is its).
    for (const tactical::combat::ShotEvent& e : combat_->shot_events()) {
        const objects::ObjectHandle sh = store.find(e.shooter);
        if (!store.exists(sh) || fog_state_.reveal_beh == objects::kNoBehavior || !store.has_behavior(sh, fog_state_.reveal_beh)) continue;
        fog_state_.system.source_fired(fog_object_of(store, sh), e.target_owner);
    }
    fog_service_sources(store);
    // REVEAL (0x18) is a behaviour of the object, serviced every frame whether or not it is a battle unit
    // (FOG_OF_WAR §3.2): map markers and capture points such as Reinforcement_Point (REVEAL, Land_FOW_Reveal_Range 275)
    // reveal for their owner's allies too. A live non-unit REVEAL object without a source joins the list below.
    // the scan is const reads into per-object marks (in parallel on large scenes), the new pings appended in store
    // order afterwards.
    if (fog_state_.reveal_beh != objects::kNoBehavior) {
        const std::span<const objects::ObjectHandle> all = store.all_objects();
        const auto n = static_cast<uint32_t>(all.size());
        std::vector<uint8_t> join(n, 0);
        const auto scan = [&](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i) {
                const objects::ObjectHandle h = all[i];
                if (!store.alive(h) || !store.has_behavior(h, fog_state_.reveal_beh)) continue;
                const objects::ObjectId id = store.id(h);
                join[i] = !fog_state_.system.has_source(id) && !unit_by_id(id) &&
                          std::find(fog_state_.pings.begin(), fog_state_.pings.end(), id) == fog_state_.pings.end();
            }
        };
        if (services_.tick.pf && n >= services_.parallel_min) (*services_.tick.pf)(n, kSvcParallelGrain, scan);
        else scan(0, n);
        for (uint32_t i = 0; i < n; ++i)
            if (join[i]) fog_state_.pings.push_back(store.id(all[i]));
    }
    // fog follow-up: FOW_REVEAL_PING objects (S9 SpawnObject, e.g. Proj_Special_Land_FOW_Reveal_Ping_Blast) and the
    // other non-unit REVEAL objects reveal through their own REVEAL behaviour while they live (FOG_OF_WAR §3.3 [M]);
    // removed sources are undone, so the cells regrow ~6.4-6.9 s later.
    size_t w = 0;
    for (const objects::ObjectId id : fog_state_.pings) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) {
            if (fog_state_.system.has_source(id)) fog_state_.system.source_remove(id);
            continue;
        }
        if (fog_state_.reveal_beh != objects::kNoBehavior && store.has_behavior(h, fog_state_.reveal_beh))
            fog_state_.system.source_service(id, fog_object_of(store, h));
        fog_state_.pings[w++] = id;
    }
    fog_state_.pings.resize(w);
}

void TacticalBattle::fog_ping(objects::ObjectId id) {
    if (fog_state_.enabled) fog_state_.pings.push_back(id);
}

void TacticalBattle::fog_owner_changed(TacticalMode& mode, objects::ObjectHandle h, int32_t old_owner) {
    if (!fog_state_.enabled) return;
    const objects::ObjectStore& store = mode.primary();
    const objects::ObjectId id = store.id(h);
    if (fog_state_.system.has_source(id)) fog_state_.system.source_change_owner(id, old_owner, fog_object_of(store, h));
}

void TacticalBattle::set_fog_refog(std::function<void(int32_t, uint32_t, float, float)> fn) {
    if (!fn) {
        fog_state_.system.set_refog({});
        return;
    }
    fog_state_.system.set_refog([this, f = std::move(fn)](int32_t player, uint32_t cell) {
        const fw::FogGrid* g = fog_state_.system.grid(player);
        float x = 0.0f, y = 0.0f;
        if (g) g->cell_centre(cell, x, y);
        f(player, cell, x, y);
    });
}

bool TacticalBattle::fog_point_fogged(int32_t player, float x, float y, bool force) const {
    return fog_state_.enabled && fog_state_.system.point_fogged(player, x, y, force);
}

// the story VMs' fog handle and Reward_Enable_FOW (TacticalBattle::fog() is read-only).
#ifdef ALAMO_LUA_HAVE_FOG
void TacticalBattle::bind_script_fog(lua::FogScriptHooks& out) { out.fog = fog_rw(); }
#else
void TacticalBattle::bind_script_fog(lua::FogScriptHooks&) {}
#endif

bool TacticalBattle::fog_reward_enable(bool has_param, int32_t value) {
    fw::FogOfWar* f = fog_rw();
    if (!f) return false;
    f->reward_enable_fow(has_param, value);
    return true;
}

bool TacticalBattle::fog_object_hidden(int32_t player, objects::ObjectId id, bool force) const {
    if (!fog_state_.enabled || !fog_state_.mode) return false;
    const objects::ObjectStore& store = fog_state_.mode->primary();
    const objects::ObjectHandle h = store.find(id);
    if (!store.alive(h)) return false;
    fw::FogHideQuery q;
    q.owner = store.owner(h);
    q.team_or_hide_when_fogged = store.has_behavior(h, fog_state_.team_beh) ||
                                 (fog_state_.hide_beh != objects::kNoBehavior && store.has_behavior(h, fog_state_.hide_beh));
    q.has_reveal = fog_state_.reveal_beh != objects::kNoBehavior && store.has_behavior(h, fog_state_.reveal_beh);
    const Vec3 p = store.position(h);
    q.x = p.x;
    q.y = p.y;
    q.z = p.z;
    const objects::TypeIndex t = store.type(h);
    q.multisample = t < catalog_->types().size() && catalog_->types().get(t, objects::tags::Multisample_FOW_Check);
    if (q.multisample) fog_footprint_samples(store, h, q.corners.data());  // the footprint rectangle (z = 0)
    return fog_state_.system.object_hidden(player, q, force);
}

bool pad_hidden_from_local(bool occupied, bool hides_when_built_on, bool visible_to_enemies_when_empty, bool enemy) {
    if (occupied) return hides_when_built_on;
    return !visible_to_enemies_when_empty && enemy;
}

bool TacticalBattle::pad_hidden(int32_t player, objects::ObjectId id) const {
    const PadState* it = pad_state(id);
    if (!it || !fog_state_.mode || !combat_) return false;
    const objects::ObjectStore& store = fog_state_.mode->primary();
    const objects::ObjectHandle h = store.find(id);
    if (!store.alive(h)) return false;
    const objects::TypeIndex t = store.type(h);
    if (t >= catalog_->types().size()) return false;
    const objects::GameObjectTypes& types = catalog_->types();
    const bool occupied = it->built != objects::kNoObjectId || it->uc != objects::kNoObjectId;
    return pad_hidden_from_local(occupied,
                                 types.get(t, objects::tags::Hides_When_Built_On),            // ledger: consumes GameObjectType.Hides_When_Built_On
                                 types.get(t, objects::tags::Visible_To_Enemies_When_Empty),  // ledger: consumes GameObjectType.Visible_To_Enemies_When_Empty
                                 combat_->is_enemy(player, store.owner(h)));
}

bool TacticalBattle::fog_type_hidden(int32_t player, objects::TypeIndex type, int32_t owner, const Vec3& position, bool force) const {
    if (!fog_state_.enabled || !fog_state_.mode) return false;
    const objects::GameObjectTypes& types = fog_state_.mode->primary().object_types();
    if (type >= types.size()) return false;
    const objects::BehaviorSet set = space_ ? objects::BehaviorSet::Space : objects::BehaviorSet::Land;
    const auto has = [&](objects::BehaviorTypeId id) { return id != objects::kNoBehavior && types.has_behavior(type, set, id); };
    fw::FogHideQuery q;
    q.owner = owner;
    q.team_or_hide_when_fogged = has(fog_state_.team_beh) || has(fog_state_.hide_beh);
    q.has_reveal = has(fog_state_.reveal_beh);
    q.x = position.x;
    q.y = position.y;
    q.z = position.z;
    return fog_state_.system.object_hidden(player, q, force);
}

bool TacticalBattle::fog_object(objects::ObjectId id, fw::FogObject& out) const {
    if (!fog_state_.mode) return false;
    const objects::ObjectStore& store = fog_state_.mode->primary();
    const objects::ObjectHandle h = store.find(id);
    if (!store.alive(h)) return false;
    out = fog_object_of(store, h);
    return true;
}

// ---- OI fog: host-level FOW-active flag ------------------------------------------------------------------------

void TacticalBattle::set_fog_active(bool fow_active, bool render_option) {
    fog_state_.set_active(fow_active, render_option);
}

bool TacticalBattle::fog_active() const { return fog_state_.active(); }
bool TacticalBattle::fog_render_option() const { return fog_state_.render_option(); }

// ---- OI fog: land setup phase ----------------------------------------------------------------------------------

// Setup reveal inputs (0x3c01e0), GOM order: every live object of the battle's store.
std::vector<fw::FogSetupObject> TacticalBattle::fog_setup_objects() const {
    std::vector<fw::FogSetupObject> out;
    if (!fog_state_.mode) return out;
    const objects::ObjectStore& store = fog_state_.mode->primary();
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::BehaviorTypeId powered = objects::behavior_type_id("POWERED");
    for (const objects::ObjectHandle h : store.all_objects()) {
        if (!store.active(h)) continue;  // death clones skipped
        const objects::TypeIndex t = store.type(h);
        if (t >= types.size()) continue;
        fw::FogSetupObject so;
        so.obj = fog_object_of(store, h);
        so.reveal_during_setup = types.get(t, objects::tags::Reveal_During_Setup_Phase) || types.get(t, objects::tags::Reveal_During_Setup_Phase_Only);
        so.reveal_for_attacker = types.get(t, objects::tags::Reveal_For_Attacker);
        so.reveal_for_defender = types.get(t, objects::tags::Reveal_For_Defender);
        so.has_locomotor = store.has_behavior(h, objects::beh::Locomotor);
        so.has_reveal = fog_state_.reveal_beh != objects::kNoBehavior && store.has_behavior(h, fog_state_.reveal_beh);
        so.reinforcement_prevention_radius = types.get(t, objects::tags::Reinforcement_Prevention_Radius);
        // obj +0x341 (POWERED slot); the base power itself is the target player's (set_base_power in fog_begin).
        so.has_powered = powered != objects::kNoBehavior && store.has_behavior(h, powered);
        out.push_back(so);
    }
    return out;
}

void TacticalBattle::fog_begin_setup_phase() {
    if (!fog_state_.enabled || space_ || fog_state_.system.setup_phase() || !fog_state_.mode) return;
    // Behaviour Initialise services REVEAL at once; setup start then disables it (TACTICAL_GAPS §5.4).
    fog_state_.system.set_frame(frame_);
    fog_service_sources(fog_state_.mode->primary());
    const std::vector<fw::FogSetupObject> objs = fog_setup_objects();
    fog_state_.system.begin_setup(objs, req_.info.attacker, req_.info.defender);
}

void TacticalBattle::fog_end_setup_phase() {
    if (!fog_state_.enabled || !fog_state_.system.setup_phase()) return;
    fog_state_.system.set_frame(frame_);
    const std::vector<fw::FogSetupObject> objs = fog_setup_objects();
    fog_state_.system.end_setup(objs, req_.info.attacker, req_.info.defender);
}

bool TacticalBattle::fog_setup_phase() const { return fog_state_.enabled && fog_state_.system.setup_phase(); }

// the setup manager's end test, common-tick step 11 (after the GOM service): every human ready, or the countdown
// expired.
void TacticalBattle::fog_setup_tick() {
    if (fog_state_.enabled && fog_state_.system.setup_end_due(frame_)) fog_end_setup_phase();
}

// FOWF t05 (FOG_OF_WAR §3.4 "Manager details"): command 32 SetupPhaseTriggerEnd (0x5aef60) and command 31 SetupPhaseMove
// (0x5aec70).
commands::RejectReason TacticalBattle::fog_setup_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev) {
    using R = commands::RejectReason;
    if (!fog_state_.enabled) return R::NotAllowed;
    if (ev.type() == commands::EventType::SetupPhaseTriggerEnd) {  // ready byte, then the ready handler (no phase test)
        fog_state_.system.set_frame(frame_);
        fog_state_.system.setup_player_ready(static_cast<int32_t>(player));
        return R::None;
    }
    // Command 31: the object to the point, facing the angle (degrees). [port] Only while the setup phase runs and only the
    // issuer's own live objects (the original's execute tests neither; its UI only drags own units during setup); z from
    // the ground when the map has terrain (terrain snap 0x42bb40, tilt not modelled); the setup group's pick-up / drop
    // presentation (0x3bfb10 / 0x3c0020) is not modelled.
    if (!fog_state_.system.setup_phase()) return R::NotAllowed;
    const uint32_t w = ev.u("object");
    if (w == commands::kNoObject || w > 0x7FFFFFFFu) return R::InvalidUnit;
    const objects::ObjectStore& st = mode.primary();
    const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(w));
    if (!st.active(h) || st.owner(h) != static_cast<int32_t>(player)) return R::InvalidUnit;
    const float x = ev.f("x"), y = ev.f("y"), angle = ev.f("angle");
    float z = ev.f("z");
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(angle)) return R::InvalidPosition;
    if (const float g = ground_height(x, y); g > -1.0e38f) z = g;
    float sn = 0.0f, cs = 1.0f;
    dmath::sincos(angle * (dmath::kPiF / 180.0f), sn, cs);
    return teleport(mode, st.id(h), {x, y, z}, {cs, sn, 0.0f}) ? R::None : R::InvalidUnit;
}

// ---- OI fog: player reveal-range list --------------------------------------------------------------------------

void TacticalBattle::fog_add_reveal_multiplier(int32_t player, int32_t category, uint64_t source, float multiplier) {
    if (fog_state_.enabled) fog_state_.system.add_player_reveal_multiplier(player, category, source, multiplier);
}

void TacticalBattle::fog_remove_reveal_modifier(int32_t player, uint64_t source) {
    if (fog_state_.enabled) fog_state_.system.remove_player_reveal_modifier(player, source);
}

// ---- OI fog: space reinforcement sampler -----------------------------------------------------------------------

// GOM list +0x2f0 (FOG_OF_WAR §9 item 10 [H]): the objects registered in the store whose type has a
// Reinforcement_Enabling / Prevention / Base_Shield radius > 0, until their flush (dead objects not yet flushed and death
// clones included); the prevention test keeps those with a prevention radius > 0. GOM order.
std::vector<fw::PreventionCircle> TacticalBattle::fog_prevention_circles() const {
    std::vector<fw::PreventionCircle> out;
    if (!fog_state_.mode) return out;
    const objects::ObjectStore& store = fog_state_.mode->primary();
    const objects::GameObjectTypes& types = catalog_->types();
    for (const objects::ObjectHandle h : store.all_objects()) {
        if (!store.exists(h)) continue;
        const objects::TypeIndex t = store.type(h);
        if (t >= types.size()) continue;
        const float r = types.get(t, objects::tags::Reinforcement_Prevention_Radius);
        if (!(r > 0.0f)) continue;
        const Vec3 p = store.position(h);
        out.push_back({store.owner(h), p.x, p.y, r});
    }
    return out;
}

bool TacticalBattle::fog_reinforce_overlay(int32_t player, std::vector<uint8_t>& out) const {
    if (!fog_state_.enabled) {
        out.clear();
        return false;
    }
    const std::vector<fw::PreventionCircle> c = fog_prevention_circles();
    return fog_state_.system.reinforce_overlay(player, c, out);
}

bool TacticalBattle::fog_reinforce_source(int32_t player, fw::ReinforceOverlaySource& out) const {
    out = {};
    out.player = player;
    if (!fog_state_.enabled || !fog_state_.system.started()) return false;
    const fw::FogGrid* g = fog_state_.system.grid(player);
    if (!g) return false;
    out.valid = true;
    out.width = g->width();
    out.height = g->height();
    out.box = g->box();
    out.cell_w = g->cell_w();
    out.cell_h = g->cell_h();
    if (!fog_state_.mode) return true;
    const objects::ObjectStore& store = fog_state_.mode->primary();
    const objects::GameObjectTypes& types = catalog_->types();
    for (const objects::ObjectHandle h : store.all_objects()) {
        if (!store.exists(h)) continue;
        const objects::TypeIndex t = store.type(h);
        if (t >= types.size()) continue;
        const float r = types.get(t, objects::tags::Reinforcement_Prevention_Radius);
        if (!(r > 0.0f)) continue;
        if (fog_state_.system.allied(player, store.owner(h))) continue;
        const Vec3 p = store.position(h);
        out.circles.push_back({p.x, p.y, r, r * r});
    }
    return true;
}

bool TacticalBattle::fog_reinforce_point_ok(int32_t player, float x, float y) const {
    if (!fog_state_.enabled) return true;
    const std::vector<fw::PreventionCircle> c = fog_prevention_circles();
    return fog_state_.system.reinforce_point_ok(player, x, y, c);
}


}  // namespace alamo::sim
