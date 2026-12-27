#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

TacticalBattle::~TacticalBattle() = default;

namespace bo3split {

Vec3 facing_of_yaw(float yaw_deg) {
    float s = 0.0f, c = 1.0f;
    dmath::sincos(yaw_deg * (dmath::kPiF / 180.0f), s, c);
    return {c, s, 0.0f};
}
}  // namespace bo3split

namespace bo3split {

float yaw_of(Vec3 f) { return dmath::atan2(f.y, f.x) * (180.0f / dmath::kPiF); }
}  // namespace bo3split

namespace bo3split {

// s78j t01 (TACTICAL_COMBAT §3.1.1 "Units leaving a land landing object"): 0x20acd0((0, 0, 0), O) - the level facing
// along the unload offset O (yaw atan2(O.y, O.x); yaw 0 when O's xy are zero).
Vec3 offset_facing(float ox, float oy) { return facing_of_yaw(ox == 0.0f && oy == 0.0f ? 0.0f : yaw_of(Vec3{ox, oy, 0.0f})); }
}  // namespace bo3split

namespace bo3split {
Vec3 sv(tactical::Vec3 v) { return Vec3{v.x, v.y, v.z}; }
}  // namespace bo3split

// ---- construction ---------------------------------------------------------------------------------------------

static_assert(TacticalBattle::kMaxSides == sizeof(BattleStats::skirmish_marked) / sizeof(bool), "skm2 t02: BattleStats' per-side arrays");

TacticalBattle::TacticalBattle(const BattleCatalog& catalog, const galactic::GalacticSim& galaxy,
                               const galactic::ConflictRules& rules, galactic::BattleRequest request, BattleConfig cfg,
                               const ParallelFor& pf)
    : catalog_(&catalog), galaxy_(&galaxy), rules_(&rules), req_(std::move(request)), cfg_(cfg) {
    hg_make_host();  // #822: hangar_rules() reads the battle through it
    // #365: GameConstants Unit_Presence_Relaxation_Time when the data sets it (else the BattleConfig [port] default).
    if (const std::optional<float> v = catalog.presence_relaxation_seconds()) cfg_.presence_relaxation_seconds = *v;
    space_ = req_.info.kind == galactic::ConflictKind::Space;
    for (const galactic::BattleForces& f : req_.forces) {
        const uint8_t side = owner_side(f.player);  // a skirmish slot k >= 2 is side k
        for (objects::ObjectHandle h : f.start) add_participant(h, f.player, side, false, false, false);
        for (objects::ObjectHandle h : f.reserve) add_participant(h, f.player, side, true, false, false);
    }
    const objects::ObjectStore& gs = galaxy.store();
    if (space_)  // #754: the units inside a flagship (a record each; no battle object while inside)
        for (const galactic::BattleForces& f : req_.forces)
            for (const galactic::BattleForces::FlagshipContent& c : f.flagship_contents)
                if (gs.alive(c.unit) && gs.alive(c.flagship))
                    contained_.push_back({gs.id(c.unit), gs.id(c.flagship), f.player, static_cast<uint32_t>(gs.type(c.unit))});
    if (gs.alive(req_.starbase)) {
        const int32_t o = gs.owner(req_.starbase);
        add_participant(req_.starbase, o, owner_side(o), false, true, false);
    }
    for (objects::ObjectHandle s : req_.structures)
        if (gs.alive(s)) add_participant(s, gs.owner(s), owner_side(gs.owner(s)), false, false, true);
    bt_force_split();  // battle host: land lead / raid split, space super-weapon start rule (TACTICAL_GAPS §4.2 / §4.6)
    // Types spawned in this battle, first-use order -> the battle tables (team containers after their members,
    // the dummy target type last).
    auto use = [this](uint32_t t) {
        if (std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) tables_state_.types_used.push_back(t);
    };
    // #755: the contained units' types too (their release deploys them as participants), after the participants'.
    std::vector<Participant> spawn_sources = parts_;
    for (const ContainedUnit& c : contained_) {
        Participant p;
        p.galactic = gs.find(c.galactic);
        p.type = c.type;
        p.released = true;
        spawn_sources.push_back(p);
    }
    for (const Participant& p : spawn_sources) {
        const std::vector<uint32_t> st = spawn_types(p);
        for (uint32_t t : st) use(t);
        if (!rules_->type(p.type).members.empty()) use(p.type);
        // §3.4: the company's TEAM object type and its TEAM behaviour type (the company type when Create_Team_Type is empty).
        uint32_t ot = 0xFFFFFFFFu, bt = 0xFFFFFFFFu, squad = 0;
        if (!rules_->type(p.type).members.empty() && !st.empty() && bt_team(p.type, st.front(), ot, bt, squad)) {
            use(ot);
            use(bt);
        }
        // §3.2 steps 2-3: Tactical_Additional_Structure_Type temporaries, Place_Other_Type_At_Every_Specific_Marker_Position.
        if (p.structure) {
            const objects::GameObjectTypes& types = catalog.types();
            for (const objects::TextTag* tag : {&objects::tags::Tactical_Additional_Structure_Type, &objects::tags::Place_Other_Type_At_Every_Specific_Marker_Position}) {
                const objects::TypeIndex x = types.resolve_name(types.get(p.type, *tag));
                if (x != objects::kNone && x < types.size()) use(static_cast<uint32_t>(x));
            }
        }
    }
    const objects::TypeIndex dummy = catalog.types().resolve_name("Dummy_Barrage_Target");
    if (dummy != objects::kNone) {
        tables_state_.dummy_type = static_cast<int32_t>(dummy);
        use(static_cast<uint32_t>(dummy));
    }
    l1_add_types(tables_state_.types_used);  // L1 systems: the mode's special-weapon types (projectiles in the tables)
    tables_state_.data = std::make_unique<BattleTables>();  // battle host: model bones
    tables_state_.build = catalog.begin_battle(*tables_state_.data, space_);
    tables_state_.build->pf = pf;
    tables_extend();
}

objects::ObjectId TacticalBattle::contained_host(size_t i) const {
    if (i >= contained_.size()) return objects::kNoObjectId;
    for (const Unit& u : units_)
        if (u.alive && !u.retreated && u.participant < parts_.size() && parts_[u.participant].galactic_id == contained_[i].flagship)
            return u.id;
    return objects::kNoObjectId;
}

void TacticalBattle::tables_extend() {
    // setup appends types several times; each step builds only the new ones (BattleCatalog::extend_battle) instead
    // of rebuilding every type from the start. Same tables and descriptor indices either way. The constructor
    // always makes the build and keeps it for the battle's life, so there is no full-rebuild fallback.
    catalog_->extend_battle(*tables_state_.build, tables_state_.types_used, tables_state_.descs);
}

void TacticalBattle::collect_preload_types(size_t first_used, size_t first_proj, std::vector<uint32_t>& out,
                                           std::vector<uint32_t>* survivor_members) const {
    if (!tables_state_.data) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const size_t nt = types.size();
    auto add_u32 = [&](uint32_t t) {
        if (t < nt) out.push_back(t);
    };
    auto add_i32 = [&](int32_t t) {
        if (t >= 0 && static_cast<size_t>(t) < nt) out.push_back(static_cast<uint32_t>(t));
    };
    auto add_name = [&](std::string_view n) {
        const std::string_view trimmed = ascii_trim(n);
        if (trimmed.empty()) return;
        const objects::TypeIndex idx = types.resolve_name(trimmed);
        if (idx != objects::kNone && idx < nt) out.push_back(static_cast<uint32_t>(idx));
    };
    auto add_death_lists = [&](objects::TypeIndex dt) {
        for (const objects::ListTag* tag : {&objects::tags::Death_Explosions, &objects::tags::Death_Explosions_End,
                                            &objects::tags::Spin_Away_On_Death_Explosion})
            for (const std::string_view n : types.get(dt, *tag)) add_name(n);
    };
    auto add_breakoff = [&](int32_t bt) {
        add_i32(bt);
        if (bt >= 0 && static_cast<size_t>(bt) < nt)
            add_name(types.get(static_cast<objects::TypeIndex>(bt), objects::tags::Debris_Attached_Particle));
    };

    const size_t nused = tables_state_.types_used.size();
    if (first_used < nused) out.reserve(out.size() + (nused - first_used) * 4u);
    for (size_t i = first_used; i < nused; ++i) {
        const uint32_t t = tables_state_.types_used[i];
        if (t < nt) {
            add_u32(t);
            add_death_lists(static_cast<objects::TypeIndex>(t));
        }
        if (i >= tables_state_.descs.size()) continue;
        const uint32_t d = tables_state_.descs[i];
        if (d < tables_state_.data->combat.units.size()) {
            const tc::UnitDesc& u = tables_state_.data->combat.units[d];
            for (const tc::DeathCloneEntry& dc : u.death_clones) {
                add_i32(dc.type);
                if (dc.type >= 0 && static_cast<size_t>(dc.type) < nt)
                    add_death_lists(static_cast<objects::TypeIndex>(dc.type));
            }
            for (const uint32_t hid : u.hardpoints) {
                if (hid >= tables_state_.data->combat.hardpoints.size()) continue;
                const tc::HardpointDesc& hp = tables_state_.data->combat.hardpoints[hid];
                add_breakoff(hp.death_breakoff_type);
                add_i32(hp.death_explosion_type);
            }
            if (survivor_members) {
                for (const auto& [st, w] : u.destruction_survivors) {
                    (void)w;
                    if (st < 0 || static_cast<size_t>(st) >= rules_->types.size()) continue;
                    const auto ust = static_cast<uint32_t>(st);
                    const auto& members = rules_->type(ust).members;
                    if (members.empty()) continue;
                    uint32_t first_member = 0xFFFFFFFFu;
                    for (const auto& [mt, cnt] : members) {
                        (void)cnt;
                        if (mt < nt) {
                            if (first_member == 0xFFFFFFFFu) first_member = mt;
                            survivor_members->push_back(mt);
                        }
                    }
                    if (first_member != 0xFFFFFFFFu) {
                        uint32_t ot = 0xFFFFFFFFu, bt = 0xFFFFFFFFu, squad = 0;
                        if (bt_team(ust, first_member, ot, bt, squad)) {
                            if (ot < nt) survivor_members->push_back(ot);
                            if (bt < nt) survivor_members->push_back(bt);
                        }
                    }
                }
            }
        }
        if (d < tables_state_.data->units.size()) {
            const BattleTables::UnitVisuals& uv = tables_state_.data->units[d];
            for (const int32_t x : uv.hit) add_i32(x);
            for (const int32_t x : uv.shield_hit) add_i32(x);
            for (const int32_t x : uv.death_explosions) add_i32(x);
        }
        if (d < tables_state_.data->abilities.objects.size()) {
            const ta::AbilityObjectDesc& ab = tables_state_.data->abilities.objects[d];
            for (const ta::UnitAbilityRecord& r : ab.unit_abilities) {
                if (r.type == ta::kLure) add_name(r.particle_effect);
                else if (r.type == ta::kFowRevealPing) add_name(r.spawned_object_type);
            }
        }
    }
    for (size_t pi = first_proj; pi < tables_state_.data->projectiles.size(); ++pi) {
        const BattleTables::ProjectileVisuals& pv = tables_state_.data->projectiles[pi];
        add_i32(pv.detonation);
        add_i32(pv.armor_reduced);
        add_i32(pv.absorbed);
        add_i32(pv.lifetime);
        add_i32(pv.ground);
    }
    for (size_t pi = first_proj; pi < tables_state_.data->combat.projectiles.size(); ++pi)
        add_name(tables_state_.data->combat.projectiles[pi].name);
}

// N1 stage 2 (tactical_battle_save.cpp): after a load, the combat hooks get the tick context of the saving run's last
// battle tick (command-phase hooks before the next battle tick use it).
void TacticalBattle::resume_tick_context() {
    if (frame_ > 0 && hooks_ && bt_.synced_rng()) hooks_->set_tick(bt_.synced_rng(), events_.oi_global_frame);
}

void TacticalBattle::add_participant(objects::ObjectHandle g, int32_t owner, uint8_t side, bool reserve, bool starbase,
                                     bool structure) {
    const objects::ObjectStore& gs = galaxy_->store();
    if (!gs.alive(g)) return;
    Participant p;
    p.galactic = g;
    p.galactic_id = gs.id(g);
    p.owner = owner;
    p.type = static_cast<uint32_t>(gs.type(g));
    p.side = side;
    p.reserve = reserve;
    p.starbase = starbase;
    p.structure = structure;
    const galactic::ConflictTypeInfo& ti = rules_->type(p.type);
    p.pop = participant_pop(ti);  // pop(T, mode) 0x373500, land / space override
    const auto& types = galaxy_->rules().types;
    p.power = p.type < types.size() ? types[p.type].ai_combat_power : 0.0f;
    for (const auto& [mt, n] : ti.members)
        if (mt < types.size()) p.power += static_cast<float>(n) * types[mt].ai_combat_power;
    parts_.push_back(p);
}

std::vector<uint32_t> TacticalBattle::spawn_types(const Participant& p) const {
    std::vector<uint32_t> members = participant_members(p);
    if (!flies_as_transport(p)) return members;
    std::vector<uint32_t> out;
    for (const galactic::CompanyShip& ship : galactic::company_ships(*rules_, p.type, members)) out.push_back(ship.type);
    return out;
}

uint32_t TacticalBattle::recorded_type(const Unit& u) const {
    if (u.container != kNoContainer) return teams_.containers[u.container].type;
    const Participant& p = parts_[u.participant];
    return flies_as_transport(p) && u.type == rules_->type(p.type).space_transport ? p.type : u.type;
}

std::vector<uint32_t> TacticalBattle::participant_members(const Participant& p) const {
    std::vector<uint32_t> out;
    const galactic::ConflictTypeInfo& ti = rules_->type(p.type);
    // a company that lost members in an earlier battle spawns its survivors only.
    if (!ti.members.empty() && galaxy_ && p.galactic)
        if (const std::vector<uint32_t>* s = galaxy_->company_survivors(p.galactic)) return *s;
    if (ti.members.empty()) {
        out.push_back(p.type);
    } else {
        for (const auto& [mt, n] : ti.members)
            for (int32_t i = 0; i < n; ++i) out.push_back(mt);
    }
    return out;
}

uint32_t TacticalBattle::desc_of(uint32_t type) const {
    for (size_t i = 0; i < tables_state_.types_used.size(); ++i)
        if (tables_state_.types_used[i] == type) return tables_state_.descs[i];
    return 0;
}

const BattleTables::UnitVisuals* TacticalBattle::visuals_of_type(uint32_t type) const {
    for (size_t i = 0; i < tables_state_.types_used.size(); ++i)
        if (tables_state_.types_used[i] == type) return tables_state_.descs[i] < tables_state_.data->units.size() ? &tables_state_.data->units[tables_state_.descs[i]] : nullptr;
    return nullptr;
}

const TacticalBattle::Unit* TacticalBattle::unit_by_id(objects::ObjectId id) const {
    const auto it = std::lower_bound(units_.begin(), units_.end(), id, [](const Unit& u, objects::ObjectId v) { return u.id < v; });
    return (it == units_.end() || it->id != id) ? nullptr : &*it;
}

TacticalBattle::Unit* TacticalBattle::unit_by_id(objects::ObjectId id) {
    return const_cast<Unit*>(std::as_const(*this).unit_by_id(id));
}

// ---- setup ---------------------------------------------------------------------------------------------------------

void TacticalBattle::setup(TacticalMode& mode, terrain::MapData map, SimRng& rng, uint32_t players, const ParallelFor& pf, uint64_t global_frame) {
    events_.oi_global_frame = global_frame;
    map_state_.map = std::move(map);
    map_state_.land_box = land_terrain_box(map_state_.map.terrain);  // #156: the terrain is fixed for the battle
#ifdef ALAMO_SIM_HAVE_ASSETS
    // refixf t07 (SPACE_AVOIDANCE §3.1 / §3.2 / §7.2): the tree boxes and the precise projectile test read the type
    // model's collision data (Space_Model_Name / Land_Model_Name, as the fighter avoidance does). A model that does not
    // load gives no data and its type keeps the extent box and box hits [port]. [port] So does a type without a model
    // name (retail: no model, box [P, P + 0.1], never hit): the synthetic test data has no model names, and among the FoC
    // projectile-collidable types only Dummy_Barrage_Target and abstract base types have none.
    if (catalog_->files()) {
        const BattleCatalog* cat = catalog_;
        const bool space = map_state_.map.is_space();
        mode.set_model_source([cat, space](objects::TypeIndex t) {
            TacticalMode::ModelRef r;
            r.model = cat->shared_avoid_model(t, space);
            r.known = r.model != nullptr;
            return r;
        });
    }
#endif
    // --- OI objects: computed behaviour intervals (SHIELDED / POWERED) from GameConstants, before any object exists ---
    {
        const tc::CombatConfig& gc = catalog_->combat_config();
        objects::BehaviorIntervalConfig ic;
        ic.fps = gc.fps;
        ic.shield_recharge_interval_secs = gc.shield_recharge_interval_secs;
        ic.energy_recharge_interval_secs = gc.energy_recharge_interval_secs;
        mode.primary().set_interval_config(ic);
    }
    // --- end OI objects ---
    tables_state_.build->pf = pf;  // OPT3 t09
    bt_.bind(rng, players);  // pad objects join the battle with their add_unit draws
    bt_map_prepass();          // REMAINING_GAPS §3.1: base-level filter + branched-map discard; map types -> tables
    // #109: a land map's passability grid, obstacle stamps and region map read only the map (final after the prepass), the
    // const type data, the catalog's model cache and the movement classes, so they build on a job while the type tables
    // below build here; the movement world adopts them where it built them before. Same grid and regions: the same
    // footprints applied in order, and RegionMap::build of that grid with the world's masks.
    const auto movement_config = [this] {
        mv::MovementConfig mc;
        mc.mode = space_ ? mv::MoveMode::Space : mv::MoveMode::Land;
        mc.constants = catalog_->movement_constants();  // the movement GameConstants (mods)
        // [port] #1605 tier 1: simultaneous scripted approaches need live steering. Independent
        // fallback paths can overlap and snap to a new heading on reaching the same target.
        mc.space_demo = space_demo();
        mc.space_steering = cfg_.settings.space_steering || mc.space_demo;
        mc.space_steering_ships = mc.space_demo ? 0 : cfg_.settings.space_steering_ships;
        return mc;
    };
    struct LandGrid {
        mv::PassabilityGrid grid;
        mv::RegionMap regions;
        std::vector<uint32_t> masks;  // the world's classes().distinct_masks()
    };
    std::optional<LandGrid> land_grid;
    std::function<void()> land_grid_wait;
    struct WaitOnExit {
        std::function<void()>& wait;
        ~WaitOnExit() {
            if (!wait) return;
            try {
                wait();  // an early exit (exception) still waits: the job reads this frame's map and grid
            } catch (...) {
            }
        }
    } land_grid_guard{land_grid_wait};
    const auto build_land_grid = [this, &pf](mv::PassabilityGrid& grid) {
#ifdef ALAMO_SIM_HAVE_ASSETS
        // #109: preload the map's LAND_OBSTACLE models (including Obstacle_Proxy_Type) in parallel once per file
        // before stamp_map_obstacles queries their avoid models and extents, instead of loading each model serially
        // (and twice, once for avoid_model and once for model_info) inside the map-object loop.
        if (catalog_->files()) {
            const objects::GameObjectTypes& ty = catalog_->types();
            const TypeCrcIndex& index = catalog_->type_crc_index();
            std::vector<uint32_t> obs_types;
            for (const terrain::ObjectPlacement& o : map_state_.map.objects) {
                const objects::TypeIndex t = index.find(o.type_crc);
                if (t == objects::kNone || t >= ty.size()) continue;
                if (!ty.has_behavior(t, objects::BehaviorSet::Union, 0x14)) continue;  // LAND_OBSTACLE
                obs_types.push_back(mv::land_obstacle_footprint_type(ty, t));
            }
            if (!obs_types.empty()) catalog_->preload_models(obs_types, false, pf);
        }
#endif
        grid = mv::grid_from_map(map_state_.map);
        // battle host: model bounds for the LAND_OBSTACLE footprints without Obstacle_Width / _Height and the
        // Fine_Tune_Occupied_Passability ray (MOVEMENT 1.3; the same hooks as land_obstacle_attach).
        const mv::MapStampHooks stamp_hooks = land_stamp_hooks(catalog_);
        mv::stamp_map_obstacles(grid, map_state_.map, catalog_->types(), &stamp_hooks, pf);  // footprints sampled in parallel
    };
    if (!space_ && visuals_.background) {
        land_grid.emplace();
        land_grid->masks = movement_config().classes.distinct_masks();
        land_grid_wait = visuals_.background([build_land_grid, &pf, g = &*land_grid] {  // a copy: the guard outlives the local
            build_land_grid(g->grid);
            g->regions.build(g->grid, g->masks, pf);
        });
    }
#ifdef ALAMO_SIM_HAVE_ANIM
    // #109: the animation models of the map load's start-frame draws (SimAnimation::preload_*) load on a job as well;
    // the map load adopts them, so its draws find them cached.
    SimAnimation* const map_models = bt_map_models();
    std::optional<SimAnimation::Preload> map_models_ahead;
    std::function<void()> map_models_wait;
    WaitOnExit map_models_guard{map_models_wait};
    if (map_models) {
        map_models_ahead.emplace(map_models->preload_list(bt_map_model_types(), mode.kind()));
        if (!map_models_ahead->models.empty()) {
            if (visuals_.background)
                map_models_wait = visuals_.background([map_models, a = &*map_models_ahead, &pf] { map_models->preload_load(*a, pf); });
            else
                map_models->preload_load(*map_models_ahead, pf);
        }
    }
#endif
    bt_add_pad_types(map_state_.map);    // battle host: the map's pad UC / constructed types join the tables (before combat exists)
    oi_add_ability_types();    // OI abilities: ability-spawned / survivor types join the tables (before combat exists)
    hg_add_types();            // hangars: launched squadrons / ships and the station chain join the tables
    ga_add_types();            // the battle players' planet-bonus upgrade types join the tables
    sp_add_types();            // the map spawners' indigenous units (and pack teams) join the tables
    // hg_add_types adds the tactical production lists (_Multiplayer in a skirmish, _Campaign otherwise, #660), so the ability / survivor types of those units join now
    // (Pirate_Skiff_U's Destruction_Survivors pilot was created as a prop: no combat, no movement, never used by the AI).
    oi_add_ability_types();
#if defined(ALAMO_SIM_HAVE_ASSETS) || defined(ALAMO_SIM_HAVE_ANIM)
    std::vector<uint32_t> secondary_types, survivor_members;
    collect_preload_types(0, 0, secondary_types, &survivor_members);
#endif
#ifdef ALAMO_SIM_HAVE_ASSETS
    // the model files of the map's placements (after the prepass: a land skirmish's team markers are its pads
    // now), the participants, and all secondary battle types (death clones, breakoffs, debris particles, projectiles,
    // ability props, survivor members) load in parallel here instead of one type at a time mid-battle; results unchanged.
    if (catalog_->files()) {
        const TypeCrcIndex& index = catalog_->type_crc_index();
        std::vector<uint32_t> preload;
        preload.reserve(map_state_.map.objects.size() + parts_.size() + secondary_types.size());
        for (const terrain::ObjectPlacement& pl : map_state_.map.objects)
            if (const objects::TypeIndex t = index.find(pl.type_crc); t != objects::kNone) preload.push_back(static_cast<uint32_t>(t));
        for (const Participant& p : parts_) preload.push_back(p.type);
        preload.insert(preload.end(), secondary_types.begin(), secondary_types.end());
        const bool space = map_state_.map.is_space();
        catalog_->preload_models(preload, space, pf);
        if (!survivor_members.empty())
            catalog_->preload(survivor_members, space,
                              BattleCatalog::kPreloadBones | BattleCatalog::kPreloadAvoid |
                                  (space ? 0u : BattleCatalog::kPreloadExtents),
                              pf);
    }
#endif
    const objects::GameObjectTypes& types = catalog_->types();
    float mn[2] = {-5000.0f, -5000.0f}, mx[2] = {5000.0f, 5000.0f};
    if (!map_state_.map.playable_box(mn, mx)) {
        mn[0] = mn[1] = -5000.0f;
        mx[0] = mx[1] = 5000.0f;
    }
    float zmin = -1.0e6f, zmax = 1.0e6f;
    if (map_state_.map.is_space()) {
        zmin = map_state_.map.space.playable_min[2];
        zmax = map_state_.map.space.playable_max[2];
    }
    mode.set_bounds({{mn[0], mn[1], zmin}, {mx[0], mx[1], zmax}});
    // [port] fallback anchors / facings (maps without Defending Forces / Attacker Entry markers): +-45% of the box on X,
    // facing each other. bt_place_forces replaces them from the markers (§3.2 steps 6-7).
    {
        const float cx = 0.5f * (mn[0] + mx[0]), cy = 0.5f * (mn[1] + mx[1]), hx = 0.5f * (mx[0] - mn[0]);
        deployment_.anchor[0] = {cx + 0.45f * hx, cy, 0.0f};
        deployment_.anchor[1] = {cx - 0.45f * hx, cy, 0.0f};
        deployment_.facing[0] = {-1.0f, 0.0f, 0.0f};
        deployment_.facing[1] = {1.0f, 0.0f, 0.0f};
        deployment_.drop_facing[0] = deployment_.drop_facing[1] = Vec3{};  // mode +0x288 starts zeroed (no marker -> yaw 0)
        // skm2 t02 [port]: a skirmish map's slots 2.. without a spawn marker: +-45% of the box on Y, then the corners, facing
        // the centre.
        const float hy = 0.5f * (mx[1] - mn[1]);
        static constexpr float kExtra[6][2] = {{0.0f, 0.45f}, {0.0f, -0.45f}, {0.45f, 0.45f}, {-0.45f, -0.45f}, {0.45f, -0.45f}, {-0.45f, 0.45f}};
        for (uint8_t s = 2; s < kMaxSides; ++s) {
            const float ox = kExtra[s - 2][0], oy = kExtra[s - 2][1];
            deployment_.anchor[s] = {cx + ox * hx, cy + oy * hy, 0.0f};
            const float len = dmath::sqrt(ox * ox * hx * hx + oy * oy * hy * hy);
            deployment_.facing[s] = len > 0.0f ? Vec3{-ox * hx / len, -oy * hy / len, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
            deployment_.drop_facing[s] = Vec3{};
        }
    }
    // Movement world.
    movement_ = std::make_unique<mv::MovementSystem>(movement_config());
    // cu8j t01 (MOVEMENT §4.6.2): the movement coordinator update runs at the end of the tick (TacticalBattle::tick), after
    // the object services, as retail's common tick step 10; the movement tick does not run it.
    movement_->set_deferred_composition(true);
    // the engagement questions movement asks (crush hostility = the combat relation, MOVEMENT.md 5.5; attack
    // ranges; the land fire test; the turret aim point; the arrival lock) come from the battle's one EngagementQueries
    // (tactical_battle_engagement.cpp), also handed to combat below.
    engagement_.mode = &mode;
    movement_->set_engagement(&engagement_);
    // s78n t14 part B (FIGHTER_FLYING §7.1, 0x5c8890): Scatters_From_Crushers of the owner's faction ([port] false for an
    // owner without a galactic player).
    movement_->set_scatters_fn([this](int32_t owner) {
        if (!galaxy_ || !rules_ || owner < 0 || static_cast<size_t>(owner) >= galaxy_->players().size()) return false;
        return rules_->faction(galaxy_->players()[static_cast<size_t>(owner)].faction).scatters_from_crushers;
    });
    // s78n t10 (TACTICAL_COMBAT §5.4.6 port spec item 4): the space composition's candidate boxes are the world AABB
    // 0x3982b0 - the Space_Model_Name collision bound through the unit's yaw and Scale_Factor (as avoid_snapshot builds
    // the avoidance members); a type without a space model name has no model (the 0.1 box at the position). [port] no
    // model files in this run, or a named model that does not load: no data (MovementSystem keeps its stand-in).
    if (space_)
        movement_->set_model_bound_fn([this](mv::ObjectId id, const mv::AvoidModel*& model, float& scale) {
            const Unit* u = unit_by_id(id);
            const objects::GameObjectTypes& types = catalog_->types();
            if (!u || u->type >= types.size() || !catalog_->files()) return false;
            scale = types.columns().scale_factor[u->type];
            model = nullptr;
            if (ascii_trim(types.get(u->type, objects::tags::Space_Model_Name)).empty()) return true;
            model = catalog_->avoid_model(u->type, true);
            return model != nullptr;
        });
#ifdef ALAMO_SIM_HAVE_ANIM
    // REMAINING_GAPS §4.3-4.7: special-locomotor anim lengths = the model's clip (variant 0) in sim frames (30 / s).
    movement_->set_anim_length_fn([this](objects::ObjectId id, int32_t type) -> uint32_t {
        const anim::AnimWorld* w = hooks_ ? hooks_->world() : nullptr;
        const anim::AnimModel* m = w ? w->model(id) : nullptr;
        const anim::ClipRef* c = m ? m->clip(type, 0) : nullptr;
        if (!c || !c->clip || c->clip->fps <= 0.0f) return 0u;
        return static_cast<uint32_t>(frames_ceil(static_cast<double>(c->clip->frame_count) * 30.0 / static_cast<double>(c->clip->fps)));
    });
    // a deployed build pad (Mobile Defense Unit) with something on it does not undeploy.
    movement_->set_undeploy_block_fn([this](objects::ObjectId id) { return pad_occupied(id); });
    // a unit in a gravity control field does not start a deploy (Walk Deploy(true), every route).
    movement_->set_deploy_block_fn([this](objects::ObjectId id) { return abilities_ && abilities_->in_gravity_field(id); });
    // S8 t11 (MOVEMENT §3.2): the Walk deploy clips (anim 0x19 / 0x1A, variant 0 [port]: retail draws a synced variant).
    movement_->set_deploy_clip_fn([this](objects::ObjectId id, int32_t type, uint32_t& frames, float& fps) {
        const anim::AnimWorld* w = hooks_ ? hooks_->world() : nullptr;
        // S8 t11 follow-up: the drawn variant once it plays (SimAnimation::deploy, drive_animation), else variant 0.
        const anim::SlotView sv = w ? w->slot(id) : anim::SlotView{};
        const anim::AnimModel* m = w ? w->model(id) : nullptr;
        const anim::ClipRef* c = sv.type == type && sv.clip ? sv.clip : (m ? m->clip(type, 0) : nullptr);
        if (!c || !c->clip || c->clip->fps <= 0.0f) return false;
        frames = c->clip->frame_count;
        fps = c->clip->fps;
        return true;
    });
#endif
    if (space_) {
        // S7 t07 (MOVEMENT §2.2): SPACE_OBSTACLE types without an XML radius are sized by their space model's collision
        // bound (the capture / construction pods), as in space_obstacles_sync.
        mv::SpaceObstacleHooks so_hooks;
        const BattleCatalog* so_cat = catalog_;
        so_hooks.model_half_extents = [so_cat](uint32_t t, float& hx, float& hy) { return so_cat->space_model_half_extents(t, hx, hy); };
        mv::space_from_map(movement_->space(), map_state_.map, &types, &so_hooks);
        // FIGHTER_FLYING §5: the fighter cell grids build from the playable box at the first tick with a fighter; a
        // map without one gets the fallback box above.
        if (!movement_->space().has_box()) movement_->space().set_box({mn[0], mn[1]}, {mx[0], mx[1]});
        // SPACE_AVOIDANCE: the fighter avoidance hook over this tick's tree members (avoid_snapshot).
        movement_->set_fighter_avoid_fn([this](mv::ObjectId, mv::F3 c, mv::F3 h, mv::F3 a, mv::F3 b, mv::F3& hit) {
            return mv::space_avoid(avoidance_.members, avoidance_.grid, c, h, a, b, hit);
        });
        fighter_formation_hooks();  // s78f t02
    } else {
        if (land_grid) {
            if (land_grid_wait) {  // empty: it ran inline (a serial pool)
                const std::function<void()> wait = std::move(land_grid_wait);
                land_grid_wait = nullptr;
                wait();
            }
            movement_->set_grid(std::move(land_grid->grid), std::move(land_grid->regions), land_grid->masks, pf);
        } else {
            mv::PassabilityGrid grid;
            build_land_grid(grid);
            movement_->set_grid(std::move(grid), pf);
        }
        movement_->air().set_box({mn[0], mn[1]}, {mx[0], mx[1]});  // REMAINING_GAPS §4.3-4.6: air units plan in the playable box
        const terrain::MapData* m = &map_state_.map;
        movement_->set_height_fn([m](float x, float y) { return m->terrain.sample_height(x, y); });
        // trn1 t03 (MOVEMENT §3.6): Water-class units (hover) stand on the water plane where it lies above the ground.
        movement_->set_water_plane(m->terrain.header.water_type != terrain::WaterType::None, m->terrain.header.water_height);
        // FIGHTER_FLYING §6: flying hooks. object_position = a circling target that is not a mover (structures: the
        // combat position). clearance (0x63b640, §6.3.1) = the movers' Corvette-layer query with the type data of
        // clearance_info (MovementSystem::clearance_query).
        mv::FlyingHooks fh;
        fh.clearance = [this](mv::ObjectId id, mv::FlyVec3 from, mv::FlyVec3 to, float m) {
            return movement_->clearance_query(id, from, to, m,
                                              [this](mv::ObjectId o, mv::ClearanceInfo& ci) { return clearance_info(o, ci); });
        };
        fh.object_position = [this](mv::ObjectId id, mv::FlyVec3& pos) {
            if (!combat_ || !combat_->has_unit(id) || !combat_->alive(id)) return false;
            const tactical::Vec3 p = combat_->position(id);
            pos = mv::FlyVec3{p.x, p.y, p.z};
            return true;
        };
        movement_->set_flying_hooks(std::move(fh));
    }
    // Combat wrapped by the ability system (S9: it installs itself as the combat hooks; the forwarder adds the
    // animation hookups and replaces it as the installed hooks).
    tc::CombatConfig cc = catalog_->combat_config();  // OI tactical: GameConstants-driven defaults
    cc.mode = space_ ? tc::GameMode::Space : tc::GameMode::Land;
    cc.object_max_health_multiplier = space_ ? catalog_->space_health_multiplier() : catalog_->land_health_multiplier();
    cc.hardpoint_health_multiplier = space_ ? 1.5f : 1.0f;
    cc.parallel_units = cfg_.settings.parallel_combat;
    std::vector<tc::PlayerInfo> infos(players);
    for (uint32_t p = 0; p < players && p < galaxy_->players().size(); ++p) {
        infos[p].ai = !galaxy_->players()[p].human;
        // the AI difficulty adjustment (TACTICAL_COMBAT §3.6 step 12 / §4.3) and the faction's retreat damage
        // factor for this mode (§3.6 step 9).
        if (const galactic::DifficultyRules* d = galaxy_->ai_difficulty(static_cast<int32_t>(p))) {
            infos[p].ai_damage_multiplier = d->damage_multiplier;
            infos[p].faction_health = d->health_multiplier;
            infos[p].faction_shield = d->shield_multiplier;
        }
        const galactic::ConflictFactionInfo& fi = rules_->faction(galaxy_->players()[p].faction);
        infos[p].retreat_damage_mod = space_ ? fi.space_retreat_damage_mod : fi.land_retreat_damage_mod;
        if (const uint32_t f = galaxy_->players()[p].faction; f < galaxy_->rules().factions.size())
            infos[p].faction = name_crc(galaxy_->rules().factions[f].name);  // Projectile_Blast_Area_Immune_Faction
        // TACTICAL_COMBAT §2.2: the target scan skips players whose faction is Is_Neutral (player +0x68 -> faction +0x108).
        infos[p].active = !bt_owner_neutral(static_cast<int32_t>(p));
    }
    combat_ = std::make_unique<tc::CombatSystem>(tables_state_.data->combat, cc, std::move(infos));
    // S7 t30 (TACTICAL_COMBAT §2.10) [H]: the relation table (0 friendly, 1 enemy, 2 neutral) from the skirmish / campaign
    // rules (bt_start_relation); a script's Make_Ally / Make_Enemy writes it later (set_relation). Every combat path reads
    // "enemy" = 1 (auto-target, formation target, the human attack, projectile hits, area damage, stun, turret drop), so a
    // relation-2 player (Is_Neutral faction) is attacked by nobody and attacks nobody.
    for (uint32_t p = 0; p < players; ++p)
        for (uint32_t q = 0; q < players; ++q)
            combat_->set_relation(static_cast<int32_t>(p), static_cast<int32_t>(q),
                                  bt_start_relation(static_cast<int32_t>(p), static_cast<int32_t>(q)));
    combat_->reserve(256, 2048, 32, 256);
    attach_rocket_terrain();  // refixf t01
    combat_->set_trees(&mode.trees());  // between-tick detonations (also right after a load)
    if (!space_) {
        // S8 t01 (TACTICAL_GAPS 3.1 slot 43): LAND_OBSTACLE targets' aim walk over the cells their stamp occupies (map
        // placements' stamps move to the spawned objects in bt_map_load; objects spawned later are stamped by
        // land_obstacles_sync). The cell centre is always written (ObstacleCellFn contract). A stamp with no cells (water
        // rule / Fine_Tune / off the grid) answers Free: retail gates the walk on the LAND_OBSTACLE behaviour (obj +0x346),
        // not on the cell count, so the walk starts on an unoccupied cell, snaps to it and uses E = sqrt(200). NoFootprint
        // (half-extent rule) only for an object never stamped [port: a type without Obstacle_Width / _Height and without
        // model extents].
        const mv::MovementSystem* ms = movement_.get();
        combat_->set_obstacle_cell_query([ms](tc::ObjectId id, tactical::Vec3 p, tactical::Vec3& c) {
            const mv::PassabilityGrid& g = ms->grid();
            const int32_t cx = mv::world_to_cell(p.x), cy = mv::world_to_cell(p.y);
            const mv::V2 cc = mv::cell_center(cx, cy);
            c = tactical::Vec3{cc.x, cc.y, p.z};
            if (!g.stamped(id)) return tc::ObstacleCell::NoFootprint;
            return g.occupies(id, cx, cy) ? tc::ObstacleCell::Occupied : tc::ObstacleCell::Free;
        });
        // S8 t10 (LOB_SOLVER §5.1): a garrisoned shooter's host for the garrison gun bones (obj +0x2b0).
        combat_->set_garrison_host_query([this](tc::ObjectId id) -> tc::ObjectId { return garrison_holder_of(id); });
    }
    abilities_ = std::make_unique<ta::AbilitySystem>(*combat_, tables_state_.data->abilities, catalog_->ability_config(space_, cfg_.skirmish));
    abilities_->reserve(256, 512);
    // --- P4 tactical: campaign Black Market gate, before any unit is added (Active_By_Default / automatic specials) ---
    for (uint32_t p = 0; p < players && p < galaxy_->players().size(); ++p) {
        std::vector<uint32_t> blocked = black_market_blocked_abilities(tables_state_.data->abilities, *galaxy_, static_cast<int32_t>(p));
        if (!blocked.empty()) abilities_->set_black_market_blocked(static_cast<int32_t>(p), std::move(blocked));
    }
    // --- end P4 tactical ---
    hooks_ =std::make_unique<BattleHooks>(*this, *abilities_);
    combat_->set_hooks(hooks_.get());
    if (mode.has_model_source()) {
        // refixf t07 (TACTICAL_COMBAT §3.4, HOTSPOTS 0x2abcf0): per Query_Ray entry, the precise model test (SPACE_AVOIDANCE
        // §5, the object's committed pose: position, planar facing, Scale_Factor), else, with Collision_Box_Modifier > 1,
        // the start, end and midpoint of the segment against a sphere of radius max_extent x modifier. [port] max_extent =
        // the largest half extent of the object's §3.1 world box and the sphere is centred on the position (neither is
        // pinned in docs/re); the hit fraction is the first point inside (start 0, end 1, midpoint 0.5). Read-only: the
        // sweeps run on job workers (resolve_models() runs serially before them).
        const TacticalMode* tm = &mode;
        combat_->set_precise_hit([tm](const tc::PreciseQuery& q, tc::PreciseResult& r) {
            const objects::ObjectStore& st = tm->primary();
            const objects::ObjectHandle h = st.find(q.victim);
            if (!st.exists(h)) return tc::PreciseOutcome::NotModelled;
            mv::AvoidObstacle o;
            if (!tm->obstacle_of(h, o, false)) return tc::PreciseOutcome::NotModelled;
            o.collide = q.collide;
            const mv::F3 a{q.a.x, q.a.y, q.a.z}, b{q.b.x, q.b.y, q.b.z};
            mv::AvoidSegmentHit hit;
            if (mv::avoid_precise_segment(o, a, b, q.mask, q.shield_up ? 2u : 0u, hit)) {
                r.t = hit.t;
                r.mesh = hit.mesh >= 0 ? &o.model->meshes[static_cast<size_t>(hit.mesh)].name : nullptr;
                return tc::PreciseOutcome::Hit;
            }
            const float k = tm->collision_box_modifier(st.type(h));
            if (k > 1.0f) {
                const float rad = std::max(std::max(o.box_h.x, o.box_h.y), o.box_h.z) * k;
                const mv::F3 pts[3] = {a, b, {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f}};
                const float ts[3] = {0.0f, 1.0f, 0.5f};
                for (int32_t i = 0; i < 3; ++i) {
                    const float dx = pts[i].x - o.pos.x, dy = pts[i].y - o.pos.y, dz = pts[i].z - o.pos.z;
                    if (dmath::sqrt((dx * dx + dy * dy) + dz * dz) <= rad) {
                        r.t = ts[i];
                        r.mesh = nullptr;
                        return tc::PreciseOutcome::Hit;
                    }
                }
            }
            return tc::PreciseOutcome::Miss;
        });
    }
    combat_->set_engagement(&engagement_);  // the scan-range query and the land shield-sides test
    combat_->bind_rng(&rng);  // Take_Damage listeners called outside the tick (host damage) draw here
    hg_setup(mode);           // hangars: SPAWN_SQUADRON descriptors and the HangarSystem (before any unit exists)
    oi_install(mode, rng);    // OI abilities: AbilityHost hooks, the abilities' RNG, repair credit hooks
#ifdef ALAMO_SIM_HAVE_ANIM
    if (anim_) hooks_->set_anim(anim_, &anim_->world(mode), mode.kind());
    if (anim_) hooks_->set_anim_mode(&mode);  // R3 anim: behaviour hand-offs
#endif
    story_state_.retreat_allowed_frame = static_cast<uint32_t>(frames_trunc((space_ ? rules_->space_retreat_allowed : rules_->land_retreat_allowed) * 30.0f));
    fog_begin(mode, players);  // fog of war: grids (owner: fog agent)
    if (callbacks_.before_map_load) {  // the host binds the object bridge before the map objects attach their scripts
        const std::function<void()> fn = std::move(callbacks_.before_map_load);
        callbacks_.before_map_load = nullptr;
        fn();
    }
    l1_create();                // #57 t05: the special-weapon system the map objects register into
#ifdef ALAMO_SIM_HAVE_ANIM
    if (map_models_ahead) {
        if (map_models_wait) {  // empty: loaded inline (no job, or a serial pool)
            const std::function<void()> wait = std::move(map_models_wait);
            map_models_wait = nullptr;
            wait();
        }
        map_models->preload_adopt(std::move(*map_models_ahead));
    }
    if (map_models && tables_state_.data) {
        // Preload battle unit types, death clones, breakoff props, debris, projectiles, ability props, survivor
        // members, and particle/explosion types in parallel at battle load so mid-battle deaths, hits, and spawns
        // never stall T5.anim with synchronous .ALO/.ALA reads.
        // SimAnimation::preload preserves exact first-use model stats and CRCs (#109).
        std::vector<objects::TypeIndex> battle_types;
        battle_types.reserve(secondary_types.size() + survivor_members.size());
        for (const uint32_t t : secondary_types) battle_types.push_back(static_cast<objects::TypeIndex>(t));
        for (const uint32_t t : survivor_members) battle_types.push_back(static_cast<objects::TypeIndex>(t));
        if (!battle_types.empty()) map_models->preload(battle_types, mode.kind(), pf);
    }
#endif
    bt_map_load(mode, rng);     // REMAINING_GAPS §3.1: map objects in map order (Map_Load_Spawn_Table draws)
    // cu8g t02 (CU8G_T02_ENV_PICK_RE §1 / §3 step 7): the environment pick, the map loader's last synced draw - after the
    // chunk-0x102 objects and their spawn-table draws, before every post-load step (skirmish base / start forces, the
    // campaign starbase / structures). Not saved: a loaded battle's read_part(State) takes the map's start index instead.
    weather_.set_environment(pick_environment(map_state_.map.environments, rng));
    // cu8i t02 (CU8G_T02_ENV_PICK_RE §7 / §8 item 7): Load_Map's tail, after the pick: the deferred GOM post-load pass
    // (0x2b4440 -> 0x3952e0 -> 0x39bcb0) puts each movable object without a movement coordinator into a new one, which
    // creates a formation: one FormationClass ctor draw int(1, FPS) per object, in object order, whatever the owner: the
    // Is_Neutral map units count too (_MP_LAND_ENDOR: its one Land_Speeder, retail 1 draw; battle units since #334 t01). cu8j t02
    // (MOVEMENT §4.7.3): land and space alike, through the full adopt predicate (mv_adopt: the mode's locomotor kind).
    // #699 (0x3952e0, decompiled.c 633964-633985 [H]): the same per-object pass first hands an object whose type has
    // Always_Side_With_Defender (+0x90) to the conflict's defender (0x28a910), then one with Always_Side_With_Invader
    // (+0x91) to its invader (0x28a780), each through Change_Owner (0x38e5a0) when it is not already theirs. Both ids are
    // -1 without a parent galactic mode's conflict record (0x28a7a0 [M]): a skirmish or a battle built without sides
    // keeps the map owners.
    if (!cfg_.skirmish && (req_.info.defender >= 0 || req_.info.attacker >= 0)) {
        std::vector<std::pair<objects::ObjectId, int32_t>> sides;
        const objects::ObjectStore& st = mode.primary();
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.alive(h)) continue;
            const objects::TypeIndex t = st.type(h);
            if (t >= types.size()) continue;
            int32_t owner = st.owner(h);
            if (types.get(t, objects::tags::Always_Side_With_Defender) && req_.info.defender >= 0)  // ledger: consumes GameObjectType.Always_Side_With_Defender
                owner = req_.info.defender;
            if (types.get(t, objects::tags::Always_Side_With_Invader) && req_.info.attacker >= 0)  // ledger: consumes GameObjectType.Always_Side_With_Invader
                owner = req_.info.attacker;
            if (owner != st.owner(h)) sides.emplace_back(st.id(h), owner);
        }
        for (const auto& [id, owner] : sides) s4_set_owner(mode, id, owner);
    }
    {
        const objects::ObjectStore& st = mode.primary();
        for (const objects::ObjectHandle h : st.all_objects()) (void)mv_adopt(mode, h, rng);
    }
    bt_spawn_team_swaps(mode, rng);  // #414: skirmish team-marker pads outside map_init_ (vf9, no TTM stamps)
    bt_pad_restore(mode);            // §6.5: persistent pad children
    bt_skirmish_base(mode);      // t50: the land skirmish's pre-built base
    l1_setup(mode);            // L1 systems: strikes, space fields (before the start-force deploys)
    bt_place_forces(mode, rng, pf);  // §3.2: starbase, structures, defender / attacker start forces
    sk_garrison_setup();             // the skirmish slots' garrison (start-force) lists
    bt_landing_points(mode);     // §3.3: the attacker's map-owned reinforcement points
    ga_spawn_upgrades(mode);     // galab t03 (0x2a1eb0 -> 0x2afc10): planet-bonus upgrade objects, after the start forces
    bt_sky_domes(mode);          // the post-load start's sky dome objects (the last ids of the setup)
    // #734 (0x2af4f0): the mode's tree thresholds, *_Grid_Cull_Size; only which entries sit in the root list changes
    // (query results and the spatial hash do not).
    mode.set_large_thresholds(catalog_->tree_collidable_threshold(space_), catalog_->tree_avoidance_threshold(space_));
    mode.finish_load(pf);
    space_obstacles_sync(mode);  // the starbase / structures as space static entries (MOVEMENT §2.2)
    land_obstacles_sync(mode, pf);   // LAND_OBSTACLE objects spawned during the setup (MOVEMENT §1.3)
    bt_shield_stamps(mode);  // battle host: base-shield secondary occupants (land)
    fog_after_deploy(mode);  // fog of war: dense mask, battle scale (owner: fog agent)
    vm_setup(mode);          // victory monitor records (§2.5) and the start's victory-relevant objects
    // the setup's tables are complete. The build is kept (serial preload from now on) so a type first
    // spawned by a game-object script can join the live tables (script_add_types); nothing else extends them after setup.
    tables_state_.build->pf = serial_for;
}

// S8 t17 (FIGHTER_FLYING §4.10 B): each combat unit's squadron for the shared team target. Derived state (not saved):
// refreshed at the tick start and in the load finalize step (finalize_load), so a command applied before the first tick after a load sees the same
// groups as an uninterrupted run.
void TacticalBattle::share_groups_sync() {
    if (!space_ || !movement_ || !combat_) return;
    for (const Unit& u : units_)
        if (combat_->has_unit(u.id))
            combat_->set_share_group(u.id, u.container < teams_.containers.size() && movement_->fighter_squad(teams_.containers[u.container].id)
                                               ? teams_.containers[u.container].id
                                               : tc::kNoObject);
}

void TacticalBattle::attach_rocket_terrain() {
    // refixf t01 (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.4.5 mode 1, §2.4.6): land spline rockets follow the heightmap and stay
    // inside its extent box (0x1320d0: centre (W c / 2, H c / 2), half sizes W c / 2, H c / 2). [M] W c, H c are taken as
    // the port grid's covered extent ((width - 1) x kVertexSpacing, origin 0: the frame of Terrain::sample_height).
    // Space battles and maps without a heightmap: flat ground at z 0, no box. Not saved: re-attached after a load.
    if (!combat_) return;
    tc::RocketTerrain rt;
    const terrain::Terrain& tr = map_state_.map.terrain;
    if (!space_ && tr.present && tr.width >= 2 && tr.height >= 2) {
        const terrain::Terrain* tp = &tr;
        rt.height = [tp](float x, float y) { return tp->sample_height(x, y); };
        const float w = static_cast<float>(tr.width - 1) * terrain::kVertexSpacing;
        const float h = static_cast<float>(tr.height - 1) * terrain::kVertexSpacing;
        rt.has_box = true;
        rt.cx = 0.5f * w;
        rt.cy = 0.5f * h;
        rt.hx = 0.5f * w;
        rt.hy = 0.5f * h;
        // S8 t06 (legacy docs/re/LOB_SOLVER.md §6.6): the grid for the projectile ground test (cell triangles + water plane), in the
        // same frame (origin 0, kVertexSpacing cells, int16 heights x kHeightScale).
        rt.grid.cell = terrain::kVertexSpacing;
        rt.grid.width = tr.width;
        rt.grid.height = tr.height;
        rt.grid.heights = tr.heights;
        rt.grid.height_scale = terrain::kHeightScale;
        rt.grid.water_height = tr.header.water_height;
        rt.grid.water_type = static_cast<uint32_t>(tr.header.water_type);
    }
    combat_->set_rocket_terrain(std::move(rt));
    // trn1 t01 / t02 (legacy docs/re/TRN1_TERRAIN_GAMEPLAY.md §1 - §2): the cover cell test and the SurfaceFX surface reading.
    // Land maps with a heightmap only; not saved (re-attached after a load, like the rocket terrain).
    tc::SurfaceQueries sq;
    if (!space_ && tr.present && tr.width >= 2 && tr.height >= 2) {
        const terrain::Terrain* tp = &tr;
        sq.cell_surface = [tp](float x, float y) { return tp->cell_surface_type(x, y); };
        sq.surface = [tp](float x, float y) { return tp->surface_type_at(x, y); };
        sq.under_water = [tp](float x, float y) { return tp->under_water(x, y); };  // trn1 t04
    }
    combat_->set_surface_queries(std::move(sq));
}

}  // namespace alamo::sim
