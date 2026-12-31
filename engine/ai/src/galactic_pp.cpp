// Over 1,000 lines because the potential plan marshallers share solver inputs and the reservation order at commit.
// Galactic PotentialPlan (legacy docs/re/AI_GALACTIC_2.md §1, §2.1-2.2): the nine galactic marshallers on the generic
// solver core (ai_plans.hpp run_pp_solver), the ETA / source-planet choice after every commit, the free-store
// entry reservations (+0x30) and the planet build-queue reservations of commit step 4.
// [H] rules are the doc's; [M] / [port] mark the data the port does not have (see the A2 open items).
#include "galactic_ai_impl.hpp"

#include "alamo/ai/pp_marshallers.hpp"  // ref5 t05
#include "alamo/core/profile.hpp"
#include "alamo/galactic/auto_resolve.hpp"
#include "alamo/lua/object_bridge.hpp"

namespace alamo::ai {

namespace {

constexpr float kVeto = kAiBigFloat;
constexpr double kInf = kPpInfinite;
constexpr float kLevelFactorK = 1.0f;  // 0x140b16c8c = GameConstants +0x148C, ctor 1.0, no XML tag (AI_GALACTIC_3 §8) [H]

// 0x5f1990 list entry (galactic_ai_tokens.hpp): entry 0 = the ground total, entry 1 = the space total, then the typed ground
// rows, then the typed space rows (AI_GALACTIC_TOKENS §9.2).
using ContrastEntry = GalacticContrastEntry;
constexpr size_t total_entry(bool space) { return space ? 1u : 0u; }

struct PpRec {  // rec[i] (0xB8)
    uint32_t type = gal::kNoIndex;
    int32_t free_unit = -1;      // +4 (index into the eligible free-store units)
    int32_t start_team = -1;     // +0xC
    int32_t team_slot = -1;      // +0x10
    int32_t contrast_entry = -1; // +0x14
    float prod_score = 0.0f;     // +0x18
    double prod_t = 0.0;         // Production Setup C scratch
    std::vector<int32_t> teams;  // +0x20 slot indices
    std::vector<std::pair<int32_t, float>> pairs;  // +0x98 (entry, weight)
    std::vector<std::pair<uint16_t, float>> buildable_sources;  // (source_list index, btime) from ProductionM::setup_c
    uint32_t fs_begin = 0, fs_end = 0;  // CSR range in GalPp::fs_by_rec
    float terrain_score = 0.0f;         // TerrainM::setup_c
    float survival_score = 0.0f;        // SurvivalM::setup_c
    bool is_hero = false;        // +0x54
    bool non_escort = false, escort = false;  // +0xB0 / +0xB1
    bool ground = false, space = false;       // +0x90 / +0x91 layer flags (AI_GALACTIC_TOKENS §9.8: +0x90 ground, +0x91 space)
    bool prod_disabled = false;
    bool buildable_sources_ready = false;
};

struct PpSlot {  // 0x50 B
    uint32_t tf = 0, team = 0;
    std::vector<uint32_t> assigned;  // selection indices
    float cost_sum = 0.0f;           // +0x28
    uint64_t mask = 0;               // +0x30
    bool hero_attach = true, special = true;
    PlanetIndex stage = kInvalidPlanet;
    int32_t tf_count = 0;            // +0x48
    float tf_force = 0.0f;           // +0x4C
};

struct FsUnit {
    ObjectHandle h;
    uint32_t type = gal::kNoIndex;
    double key = 0.0;
    bool consumed = false;
};

// The PotentialPlanClass scratch of one solve.
struct GalPp {
    GalacticAiWorld::Impl& w;
    PlayerAi& pa;
    const PlanDefinition& def;
    uint32_t plan;
    uint32_t goal_type;
    int32_t target;
    int32_t player;
    int32_t category;
    float time_limit;
    int reach_level;
    bool first_solve = true;  // PP+0x104 == 0 (Init at proposal): FreeStore Setup A ignores +0x30

    std::vector<PpRec> recs;
    std::vector<PpSlot> slots;
    std::vector<FsUnit> units;
    std::vector<uint32_t> fs_by_rec;  // CSR indices into `units`, grouped by PpRec index
    double max_key = 0.0;
    std::vector<PlanetIndex> stages;  // 0x140b3a660[tf]

    // PP fields
    float avail = 0.0f, rate = 0.0f, money = 0.0f, pct_money = 0.0f, gross = 0.0f, net = 0.0f, eta = 0.0f;
    // selection (PP+0x58 / +0x78 / +0xC0 / +0x108 / +0x180)
    std::vector<uint32_t> sel_rec;
    std::vector<int32_t> sel_unit, sel_slot, sel_entry;
    std::vector<PlanetIndex> sel_source;
    std::vector<uint8_t> sel_queue;
    std::vector<float> sel_btime;
    uint64_t selected_mask = 0;  // 0x140b3a538
    bool any_hero_attach = false, any_special = false, any_escort = false;  // 0x140b3a526 / 527 / 525
    bool main_met = false, escort_met = false;                              // 0x140b3a528 / 529
    int32_t ground_queued = 0, orbital_queued = 0;                          // 0x140b3a534 / 540
    // contrast
    float tolerance = 0.0f;
    std::vector<ContrastEntry> entries;
    std::vector<double> remaining;
    bool layer_active_space = false, layer_active_ground = false;  // PP+0x1A0 / +0x1A1 (AI_GALACTIC_2 Setup C)
    // A2 galactic (AI_GALACTIC_3): PP+0x19C terrain (§6.1; empty = -1) and the remaining population 0x140b3a530
    // (§3.5, only with AI_Uses_Galactic_Pop_Cap).
    int32_t terrain = -1;
    bool pop_cap = false;
    double remaining_pop = 0.0;
    double committed_pop = 0.0;  // PP+0x1A8: the population of the units this PP produces

    GalPp(GalacticAiWorld::Impl& world, PlayerAi& p, uint32_t pl, uint32_t g, int32_t t)
        : w(world), pa(p), def(world.library.plans[pl]), plan(pl), goal_type(g), target(t), player(p.player),
          category(world.defs.goals[g].category), time_limit(world.defs.goals[g].time_limit),
          reach_level(t >= 0 ? static_cast<int>(world.defs.goals[g].reachability) : 5) {
        // PP Init 0x6c0d00 (§6.1): the target planet type's Terrain through the terrain enum; -1 without a target.
        if (has_target()) terrain = w.sim.planet_terrain(tplanet());  // A2 galactic hook
        pop_cap = w.sim.population_capped(player);  // AI: only with AI_Uses_Galactic_Pop_Cap (§3.5)
        if (pop_cap) remaining_pop = w.ai_remaining_pop(player, free_units());
        const size_t ntypes = w.sim.rules().types.size();
        if (w.pp_scratch.type_to_rec.size() < ntypes) w.pp_scratch.type_to_rec.assign(ntypes, gal::kNoIndex);
    }
    ~GalPp() {
        auto& map = w.pp_scratch.type_to_rec;
        for (const PpRec& r : recs)
            if (r.type < map.size()) map[r.type] = gal::kNoIndex;
    }
    // 0x5f22c0 (§6.2): T's effectiveness on the PP terrain (GalacticSim::terrain_effectiveness; missing -> 1.0).
    double effectiveness(uint32_t t) const { return terrain < 0 ? 1.0 : w.sim.terrain_effectiveness(tplanet(), t); }
    double pop_of(uint32_t t) const { return w.pop_of(t); }
    bool pop_allows(uint32_t t) const { return !pop_cap || pop_of(t) <= remaining_pop; }  // 0x72b3e0 / 0x72b6a0 [M]

    bool has_target() const { return target >= 0 && w.valid_planet(static_cast<PlanetIndex>(target)); }
    PlanetIndex tplanet() const { return has_target() ? static_cast<PlanetIndex>(target) : kInvalidPlanet; }
    const gal::TypeInfo* ti(uint32_t t) const { return w.type_info(t); }
    bool is_ground_structure(uint32_t t) const { const auto* x = ti(t); return x && x->kind == gal::UnitKind::GroundStructure; }
    bool is_orbital_structure(uint32_t t) const { const auto* x = ti(t); return x && x->kind == gal::UnitKind::StarBase; }  // 0x60 [M]
    bool is_structure(uint32_t t) const { return is_ground_structure(t) || is_orbital_structure(t); }
    bool space_layer(uint32_t t) const { const auto* x = ti(t); return x && (space_kind(x->kind) || x->kind == gal::UnitKind::StarBase); }
    bool ground_layer(uint32_t t) const { const auto* x = ti(t); return x && (ground_kind(x->kind) || x->kind == gal::UnitKind::GroundStructure); }
    bool hero(uint32_t t) const { return t < w.tinfo.size() && w.tinfo[t].hero; }
    bool affiliated(uint32_t t) const {
        const auto* x = ti(t);
        if (!x) return false;
        if (x->affiliation.empty()) return true;
        const uint32_t f = w.sim.players()[static_cast<size_t>(player)].faction;
        return std::find(x->affiliation.begin(), x->affiliation.end(), f) != x->affiliation.end();
    }
    int32_t player_tech() const { return w.sim.players()[static_cast<size_t>(player)].tech_level; }
    const TaskForceDef& tf_def(uint32_t tf) const { return def.task_forces[tf]; }
    const TeamDef& team_def(const PpSlot& s) const { return def.task_forces[s.tf].teams[s.team]; }
    bool slot_percent(const PpSlot& s) const { return team_def(s).percent; }
    int32_t slot_max(const PpSlot& s) const { return team_def(s).max; }

    // ---- the hooks of the shared marshallers (pp_marshallers.hpp) ----
    void pp_begin_slots() {}
    void pp_init_slot(PpSlot& s, uint32_t tf, uint32_t) {
        const TaskForceDef& d = def.task_forces[tf];
        s.hero_attach = !d.deny_hero_attach;
        s.special = !d.deny_special_weapon_attach;
        s.stage = tf < stages.size() ? stages[tf] : tplanet();
    }
    template <class F>
    void pp_team_candidates(size_t si, F&& add);  // 0x729550, below (needs w)
    int32_t pp_draw_start_team(int32_t teams) { return w.rng.synced().range_int(0, teams - 1); }
    float pp_percent_money() const { return pct_money; }
    float pp_cost(uint32_t t) const { return w.cost_none(t); }
    uint64_t pp_mask(uint32_t t) const { return w.mask_of(t); }
    float pp_power(uint32_t t) const { return w.power_of(t); }
    int32_t pp_tech_level(uint32_t t) const {
        const gal::TypeInfo* x = ti(t);
        return x ? x->tech_level : 0;
    }
    bool pp_tech_veto(const PpRec& r, int32_t tech) const { return r.free_unit < 0 && tech > player_tech(); }  // galactic only

    uint32_t ensure_rec(uint32_t type) {
        auto& map = w.pp_scratch.type_to_rec;
        if (type >= map.size()) map.resize(static_cast<size_t>(type) + 1, gal::kNoIndex);
        if (map[type] != gal::kNoIndex) return map[type];
        const auto i = static_cast<uint32_t>(recs.size());
        PpRec r;
        r.type = type;
        r.space = space_layer(type);
        r.ground = ground_layer(type);
        recs.push_back(std::move(r));
        map[type] = i;
        return i;
    }
    // The player's free-store units, collected at most once per solve (used by ai_remaining_pop, FreeStoreM, HeroM,
    // free_store_holds).
    const std::vector<ObjectHandle>& free_units() const {
        if (w.pp_scratch.commit_scan) {
            if (w.pp_scratch.commit_free_player != player) {
                w.pp_scratch.commit_free_units = w.free_units(player);
                w.pp_scratch.commit_free_player = player;
            }
            return w.pp_scratch.commit_free_units;
        }
        if (!free_units_ready) { cached_free_units = w.free_units(player); free_units_ready = true; }
        return cached_free_units;
    }
    mutable std::vector<ObjectHandle> cached_free_units;
    mutable bool free_units_ready = false;
    // The free store's types, collected once per solve: Setup B asks this for every non-affiliated type of every team
    // list, and free_units() walks every unit against every task force (a large mod's solve took 50-230 ms here).
    bool free_store_holds(uint32_t t) const {
        if (!free_types_ready) {
            for (const ObjectHandle u : free_units()) free_types.push_back(w.store.type(u));
            std::sort(free_types.begin(), free_types.end());
            free_types.erase(std::unique(free_types.begin(), free_types.end()), free_types.end());
            free_types_ready = true;
        }
        return std::binary_search(free_types.begin(), free_types.end(), t);
    }
    mutable std::vector<uint32_t> free_types;  // free_store_holds()
    mutable bool free_types_ready = false;
    struct Pool {
        bool used = false;
        float time = 0.0f;
    };
    struct EtaCache {
        std::vector<float> base_a, base_b;
        std::vector<uint8_t> revealed;
        std::vector<float> dist;
        std::vector<int32_t> gb_level;
        bool ready = false;
        std::vector<Pool> pool_a, pool_b;
    } eta_cache;
    // A2k t02 (A2K_T02_RE_ANSWERS Q2(b)) [H]: P = AI_Combat_Power(T) x the hull fraction (0x396df0) of the chosen free
    // unit (`unit` = index into `units`; -1 = a produced unit, full hull).
    double power_eff(uint32_t r, int32_t unit) const {
        double p = static_cast<double>(w.power_of(recs[r].type));
        if (unit >= 0 && static_cast<size_t>(unit) < units.size()) p *= hull_fraction(units[static_cast<size_t>(unit)].h);
        return p;
    }
    double hull_fraction(ObjectHandle u) const {  // galactic_ai_hull_fraction on the store's health
        if (!w.types || !w.store.alive(u)) return 1.0;
        const uint32_t t = w.store.type(u);
        const auto& th = w.types->columns().tactical_health;
        return galactic_ai_hull_fraction(w.store.health(u), t < th.size() ? th[t] : 0.0f);
    }
    // The source planets of the production estimates (0x6639f0 / 0x664210 -> 0x665160 of the TARGET's reachability,
    // A2K_T02_RE_ANSWERS Q1 port change 3) [H]: the per-target list at the goal level; [port] a goal without a target
    // keeps the player-level flood (no target reachability object).
    // Production Setup C queue time (A2M_T04_RE_ANSWERS Q2.2 step 3) [H]: first solve (flag 0x140b3a524 = 1) the planet
    // production's current item remaining time 0x401ba0; re-solves the AIPlanetBuildQueue time 0x53bb20(q, 1, 0).
    // bkg3 b0103 (A2M_R2_RE_A §1.5, AI_GALACTIC_2 §2.3 corrected [H]): 0x401ba0 is the current item's remaining time plus
    // the build times of the rest of that queue; the head's remaining time is read from its timer at this frame [M: the
    // timer object's own getter], not BuildEntry::remaining (the value cached when the queue last advanced).
    float queue_time(PlanetIndex p, uint32_t q) const {
        if (!first_solve) return w.planet_queue_time(p, q);
        const auto queue = w.sim.queue_of(p, q);
        float t = 0.0f;
        for (size_t i = 0; i < queue.size(); ++i)
            t += i == 0 ? gal::econ::timer_remaining_seconds(queue[0].start, queue[0].duration, w.sim.frame())
                        : queue[i].build_time;
        return t;
    }
    const std::vector<PlanetIndex>& source_list() const {
        const int level = std::min(reach_level, 5);
        return has_target() ? pa.stage_list(tplanet(), level) : pa.source_planets(level);
    }

    // ---- ETA (0x6bfcf0 -> 0x6639f0, §2.1) [H; source list M] ----
    void recompute_eta() {
        sel_source.assign(sel_rec.size(), kInvalidPlanet);
        if (reach_level > 5) {
            eta = static_cast<float>(kInf);
            return;
        }
        const auto planets = w.sim.planets();
        // Source planets: the target reachability object's list for the level (0x665160, AI_GALACTIC_3 §8), cached 10 s.
        const std::vector<PlanetIndex>& list = source_list();
        if (!eta_cache.ready) {
            const size_t n = list.size();
            eta_cache.base_a.resize(n); eta_cache.base_b.resize(n);
            eta_cache.revealed.resize(n); eta_cache.dist.resize(n); eta_cache.gb_level.resize(n);
            const bool tgt = has_target();
            const Vec3 ta = tgt ? planets[static_cast<size_t>(target)].position : Vec3{};
            for (size_t k = 0; k < n; ++k) {
                const PlanetIndex pk = list[k];
                eta_cache.base_a[k] = first_solve ? w.production_queue_time(pk, 0) : w.planet_queue_time(pk, 0);
                eta_cache.base_b[k] = first_solve ? w.production_queue_time(pk, 1) : w.planet_queue_time(pk, 1);
                eta_cache.revealed[k] = w.sim.is_planet_revealed(pk) ? uint8_t{1} : uint8_t{0};
                eta_cache.gb_level[k] = w.sim.ground_base_level(pk);
                if (tgt) {
                    const Vec3 b = planets[pk].position;
                    const float dx = ta.x - b.x, dy = ta.y - b.y, dz = ta.z - b.z;
                    eta_cache.dist[k] = std::sqrt(dx * dx + dy * dy + dz * dz);
                } else eta_cache.dist[k] = 0.0f;
            }
            eta_cache.ready = true;
        }
        eta_cache.pool_a.resize(list.size()); eta_cache.pool_b.resize(list.size());
        for (size_t k = 0; k < list.size(); ++k) { eta_cache.pool_a[k] = {false, eta_cache.base_a[k]}; eta_cache.pool_b[k] = {false, eta_cache.base_b[k]}; }
        std::vector<Pool>& pool_a = eta_cache.pool_a;
        std::vector<Pool>& pool_b = eta_cache.pool_b;
        float structure_sum = 0.0f;
        const gal::FactionRules* fr = nullptr;
        const uint32_t fi = w.sim.players()[static_cast<size_t>(player)].faction;
        if (fi < w.sim.rules().factions.size()) fr = &w.sim.rules().factions[fi];
        for (size_t i = 0; i < sel_rec.size(); ++i) {
            if (sel_unit[i] >= 0) continue;  // free-store entries are nulled
            const uint32_t t = recs[sel_rec[i]].type;
            const gal::TypeInfo* x = ti(t);
            if (!x) continue;
            const bool queue_a = x->build_cost > 0 && w.sim.queue_kind(t) == gal::kGroundQueue;  // A2 galactic: queue_kind
            sel_queue[i] = queue_a ? 0 : 1;
            std::vector<Pool>& pool = queue_a ? pool_a : pool_b;
            if (is_structure(t)) {
                // a2m r2 (A2M_R2_RE_A §1.5) [H]: the build time is taken at list[0] (the target whenever the player holds
                // it: the flood starts there); when list[0] is the target its pool entry is also marked used, so the
                // structure's ETA includes the target queue's wait (the accept test 0 < AllowedTime < ETA then sees it).
                const PlanetIndex at = list.empty() ? tplanet() : list[0];
                const float bt = w.btime_at(player, t, at);
                sel_source[i] = tplanet();
                sel_btime[i] = bt;
                structure_sum += bt;
                if (!list.empty() && list[0] == tplanet()) {
                    pool[0].used = true;
                    pool[0].time += bt;
                }
                continue;
            }
            const gal::TypeInfo* tx = ti(w.travel_type_of(t));  // a company travels as its transport (SG 1.7)
            float speed = tx ? tx->hyperspace_speed : x->hyperspace_speed;
            // x the fleet speed multiplier M (STRATEGIC_GAPS §2.1), as the fleet's departure speed.
            const float fspeed = (fr ? fr->hyperspace_speed_factor : 1.0f) * w.sim.fleet_speed_multiplier();
            const float denom = speed * fspeed * static_cast<float>(kAiFps);
            const bool add_travel = has_target() && speed > 0.0f;
            int32_t best = -1;
            float best_c = 0.0f;
            float best_bt = 0.0f;
            const auto try_src = [&](size_t k, float bt) {
                const gal::PlanetState& ps = planets[list[k]];
                float c = pool[k].time + (add_travel ? eta_cache.dist[k] / denom : 0.0f);
                const int32_t base = x->required_ground_base == 0 ? ps.starbase_level : eta_cache.gb_level[k];
                const int32_t req = x->required_ground_base == 0 ? x->required_star_base : x->required_ground_base;
                c *= 1.0f + static_cast<float>(base - req) * kLevelFactorK;
                if (best < 0 || c < best_c) {
                    best = static_cast<int32_t>(k);
                    best_c = c;
                    best_bt = bt;
                }
            };
            const PpRec& rec = recs[sel_rec[i]];
            if (rec.buildable_sources_ready) {
                for (const auto [si, bt] : rec.buildable_sources) try_src(static_cast<size_t>(si), bt);
            } else {
                for (size_t k = 0; k < list.size(); ++k)
                    if (eta_cache.revealed[k] && w.can_build_at(player, t, list[k])) try_src(k, 0.0f);
            }
            if (best < 0) continue;
            const PlanetIndex p = list[static_cast<size_t>(best)];
            const float bt = rec.buildable_sources_ready ? best_bt : w.btime_at(player, t, p);
            pool[static_cast<size_t>(best)].used = true;
            pool[static_cast<size_t>(best)].time += bt;
            sel_source[i] = p;
            sel_btime[i] = bt;
        }
        float e = structure_sum;
        for (const Pool& p : pool_a)
            if (p.used) e = std::max(e, p.time);
        for (const Pool& p : pool_b)
            if (p.used) e = std::max(e, p.time);
        eta = e;
    }

    // ---- contrast helpers (0x6c5de0 / 0x72ac70 / 0x6c4b20) ----
    // 0x5f1f90 (ContrastTable::ai_weight) x the terrain factor 0x5f22c0 when PP+0x19C != -1 (§6.3). The commit 0x6bf840
    // applies the terrain factor to ground rows only (A2K_T02_RE_ANSWERS Q2(b)) [H]: it passes ground_row = false for a
    // space row. The score pairs (Setup C 0x72aad0) keep the factor on every row [M: not re-read].
    float weight(uint32_t t, int32_t row, bool ground_row = true) const {
        if (!w.cfg.contrast || row < 0) return 0.0f;
        const size_t nrows = w.cfg.contrast->size(), ridx = static_cast<size_t>(row), ntypes = w.sim.rules().types.size();
        if (ridx >= nrows) return 0.0f;
        float c = 0.0f;
        if (t < ntypes) {
            auto& sc = w.pp_scratch;
            if (sc.contrast_rows != nrows || sc.contrast_ready.size() != ntypes) {
                sc.contrast_rows = nrows;
                sc.contrast_ready.assign(ntypes, 0);
                sc.contrast_weights.assign(ntypes * nrows, 0.0f);
            }
            if (!sc.contrast_ready[t]) {
                const std::string_view name = w.type_name_view(t);
                const uint64_t mask = w.mask_of(t);
                for (size_t j = 0; j < nrows; ++j)
                    sc.contrast_weights[static_cast<size_t>(t) * nrows + j] = w.cfg.contrast->ai_weight(j, name, mask);
                sc.contrast_ready[t] = 1;
            }
            c = sc.contrast_weights[static_cast<size_t>(t) * nrows + ridx];
        } else {
            c = w.cfg.contrast->ai_weight(ridx, w.type_name_view(t), w.mask_of(t));
        }
        return terrain < 0 || !ground_row ? c : static_cast<float>(static_cast<double>(c) * effectiveness(t));
    }
    bool layer_satisfied(bool space) const {  // 0x72ac70, in float (AI_GALACTIC_TOKENS §9.8 item 4)
        return galactic_contrast_layer_satisfied(entries, remaining, space, tolerance);
    }
    void recompute_remaining() {
        remaining.resize(entries.size());
        for (size_t e = 0; e < entries.size(); ++e) remaining[e] = entries[e].target;
        for (size_t i = 0; i < sel_rec.size(); ++i) {
            const PpRec& r = recs[sel_rec[i]];
            const double P = power_eff(sel_rec[i], sel_unit[i]);
            // 0x6bf840: the selection's weighted contribution against its chosen entry only, and its raw power against
            // the untyped total of its layer [H].
            const int32_t e = sel_entry[i];
            if (e >= 2 && static_cast<size_t>(e) < entries.size()) {
                const ContrastEntry& ce = entries[static_cast<size_t>(e)];
                remaining[static_cast<size_t>(e)] -= static_cast<double>(weight(r.type, ce.row, !ce.space)) * P;
            }
            if (entries.size() > 1) {
                if (r.space) remaining[total_entry(true)] -= P;
                if (r.ground) remaining[total_entry(false)] -= P;
            }
        }
        main_met = (!layer_active_space || layer_satisfied(true)) && (!layer_active_ground || layer_satisfied(false));
        // 0x140b3a529 (AI_GALACTIC_TOKENS §9.10 [H]): galactic has no escort list (Setup A empties it, 0x525 = 0), so the
        // escort test of an empty remaining list passes: 1 after Setup C and every commit recompute of a targeted,
        // non-IgnoreTarget solve (the only solves that reach this), whatever the main contrast.
        escort_met = galactic_escort_met(def.ignore_target);
    }

    // RequiredCategories masks
    std::vector<uint64_t> required_masks() const {
        std::vector<uint64_t> out;
        for (const std::string& r : def.required_categories) {
            uint64_t m = 0;
            for (const std::string& n : ai_split(r, "|")) m |= w.category_bit(n);
            out.push_back(m);
        }
        return out;
    }
};

// ---------------------------------------------------------------- marshallers

class FreeStoreM final : public PpMarshaller {
public:
    explicit FreeStoreM(GalPp& p) : p_(p) {}
    // 0x7287a0 [H] (A2K_T02_RE_ANSWERS Q2(c), A2K_T08_RE_ANSWERS Q3.1 / Q3.5). Stages: per TF the target's reachability
    // slot 6 at the goal Reachability with the RequireUniqueStage / RequireMatchingStage lists (PlayerAi::setup_stage; no
    // result -> the target; IgnoreTarget is not read). Units (galactic branch, goal with a target):
    //   * a hidden unit (0x3a9760, GalacticSim::hidden) keeps key 0 and stays eligible;
    //   * else the unit's planet must be revealed (Is_Planet_Revealed 0x3fa420), else the unit is dropped;
    //   * per stage c = stage_cost (0 at the stage; else the AI all-pairs path unit planet -> stage when every planet
    //     after the start has node cost 0, c = (low 16 bits of the hop-weight sum) / 10; else none);
    //   * key = (sum of finite c^2 + sum of 2-D distance^2 unit -> stage) / TFs when any c was finite; a unit with no
    //     finite c is dropped.
    // a2l t03 (A2L_T03_RE_ANSWERS Q4):
    //   * health [H]: a candidate whose hull fraction (0x396470) is below GameConstants Health_Low_Percent_Threshold is
    //     dropped. The test runs for candidates with PP +0x104 == 0 or entry +0x30 == 0, i.e. every candidate left by
    //     the reservation test above. [port] the galactic store keeps no hardpoint health, so the min with 0x396070 is
    //     the hull fraction itself;
    //   * the "engaged" clauses (dogfight cell, special-weapon recharge) are tactical state and pass for every galactic
    //     unit [M]; not modelled.
    // a2m t05 (A2M_T04_RE_ANSWERS Q1, health section) [H order]: reservation -> health -> stage key -> exclusions.
    //   * health = the hull fraction alone, clamped to [0, 1]: retail takes min(hull, destroyable-hardpoint fraction)
    //     only for a type with Should_Be_Destroyed_When_All_Hardpoints_Destroyed and a destroyable hardpoint; the
    //     galactic store keeps no hardpoint health [M, open item 2];
    //   * the planet is needed only for the stage key (a goal target and a unit that is not hidden); a unit in a moving
    //     fleet takes FleetDataPack +0x50 = the move's FINAL destination (FleetState::path.back()) [H], for the reach row
    //     and the revealed test. [port] the distance term uses the fleet's position: retail reads the unit object's own
    //     +0x78 / +0x7c, which the fleet move does not update [M; stale value L, open item 1];
    //   * the running maximum is raised before the exclusions [H];
    //   * the garrison / limbo / hero-clash / lock / build-pad exclusions are written only by tactical code and never
    //     fire for a galactic unit [M, open item 4]: a unit in a moving fleet is kept. INDIGENOUS_UNIT types never
    //     reach the galactic free store [port].
    void setup_a() override {
        p_.stages.assign(p_.def.task_forces.size(), p_.tplanet());
        if (p_.has_target()) {
            const int level = static_cast<int>(p_.w.defs.goals[p_.goal_type].reachability);
            std::vector<PlanetIndex> chosen;
            for (size_t tf = 0; tf < p_.stages.size(); ++tf) {
                p_.stages[tf] = p_.pa.setup_stage(p_.tplanet(), level, p_.def.task_forces[tf], chosen);
                chosen.push_back(p_.stages[tf]);
            }
        }
        if (!(p_.def.allow_free_store_units && !p_.def.magic_plan)) return;
        const auto& planets = p_.w.sim.planets();
        const float health_floor = p_.w.sim.rules().constants.health_low_percent_threshold;
        const int path_level = p_.has_target() && p_.w.defs.goals[p_.goal_type].reachability == Reachability::SingleHopDisconnected ? 4 : 3;
        for (const ObjectHandle u : p_.free_units()) {
            const objects::ObjectId id = p_.w.store.id(u);
            // A candidate needs PP+0x104 == 0 (the first solve) or +0x30 == 0 (A1_READINGS §28.5).
            if (!p_.first_solve && p_.w.unit_reserved.count(id) != 0) continue;
            if (static_cast<float>(std::min(p_.hull_fraction(u), 1.0)) < health_floor) continue;  // Health_Low_Percent_Threshold
            const gal::TypeInfo* x = p_.ti(p_.w.store.type(u));
            if (!x || structure_kind(x->kind)) continue;
            FsUnit f;
            f.h = u;
            f.type = p_.w.store.type(u);
            if (p_.has_target() && !p_.w.sim.hidden(u)) {
                PlanetIndex at = p_.w.planet_of_unit(u);
                Vec3 pos = at != kInvalidPlanet ? planets[at].position : Vec3{};
                if (at == kInvalidPlanet) {  // in transit: FleetDataPack +0x50, the move's final destination [H]
                    const uint32_t fl = p_.w.fleet_of_unit(u);
                    if (fl == gal::kNoFleet || !p_.w.sim.fleets()[fl].moving) continue;
                    const gal::FleetState& fs = p_.w.sim.fleets()[fl];
                    at = fs.path.empty() ? fs.to : fs.path.back();
                    pos = fs.position;
                    if (!p_.w.valid_planet(at)) continue;
                }
                if (!p_.w.sim.is_planet_revealed(at)) continue;
                double sum = 0.0;
                bool finite = false;
                for (const PlanetIndex st : p_.stages) {
                    if (st == kInvalidPlanet) continue;
                    const double c = stage_cost(at, st, path_level);
                    if (c >= 0.0) {
                        sum += c * c;
                        finite = true;
                    }
                    const double dx = static_cast<double>(pos.x) - planets[st].position.x;
                    const double dy = static_cast<double>(pos.y) - planets[st].position.y;
                    sum += dx * dx + dy * dy;
                }
                if (!finite) continue;  // galactic: no finite stage cost -> not eligible
                f.key = sum / static_cast<double>(p_.stages.size());
            }
            p_.max_key = std::max(p_.max_key, f.key);
            p_.units.push_back(f);
        }
    }
    void setup_c() override {  // CSR index of eligible free units per PpRec (ascending unit order)
        p_.fs_by_rec.clear();
        if (p_.units.empty() || p_.recs.empty()) return;
        const auto& map = p_.w.pp_scratch.type_to_rec;
        std::vector<uint32_t> counts(p_.recs.size(), 0);
        uint32_t total = 0;
        for (const FsUnit& f : p_.units)
            if (f.type < map.size() && map[f.type] != gal::kNoIndex) { ++counts[map[f.type]]; ++total; }
        if (total == 0) return;
        uint32_t off = 0;
        for (size_t i = 0; i < p_.recs.size(); ++i) {
            p_.recs[i].fs_begin = off;
            p_.recs[i].fs_end = (off += counts[i]);
            counts[i] = p_.recs[i].fs_begin;
        }
        p_.fs_by_rec.resize(total);
        for (uint32_t u = 0; u < static_cast<uint32_t>(p_.units.size()); ++u)
            if (const uint32_t ty = p_.units[u].type; ty < map.size() && map[ty] != gal::kNoIndex)
                p_.fs_by_rec[counts[map[ty]]++] = u;
    }
    // Stage reachability slot 7 (0x663810, A2L_T03_RE_ANSWERS Q1.2) from the unit's planet at level 3, or 4 for a
    // Reachability-4 goal (Q4.3; level 4 does not count the final hop): 0 at the stage; else ai_reach_path_cost on the
    // player's all-pairs path (threshold 1e-4); -1 = none (1e18).
    double stage_cost(PlanetIndex from, PlanetIndex stage, int level) const {
        if (from == stage) return 0.0;
        const AiPathFinder* f = p_.w.ensure_path_finder(p_.player);  // 0x690f10 on the player's matrix (lazy 0x524c10)
        if (!f || !f->created()) return -1.0;
        auto& sc = p_.w.pp_scratch;
        const uint32_t runs = f->recomputes();
        if (sc.stage_player != p_.player || sc.stage_path_runs != runs) {
            sc.stage_cost.clear();
            sc.stage_player = p_.player; sc.stage_path_runs = runs;
        }
        const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(level)) << 32) | (static_cast<uint64_t>(stage) << 16) | from;
        if (const auto it = sc.stage_cost.find(key); it != sc.stage_cost.end()) return it->second;
        path_buf_.clear(); wts_buf_.clear();
        f->get_path(from, stage, path_buf_, &wts_buf_);
        double res = -1.0;
        if (path_buf_.size() >= 2) {
            const double c = ai_reach_path_cost(wts_buf_, path_buf_.size(), level, p_.w.sim.rules().constants.threat_reachability_tolerance);
            res = c >= kReachNone ? -1.0 : c;
        }
        sc.stage_cost.emplace(key, res);
        return res;
    }
    float score(uint32_t i) override {  // 0x728560 [H]
        PpRec& r = p_.recs[i];
        if (!(p_.hero(r.type) || (p_.def.allow_free_store_units && !p_.def.magic_plan))) return 0.0f;
        if (r.free_unit >= 0) return 1.0f;
        int32_t best = -1;
        float best_s = 0.0f;
        for (uint32_t k = r.fs_begin; k < r.fs_end; ++k) {
            const uint32_t u = p_.fs_by_rec[k];
            const FsUnit& f = p_.units[u];
            if (f.consumed) continue;
            const float s = (p_.max_key != 0.0 ? static_cast<float>(1.0 - f.key / p_.max_key) : 0.0f) + 2.0f;  // +2 galactic
            if (best < 0 || s > best_s) {
                best = static_cast<int32_t>(u);
                best_s = s;
            }
        }
        if (best < 0) return 0.0f;
        r.free_unit = best;
        return best_s;
    }
    void commit(uint32_t i) override {  // 0x728fd0 [H]
        PpRec& r = p_.recs[i];
        if (r.free_unit < 0) { p_.sel_unit.back() = -1; return; }
        p_.sel_unit.back() = r.free_unit;
        p_.units[static_cast<size_t>(r.free_unit)].consumed = true;
        p_.net -= p_.w.cost_none(r.type);
        r.free_unit = -1;
    }

private:
    GalPp& p_;
    mutable std::vector<PlanetIndex> path_buf_;
    mutable std::vector<uint32_t> wts_buf_;
};

class BudgetM final : public PpMarshaller {
public:
    explicit BudgetM(GalPp& p) : p_(p) {}
    void setup_a() override { p_.gross = p_.net = p_.def.additional_cost; }  // 0x7284d0
    float score(uint32_t i) override {  // 0x728330 [H]
        const PpRec& r = p_.recs[i];
        if (r.free_unit >= 0 || p_.def.magic_plan) return 0.0f;
        float c = 0.0f, available = 0.0f;
        if (p_.eta == 0.0f) {
            float t = 0.0f;
            // A2K_T01_BUILD_COST_RE 3.1 [H] (AI_GALACTIC_2 1.4 corrected): no target, or an ordinary unit (none of
            // 0x60 / 0x5F / 0x5C / 0x5B) -> the base price and half the base time; only a structure type with a target
            // uses the target planet's price and time.
            if (!p_.has_target() || !p_.is_structure(r.type)) {
                t = 0.5f * p_.w.btime_none(r.type);
                c = p_.w.cost_none(r.type);
            } else {
                c = p_.w.cost_at(p_.player, r.type, p_.tplanet());
                t = p_.w.btime_at(p_.player, r.type, p_.tplanet());
            }
            if (p_.time_limit >= 0.0f && p_.time_limit <= t) t = p_.time_limit;
            available = p_.money + t * p_.rate;
        } else {
            available = p_.money;
            c = p_.w.cost_none(r.type);
        }
        return available < c + p_.net ? kVeto : 0.0f;
    }
    void commit(uint32_t i) override {  // 0x7284f0
        if (p_.def.magic_plan) return;
        const float c = p_.w.cost_none(p_.recs[i].type);
        p_.gross += c;
        p_.net += c;
    }
    void finalize(bool& success) override {  // 0x728310
        if (p_.gross < p_.def.minimum_cost + p_.def.additional_cost) success = false;
    }

private:
    GalPp& p_;
};

// 0x729550 (Setup B of the Plan marshaller) [H]: each type of the slot's team expansion; the generic orbital structure is
// replaced by the planet-specific variant 0x3f8fd0 on the goal's target planet.
template <class F>
void GalPp::pp_team_candidates(size_t si, F&& add) {
    const PpSlot& s = slots[si];
    for (uint32_t t : w.team_type_list(plan, s.tf, s.team)) {
        // Behaviour 0x5C DUMMY_STAR_BASE (STRATEGIC_GAPS §1.2) = the StarBase kind here [M]; a 0x5B
        // DUMMY_GROUND_BASE variant (0x3f8c40) is not modelled [port: no team names one].
        const bool generic = is_orbital_structure(t);
        if (generic) {
            // Replaced by the planet-specific variant 0x3f8fd0 on the goal's target planet (IgnoreTarget plans
            // too); every generic entry maps to the same type and dedupes through ensure_rec (A2M_R3_RE_A §1.2)
            // [H]. No replacement -> the generic expansion itself stays a candidate (A2M_R3_RE_A §1.3) and
            // Production Setup C vetoes it when 0x2804d0 refuses it (wrong faction: step 2; level: step 20).
            const uint32_t rep = has_target() ? w.next_starbase_type(tplanet()) : gal::kNoIndex;
            if (rep != gal::kNoIndex) t = rep;
        }
        if (!(affiliated(t) || generic || free_store_holds(t))) continue;
        add(t);
    }
}

using TechTreeM = TechTreeMarshaller<GalPp>;  // 0x729190, shared with tactical
using PlanM = PlanMarshaller<GalPp>;          // 0x72a3b0 .. 0x72a060, shared with tactical


class ProductionM final : public PpMarshaller {
public:
    explicit ProductionM(GalPp& p) : p_(p) {}
    bool permanent_veto() const override { return true; }
    void setup_c() override {  // 0x725c50 [H]
        if (p_.has_target()) {
            const PlanetIndex tp = p_.tplanet();
            target_slot_max_ = p_.w.ground_slot_max(tp);
            target_slots_used_ = p_.w.ground_slots_used(tp);
        }
        const std::vector<PlanetIndex>& src = p_.source_list();
        struct SrcInfo {
            uint16_t si;
            PlanetIndex planet;
            uint32_t planet_type;
            int32_t starbase_level, gb_level;
            bool starbase_ok;
        };
        std::vector<SrcInfo> src_info;
        src_info.reserve(src.size());
        const auto planets = p_.w.sim.planets();
        for (size_t si = 0; si < src.size(); ++si) {
            const PlanetIndex k = src[si];
            const gal::PlanetState& ps = planets[k];
            if (ps.owner != p_.player || !p_.w.sim.is_planet_revealed(k)) continue;
            src_info.push_back({static_cast<uint16_t>(si), k, ps.type, ps.starbase_level, p_.w.sim.ground_base_level(k),
                                ps.starbase_owner == gal::kNoPlayer || ps.starbase_owner == p_.player});
        }
        auto& sc = p_.w.pp_scratch;
        const int64_t fr = p_.w.sim.frame();
        const uint64_t ss = p_.w.store.stamp(), mg = p_.w.sim.galaxy_meta_gen();
        if (sc.prod_player != p_.player || sc.prod_frame != fr || sc.prod_stamp != ss || sc.prod_meta != mg) {
            sc.global_buildable.assign(p_.w.sim.rules().types.size(), 0);
            sc.build_at.clear();
            sc.prod_player = p_.player; sc.prod_frame = fr; sc.prod_stamp = ss; sc.prod_meta = mg;
        }
        auto build_time_if_ok = [&](uint32_t t, PlanetIndex pl) -> float {
            const uint64_t key = (static_cast<uint64_t>(t) << 16) | pl;
            if (const auto it = sc.build_at.find(key); it != sc.build_at.end()) return it->second;
            const float v = p_.w.can_build_at(p_.player, t, pl) ? p_.w.btime_at(p_.player, t, pl) : -1.0f;
            sc.build_at.emplace(key, v);
            return v;
        };
        for (PpRec& r : p_.recs) {
            const uint32_t t = r.type;
            r.prod_disabled = p_.w.sim.production_disabled(p_.player, t);
            if (!(p_.has_target() && p_.is_structure(t))) {
                r.buildable_sources.clear();
                r.buildable_sources_ready = true;
            if (r.type < sc.global_buildable.size()) {
                uint8_t& gb = sc.global_buildable[r.type];
                if (gb == 0) gb = p_.w.sim.type_globally_buildable(p_.player, t) ? 2 : 1;
                if (gb != 2) { r.prod_t = kInf; continue; }
            } else if (!p_.w.sim.type_globally_buildable(p_.player, t)) { r.prod_t = kInf; continue; }
                double sum = 0.0;
                int32_t n = 0;
                const gal::TypeInfo* tx = p_.ti(t);
                const bool space_ok = tx->required_star_base != 0 || (gal::is_star_base_type(*tx) && tx->base_level == 1);
                const uint32_t q = tx->build_cost >= 1 && p_.w.sim.queue_kind(t) == gal::kGroundQueue ? 0u : 1u;
                if (qtime_cache_[q].size() != src.size()) {
                    qtime_cache_[q].assign(src.size(), 0.0f);
                    qtime_ready_[q].assign(src.size(), 0);
                }
                for (const SrcInfo& s : src_info) {
                    if (tx->required_star_base > s.starbase_level || tx->required_ground_base > s.gb_level) continue;
                    if (space_ok && !s.starbase_ok) continue;
                    if (!tx->required_planets.empty() &&
                        std::find(tx->required_planets.begin(), tx->required_planets.end(), s.planet_type) == tx->required_planets.end())
                        continue;
                    const float bt = build_time_if_ok(t, s.planet);
                    if (bt < 0.0f) continue;
                    if (!qtime_ready_[q][s.si]) { qtime_cache_[q][s.si] = p_.queue_time(s.planet, q); qtime_ready_[q][s.si] = 1; }
                    r.buildable_sources.emplace_back(s.si, bt);
                    sum += static_cast<double>(bt) + static_cast<double>(qtime_cache_[q][s.si]);
                    ++n;
                }
                const double est = n > 0 ? sum / static_cast<double>(n) : kInf;
                r.prod_t = est >= kInf ? kInf : est - static_cast<double>(p_.w.btime_none(t));
            } else {
                r.prod_t = build_time_if_ok(t, p_.tplanet()) >= 0.0f ? -static_cast<double>(p_.w.btime_none(t)) : kInf;
            }
        }
        double n = 0.0, sum = 0.0, m = 0.0, M = 0.0;
        bool first = true;
        for (const PpRec& r : p_.recs) {
            if (r.prod_t >= kInf) continue;
            n += 1.0; sum += r.prod_t;
            m = first ? r.prod_t : std::min(m, r.prod_t); M = first ? r.prod_t : std::max(M, r.prod_t);
            first = false;
        }
        double spread = 0.0, avg_norm = 0.0, k = 0.0;
        if (M > 0.0 && n > 0.0) {
            spread = M - m;
            if (std::fabs(spread) < 1e-4) spread = 0.0;
            if (spread != 0.0) avg_norm = (sum / n - m) / spread;
            k = std::min(spread / 120.0, 2.0);
        }
        for (PpRec& r : p_.recs)
            r.prod_score = spread == 0.0 ? 0.0f
                                         : static_cast<float>(std::clamp(-((r.prod_t - m) / spread - avg_norm) * k / 2.0, -0.5, 0.5));
    }
    float score(uint32_t i) override {  // 0x726010 [H]
        PpRec& r = p_.recs[i];
        if (r.free_unit >= 0) return 0.5f;
        if (p_.is_ground_structure(r.type)) {
            if (!p_.has_target()) return kVeto;
            const PlanetIndex tp = p_.tplanet();
            const gal::PlanetState& ps = p_.w.sim.planets()[tp];
            if (!p_.w.sim.surface_accessible(tp)) return kVeto;  // 0x375220
            // Per-planet cap (type +0x87C Build_Max_Instances_Per_Planet, when >= 0): the instances on the planet
            // (0x3f94f0) [H].
            if (const gal::TypeInfo* x = p_.ti(r.type); x && x->max_instances_per_planet >= 0) {
                int32_t here = 0;
                for (const ObjectHandle s : ps.structures)
                    here += p_.w.store.alive(s) && p_.w.store.type(s) == r.type ? 1 : 0;
                if (here >= x->max_instances_per_planet) return kVeto;
            }
            // Used ground slots 0x3f8af0 + this PP's queued ground structures (0x140b3a534) < the slot max 0x372740
            // (Special_Structures_Land; galactic_slots.hpp) [H].
            if (target_slot_max_ >= 0 && target_slots_used_ + p_.ground_queued >= target_slot_max_) return kVeto;
        } else if (p_.is_orbital_structure(r.type)) {
            if (!p_.has_target()) return kVeto;
            const gal::PlanetState& ps = p_.w.sim.planets()[static_cast<size_t>(p_.target)];
            const auto& ms = p_.w.sim.map().planets.max_space_base;
            const int32_t slots = static_cast<size_t>(p_.target) < ms.size() && ms[static_cast<size_t>(p_.target)] >= 0
                                      ? ms[static_cast<size_t>(p_.target)] : 5;  // 0x372760 [M]
            if (ps.starbase_level + p_.orbital_queued >= slots) return kVeto;
        }
        if (r.prod_disabled) return kVeto;
        if (!p_.def.magic_plan) {
            // [H] A2f t02 R1, confirmed by A2F_RE_READS §4 (0x725c50 / 0x726010): a produced candidate no source planet can
            // build (Setup C t = 1e18: no planet of the level's list passes 0x2804d0, or a structure 0x2804d0 refuses at the
            // target) is left out of the mean / min / max and Score returns the 1e18, a permanent veto (zero cost,
            // Build_Initially_Locked never unlocked, Required_Special_Structures missing).
            if (r.prod_t >= kInf) return kVeto;
            // AI_GALACTIC_3 §3.4-3.5 [H]: with AI_Uses_Galactic_Pop_Cap (off in shipped data) a unit whose pop exceeds
            // the remaining population is vetoed (permanent: Production erases it).
            if (p_.pop_cap && p_.pop_of(r.type) > p_.remaining_pop) r.prod_score = kVeto;
            return r.prod_score;
        }
        // MagicPlan (galactic): not spawnable -> veto; else one synced float in [0, 1] (0x5324d0). A vetoed candidate
        // draws nothing.
        const gal::TypeInfo* x = p_.ti(r.type);
        // Not spawnable (AI_GALACTIC_2 §1.4 list; AI_GALACTIC_3 §4.1; legacy docs/re/BKG1_RE_ANSWERS.md §2.1 rules a-k) [H]:
        // a non-hero with cost < 1, a transport, tech > 5 (a literal, 0x726238, MCX5_RE_ANSWERS Q1.8 [H]); structures
        // (0x5F / 0x60) are spawnable; flags +0x2A / +0x29 (company / squadron members), 0x375270 ("Super" category) and
        // generic 0x5C / 0x5B types (STRATEGIC_GAPS §1.2, §1.5) [H].
        if (!x || (!p_.hero(r.type) && x->build_cost < 1) || x->tech_level > 5) return kVeto;
        // The player's locks [H]: locked list 0x282550, and Build_Initially_Locked (+0xC1) without an unlock 0x282580
        // (GalacticSim::build_locked); the production-disabled list 0x282510 is tested above.
        if (p_.w.sim.build_locked(p_.player, r.type)) return kVeto;
        if (r.type < p_.w.tinfo.size()) {
            const GalacticAiTypeInfo& a = p_.w.tinfo[r.type];
            if (a.transport || a.transport_behavior || a.company_member || a.squadron_member || a.super_category || a.dummy_base)
                return kVeto;
            // gai1 t01, rule f (BKG1_RE_ANSWERS §2.1): a named hero (+0x13) with a space model (0x3729f0(T, 2) != null) is
            // never spawned, whether or not the player has one (not a presence test). It keeps the Falcon variants, which
            // inherit both from Millennium_Falcon, and every named space hero ship out of magic spawns.
            if (a.hero && a.space_model) return kVeto;
        }
        // gai1 t01, rule j: a Required_Planets (+0xF60) or Required_Orbiting_Units (+0xF80) list.
        if (!x->required_planets.empty() || !x->required_orbiting_units.empty()) return kVeto;
        // gai1 t01, rule k: no Hyperspace (+0x24; a squadron's is its last member's), no Company_Units (+0x960) and not a
        // ground / orbital structure.
        const int8_t sq_hs = r.type < p_.w.tinfo.size() ? p_.w.tinfo[r.type].squadron_hyperspace : int8_t{-1};
        const bool hyperspace = sq_hs >= 0 ? sq_hs == 1 : x->hyperspace;
        if (!hyperspace && x->company_units.empty() && !p_.is_structure(r.type)) return kVeto;
        return p_.w.rng.synced().inline_unit_float();
    }
    void commit(uint32_t i) override {  // 0x726390
        const PpRec& r = p_.recs[i];
        if (p_.sel_unit.back() >= 0) return;
        if (p_.pop_cap) {  // remaining pop -= pop(T) for a produced unit (§1.4 Commit 0x726390)
            p_.remaining_pop -= p_.pop_of(r.type);
            p_.committed_pop += p_.pop_of(r.type);
        }
        if (p_.is_ground_structure(r.type)) ++p_.ground_queued;
        if (p_.is_orbital_structure(r.type)) ++p_.orbital_queued;
    }

private:
    GalPp& p_;
    std::array<std::vector<float>, 2> qtime_cache_;
    std::array<std::vector<uint8_t>, 2> qtime_ready_;
    int32_t target_slot_max_ = -1;
    int32_t target_slots_used_ = 0;
};

// Hero marshaller (AI_GALACTIC_3 §2) [H]. Hero records need an AI script; their Commit's escort accumulation is
// dead code in the shipped binary (§2.4), so rec+0x40 stays 0 and a hero record never scores finite in a non-magic
// plan: it is vetoed (non-permanent) every iteration. Heroes therefore join plans only as plain units (every TF
// DenyHeroAttach, or no live script, so no record: A2M_R2_RE_B §3) or through MagicPlans with a team. [port] The record's Lua calls
// (PlayerObject, MinPlanAttachCost, MaxPlanAttachCost, Evaluate_Attack_Ability, Get_Escort_Ability_Weights) are not
// run: none of their values can change a score while rec+0x40 is 0, and the hero object scripts are not hosted.
class HeroM final : public PpMarshaller {
public:
    explicit HeroM(GalPp& p) : p_(p) {}
    void setup_b() override {  // 0x726410: extra hero candidates
        if (!(p_.any_hero_attach || p_.any_special)) return;
        for (const ObjectHandle u : p_.free_units()) {  // free-store heroes / special weapons
            const uint32_t t = p_.w.store.type(u);
            const uint32_t h = rep(t);
            if ((named(h) || special(h)) && allowed(h)) p_.ensure_rec(t);
        }
        // (pool entries: tactical only) commander teams: Field_Com_* (not space), Fleet_Com_* (not land) -> both in
        // galactic, each when affiliated with the player's faction.
        // [name-ok: retail type names in 0x726410 (strings 0x8ce5c8..0x8ce610), legacy docs/re/AI_GALACTIC_3.md setup B]
        if (p_.any_hero_attach)
            for (const char* n : {"Field_Com_Rebel_Team", "Field_Com_Empire_Team", "Fleet_Com_Rebel_Team", "Fleet_Com_Empire_Team"}) {
                const uint32_t t = p_.w.sim.rules().find_type(n);
                if (t != gal::kNoIndex && p_.affiliated(t)) p_.ensure_rec(t);
            }
    }
    void setup_c() override {  // 0x726710: which candidates are hero records
        for (PpRec& r : p_.recs) {
            r.is_hero = false;
            const uint32_t h = rep(r.type);
            if (!(named(h) || generic(h) || special(h))) continue;  // (+ behaviour 0x37: land mode only)
            if (!allowed(h)) continue;
            // A unit: the first eligible free-store unit of the type (galactic: no pool).
            const bool have_unit = r.fs_begin < r.fs_end;
            const ObjectHandle unit = have_unit ? p_.units[p_.fs_by_rec[r.fs_begin]].h : ObjectHandle{};
            // The script (A2M_R2_RE_B §3.1 step 4) [H]: the unit's LIVE object script (0x6c0020(u)'s +0x2D8; the port's
            // galactic unit is its own object [M]); without one, H's type-level instance, which exists only with
            // Execute_Script_On_Type. The Lua_Script tag alone does not make a record: a galactic object whose script
            // exits at its first galactic pump (Home_One, Sundered_Heart) is a plain unit (§3.2, [port] option 2).
            const GalacticAiTypeInfo* b = info(h);
            const bool script = (have_unit && p_.w.galactic_object_script_live(unit)) ||
                                (b && !b->lua_script.empty() && b->script_on_type);
            if (!script) continue;
            r.is_hero = true;
        }
    }
    float score(uint32_t i) override {  // 0x726f40
        const PpRec& r = p_.recs[i];
        if (!r.is_hero) return 0.0f;
        if (r.teams.empty() || !p_.def.magic_plan) {
            if (!allowed(rep(r.type))) return 0.0f;
            // (attached free unit -> 1e18; galactic units are never attached in the port.) rec+0x40 == 0 (§2.4): the
            // finite branch needs rec+0x40 > 0, so the record is vetoed.
            return kVeto;
        }
        // MagicPlan with a team, no free unit: one magic plan per hero.
        for (const uint32_t s : p_.sel_rec)
            if (p_.recs[s].type == r.type) return kVeto;
        for (const auto& [id, pi] : p_.w.plans) {
            if (pi.player != p_.player || pi.ended || pi.plan >= p_.w.library.plans.size() || !p_.w.library.plans[pi.plan].magic_plan) continue;
            for (const int32_t tf : pi.tfs) {
                const auto it = p_.w.tfs.find(tf);
                if (it == p_.w.tfs.end()) continue;
                for (const ObjectHandle u : it->second.units)
                    if (p_.w.store.alive(u) && p_.w.store.type(u) == r.type) return kVeto;
                for (const uint32_t wt : it->second.wanted)
                    if (wt == r.type) return kVeto;
            }
        }
        return 0.0f;
    }

private:
    const GalacticAiTypeInfo* info(uint32_t t) const { return t < p_.w.tinfo.size() ? &p_.w.tinfo[t] : nullptr; }
    uint32_t rep(uint32_t t) const {  // 0x6c00c0
        const GalacticAiTypeInfo* x = info(t);
        return x && x->representative < p_.w.tinfo.size() ? x->representative : t;
    }
    bool named(uint32_t t) const { const auto* x = info(t); return x && x->hero; }
    bool generic(uint32_t t) const { const auto* x = info(t); return x && x->generic_hero; }
    bool special(uint32_t t) const { const auto* x = info(t); return x && x->special_weapon_space; }
    bool allowed(uint32_t h) const {  // §2.1 item 2
        return (p_.any_hero_attach || !(named(h) || generic(h))) && (p_.any_special || !special(h));
    }
    GalPp& p_;
};

// TerrainType marshaller 0x727c40 (AI_GALACTIC_3 §6.3) [H]: on a target planet, veto a type the planet type restricts
// (Planet_Restricted_Unit_Categories overlap or Planet_Restricted_Unit_Types); otherwise 0 with PP+0x19C = -1, else
// the terrain effectiveness (1.0 everywhere in shipped data).
class TerrainM final : public PpMarshaller {
public:
    explicit TerrainM(GalPp& p) : p_(p) {}
    void setup_c() override {
        if (!p_.has_target()) return;
        const PlanetIndex tp = p_.tplanet();
        for (PpRec& r : p_.recs) {
            if (p_.w.sim.planet_restricts(tp, r.type)) r.terrain_score = kVeto;
            else r.terrain_score = p_.terrain < 0 ? 0.0f : static_cast<float>(p_.effectiveness(r.type));
        }
    }
    float score(uint32_t i) override { return p_.recs[i].terrain_score; }

private:
    GalPp& p_;
};

class SurvivalM final : public PpMarshaller {
public:
    explicit SurvivalM(GalPp& p) : p_(p) {}
    void setup_c() override {
        for (PpRec& r : p_.recs)
            r.survival_score = static_cast<float>(p_.pa.ctx.learning.survival_ratio(p_.w.survival_key(r.type)));
    }
    float score(uint32_t i) override { return p_.recs[i].survival_score; }

private:
    GalPp& p_;
};

class ContrastM final : public PpMarshaller {
public:
    explicit ContrastM(GalPp& p) : p_(p) {}
    void setup_a() override {  // 0x72bee0 -> 0x6c5de0 [H]
        // 0x6c3080 at the solver start clears both flags (§9.10); they are first set by Setup C, so clearing them here,
        // before any Setup C runs, is the same.
        p_.main_met = p_.escort_met = false;
        p_.entries.clear();
        p_.tolerance = 0.0f;
        bool percent = false;
        for (const TaskForceDef& d : p_.def.task_forces) percent = percent || d.percent_based();
        if (percent)  // PP+0x3C: the money a percent TF may spend
            p_.pct_money = std::max(p_.def.minimum_cost + p_.def.additional_cost,
                                    p_.avail + std::max(p_.time_limit, 0.0f) * p_.rate);
        if (!p_.has_target() || p_.def.ignore_target) {
            p_.remaining.clear();
            return;
        }
        const int32_t f = p_.pa.ctx.learning.recent_plan_failures(p_.plan, p_.target, p_.w.now);
        const float fp = static_cast<float>(f) * p_.def.per_failure_contrast_adjust;
        p_.tolerance = 1.0f - (fp + p_.def.min_contrast_scale) / (fp + p_.def.max_contrast_scale);
        // Typed-row scale (§9.8 item 3): (double)Max + (double)(float)(f x PFCA), x the multiplier as double.
        const double scale = galactic_contrast_scale(p_.def.max_contrast_scale, fp, p_.pa.contrast_mult);
        // 0x5f1990 -> 0x5f2430 (galactic_ai_contrast_list): ground total, space total, typed ground rows, typed space rows.
        std::vector<uint64_t> masks;
        const size_t rows = p_.w.cfg.contrast ? p_.w.cfg.contrast->size() : 0;
        for (size_t j = 0; j < rows; ++j) masks.push_back(p_.w.cfg.contrast->rows[j].enemy_mask);
        // q6 t18 (§9.6 / §9.9): the leaf part through the AI's perception leaf cache, shared with the equations.
        p_.entries = galactic_ai_contrast_list(p_.w.sim, p_.w.tinfo, static_cast<PlanetIndex>(p_.target), p_.player, masks, scale,
                                               p_.w.cat_enum, &p_.w.res);
        p_.remaining.resize(p_.entries.size());
        for (size_t e = 0; e < p_.entries.size(); ++e) p_.remaining[e] = p_.entries[e].target;
    }
    void setup_c() override {  // 0x72aad0 [H]
        if (p_.def.ignore_target) return;  // skipped: both flags stay 0 (§9.10)
        if (p_.entries.empty()) {
            // No target: both target lists are empty, so both 0x6bff00 tests pass (residual 0) and the commit recompute
            // returns early: 0x528 = 0x529 = 1 for the whole solve (§9.10). [No reader here: Score returns 0 without
            // entries and the placement skip rules are then both false.]
            p_.main_met = p_.escort_met = true;
            return;
        }
        for (PpRec& r : p_.recs) {
            for (const int32_t s : r.teams) {
                const bool esc = p_.tf_def(p_.slots[static_cast<size_t>(s)].tf).escort;
                r.escort = r.escort || esc;
                r.non_escort = r.non_escort || !esc;
            }
            r.pairs.clear();
            for (size_t e = 2; e < p_.entries.size(); ++e) {
                if (!(p_.remaining[e] > 0.0)) continue;
                const float wgt = p_.weight(r.type, p_.entries[e].row);
                r.pairs.emplace_back(static_cast<int32_t>(e), wgt);
                if (wgt > 0.0f) {
                    if (p_.entries[e].space) p_.layer_active_space = true;
                    else p_.layer_active_ground = true;
                }
            }
        }
        p_.recompute_remaining();
    }
    float score(uint32_t i) override {  // 0x72b940 [H]
        PpRec& r = p_.recs[i];
        if (p_.def.ignore_target) return p_.w.rng.synced().inline_range_float(0.0f, p_.w.power_of(r.type) / 500.0f);
        if (r.is_hero || p_.entries.empty()) return 0.0f;
        double v = -1.0;
        r.contrast_entry = -1;
        const double P = p_.power_eff(i, r.free_unit);
        const bool free = r.free_unit >= 0;
        // 0x72b6a0: no pair counts when P <= 0; a pair counts only with w > 0 and R > 0, and a free unit then skips
        // the tolerance / pop-cap test. The main list is scored only for a candidate with a non-escort team (rec+0xB0), the
        // escort list only with 0x525 (never in galactic): an escort-only candidate keeps v <= 0 (§9.10).
        for (const auto& [e, wgt] : r.pairs) {
            if (!r.non_escort) break;
            const auto ei = static_cast<size_t>(e);
            const double R = p_.remaining[ei];
            if (!(P > 0.0 && wgt > 0.0f && R > 0.0)) continue;
            if (!(free || (p_.entries[ei].target * static_cast<double>(p_.tolerance) < R && p_.pop_allows(r.type)))) continue;
            const double s = pp_contrast_pair_score(R, wgt, P);  // 0x72b6a0, shared with tactical
            if (s > v) {
                v = s;
                r.contrast_entry = e;
            }
        }
        if (v > 0.0) return static_cast<float>(v);
        // The gate (AI_GALACTIC_TOKENS §9.8 item 2): the plan-wide flag 0x140b3a528 (every active layer satisfied) with the
        // candidate's non-escort team +0xB0, or 0x140b3a529 with +0xB1; not the candidate's own layers.
        if (!galactic_contrast_gate(p_.main_met, p_.escort_met, r.non_escort, r.escort)) return kVeto;
        if (p_.def.minimum_cost + p_.def.additional_cost > p_.gross) return 0.0f;
        // An untyped total of a layer this candidate covers is still short (§9.8 item 1): the totals by their layer byte.
        // Only through the main list (0x528 && rec+0xB0, §9.10); the escort-list check needs 0x525 (never in galactic).
        if (p_.main_met && r.non_escort && galactic_contrast_total_open(p_.entries, p_.remaining, r.space, r.ground)) return 0.0f;
        if (pp_contrast_still_needed(p_, r, p_.w.mask_of(r.type))) return 0.0f;  // shared with tactical
        return kVeto;  // what normally ends the solve
    }
    void commit(uint32_t) override {  // 0x72bf80 -> 0x6c4b20 [H]
        if (p_.def.ignore_target || p_.entries.empty()) return;
        p_.recompute_remaining();
    }
    void finalize(bool& success) override {  // 0x72af80 [H]
        if (p_.def.ignore_target || p_.entries.empty()) return;
        for (const bool space : {true, false}) {
            if (!(space ? p_.layer_active_space : p_.layer_active_ground)) continue;
            const size_t e = total_entry(space);
            if (p_.entries[e].target > 0.0 && p_.remaining[e] / p_.entries[e].target > static_cast<double>(p_.tolerance)) success = false;
            if (!p_.layer_satisfied(space)) success = false;
        }
    }

private:
    GalPp& p_;
};

}  // namespace

// ================================================================ Impl: team expansion, solve, reservations

// Team spec lhs (0x66fcc0, §1.3) [H]: a category mask when every name is a GameObjectCategoryType name (types in
// type order: flags +0x67 / +0x29 / +0x21 clear, no behaviour 0x5C / 0x5B, mask overlap, the TF unit filter); else a
// '|' list of type names. Excluded types (-Name) are removed.
const std::vector<uint32_t>& GalacticAiWorld::Impl::team_type_list(uint32_t plan, uint32_t tf, uint32_t team) {
    const auto key = std::make_tuple(plan, tf, team);
    const auto it = team_types.find(key);
    if (it != team_types.end()) return it->second;
    const TaskForceDef& d = library.plans[plan].task_forces[tf];
    const TeamDef& t = d.teams[team];
    const auto& rules = sim.rules();
    std::vector<uint32_t> out;
    uint64_t mask = 0;
    bool is_mask = !t.names.empty();
    for (const std::string& n : t.names) {
        const uint64_t b = category_bit(n);
        if (b == 0 && !ai_iequal(n, "None")) is_mask = false;
        mask |= b;
    }
    uint64_t filter = 0;
    for (const std::string& n : d.masks) filter |= category_bit(n);
    if (is_mask) {
        for (size_t ty = 0; ty < rules.types.size(); ++ty) {
            const gal::TypeInfo& x = rules.types[ty];
            const bool unit_like = x.kind == gal::UnitKind::SpaceUnit || x.kind == gal::UnitKind::Squadron ||
                                   x.kind == gal::UnitKind::GroundUnit || x.kind == gal::UnitKind::GroundStructure;
            const bool clone = ty < tinfo.size() && tinfo[ty].death_clone;
            // AI_GALACTIC_2 §1.3 + STRATEGIC_GAPS §1.2 [H]: flags +0x67 Create_Team, +0x29 squadron member, +0x21
            // Cinematic_Object_Only clear, and no behaviour 0x5C / 0x5B (DUMMY_STAR_BASE / DUMMY_GROUND_BASE).
            const bool flagged = ty < tinfo.size() && (tinfo[ty].create_team || tinfo[ty].squadron_member ||
                                                       tinfo[ty].cinematic_only || tinfo[ty].dummy_base);
            // [port] kept on top: the galactic unit kinds the port's sim produces, no IsDeathClone, no TRANSPORT
            // behaviour (a free-store transport is a company's carrier in the port, not a plan unit). The former
            // "cost > 0 unless a hero" rule (no such rule in §1.3) is gone since A2f t02: zero-cost types are listed as
            // in the original; the Production veto on Setup C t = 1e18 (R1) keeps a produced one out of the plan, a
            // free-store one may still join.
            const bool port_out = ty < tinfo.size() && tinfo[ty].transport_behavior;
            if (!unit_like || clone || flagged || port_out) continue;
            const uint64_t m = mask_of(static_cast<uint32_t>(ty));
            if ((mask & m) == 0) continue;
            if (filter != 0 && (filter & m) != filter) continue;
            out.push_back(static_cast<uint32_t>(ty));
        }
    } else {
        for (const std::string& n : t.names) {
            const uint32_t ty = rules.find_type(n);
            // flags +0x67 / +0x29 / +0x21 clear [H] (+ TRANSPORT behaviour [port], see above)
            if (ty == gal::kNoIndex || (ty < tinfo.size() && (tinfo[ty].create_team || tinfo[ty].squadron_member ||
                                                             tinfo[ty].cinematic_only || tinfo[ty].transport_behavior)))
                continue;
            if (std::find(out.begin(), out.end(), ty) == out.end()) out.push_back(ty);
        }
    }
    for (const std::string& x : d.excluded_types) {
        const uint32_t ty = rules.find_type(x);
        out.erase(std::remove(out.begin(), out.end(), ty), out.end());
    }
    return team_types.emplace(key, std::move(out)).first->second;
}

bool GalacticAiWorld::Impl::solve_potential_plan(PlayerAi& pa, uint32_t plan, uint32_t goal_type, int32_t target,
                                                 PotentialPlanRec& out, bool first_solve) {
    // Share an outer commit QueryScan when active, otherwise scope one across GalPp ctor + solver.
    const gal::GalacticSim::QueryScan scan(sim);
    const GalacticSimTokenResolver::SerialGuard res_serial(res);
    GalPp pp(*this, pa, plan, goal_type, target);
    pp.first_solve = first_solve;
    // Reset 0x6c3080: PP+0x30 = category available, +0x34 = its rate, +0x38 = +0x30.
    pp.avail = pa.ctx.budget.available(pp.category);
    pp.rate = pa.ctx.budget.rate(pp.category);
    pp.money = pp.avail;
    FreeStoreM fs(pp);
    BudgetM budget(pp);
    TechTreeM tech(pp);
    PlanM planm(pp);
    ProductionM prod(pp);
    HeroM hero(pp);
    TerrainM terrain(pp);
    ContrastM contrast(pp);
    SurvivalM survival(pp);
    PpMarshaller* ms[] = {&fs, &budget, &tech, &planm, &prod, &hero, &terrain, &contrast, &survival};  // §1.1 galactic order
    PpSolverIo io;
    io.candidate_count = [&pp] { return pp.recs.size(); };
    io.type_of = [&pp](uint32_t c) { return pp.recs[c].type; };
    io.on_select = [&pp](uint32_t c) {
        pp.sel_rec.push_back(c);
        pp.sel_unit.push_back(-1);
        pp.sel_slot.push_back(pp.recs[c].team_slot);
        pp.sel_entry.push_back(pp.recs[c].contrast_entry);
        pp.sel_source.push_back(kInvalidPlanet);
        pp.sel_queue.push_back(1);
        pp.sel_btime.push_back(0.0f);
    };
    io.after_commit = [&pp] {
        pp.recompute_eta();
        if (pp.eta > 0.0f) {
            float horizon = pp.eta;
            if (pp.time_limit >= 0.0f && pp.time_limit <= pp.eta) horizon = pp.time_limit;
            pp.money = horizon * pp.rate + pp.avail;
        }
    };
    static constexpr const char* kNames[] = {"FreeStore", "Budget", "TechTree", "Plan", "Production", "Hero", "TerrainType", "Contrast", "Survival"};
    size_t last_veto = 99;
    io.on_veto = [&last_veto](uint32_t, size_t m) { last_veto = m; };
    std::vector<uint32_t> selection;
    const bool ok = run_pp_solver(ms, io, selection, cfg.solver_max_picks);
    const PlanDefinition& def = library.plans[plan];
    if (!ok) {  // port diagnostics (never hashed; the Finalize checks are pure, so re-running them is free of effects)
        std::string failed;
        for (size_t k = 0; k < std::size(ms); ++k) {
            bool s = true;
            ms[k]->finalize(s);
            if (!s) failed += std::string(failed.empty() ? "" : "+") + kNames[k];
        }
        std::string why = "  pp " + def.name + ": fail " + failed + " (" + std::to_string(pp.recs.size()) + " candidates, " +
                          std::to_string(selection.size()) + " selected, last veto " + (last_veto < 9 ? kNames[last_veto] : "-") +
                          ", gross " + std::to_string(static_cast<int64_t>(pp.gross)) + ")";
        ++stats[why];
        return false;
    }
    out = PotentialPlanRec{};
    out.player = pa.player;
    out.plan = plan;
    out.goal_type = goal_type;
    out.target = target;
    out.gross = pp.gross;
    out.net = pp.net;
    out.eta = pp.eta;
    out.contrast_ok = true;
    out.pop = pp.committed_pop;
    for (size_t i = 0; i < pp.sel_rec.size(); ++i) {
        PpSelection s;
        s.type = pp.recs[pp.sel_rec[i]].type;
        if (pp.sel_unit[i] >= 0) s.unit = pp.units[static_cast<size_t>(pp.sel_unit[i])].h;
        const int32_t slot = pp.sel_slot[i];
        s.tf = slot >= 0 && static_cast<size_t>(slot) < pp.slots.size() ? static_cast<int32_t>(pp.slots[static_cast<size_t>(slot)].tf) : 0;
        s.source = pp.sel_source[i];
        s.queue = pp.sel_queue[i];
        s.btime = pp.sel_btime[i];
        if (s.unit) out.reserved_units.push_back(store.id(s.unit));  // PP+0x108
        out.sel.push_back(s);
    }
    return true;
}

// A free unit also needs to be in a fleet or on a planet before it can be reserved.
bool GalacticAiWorld::Impl::on_free_store(int32_t player, objects::ObjectId id) const {
    const ObjectHandle u = store.find(id);
    if (!is_free_unit(u, player)) return false;
    const uint32_t f = fleet_of_unit(u);
    if (f != gal::kNoFleet) return sim.fleets()[f].alive && sim.fleets()[f].owner == player;
    return planet_of_unit(u) != kInvalidPlanet;
}

// 0x6c4a50 (A1_READINGS §28.6 step 3): the new proposal's PP is solved again (PP+0x104 >= 1: units another PP reserved
// are skipped, PP+0x108 rebuilt); a failed solve = the plan cannot be activated. [M] 0x6c4a50 runs the same solver
// 0x6c3da0, so the re-solve draws its own synced numbers in Resolve_Category order. The goal keeps Init's cost / ETA
// (+0x78 / +0x7c) [M: 0x6c4a50 is not read to copy them]. A proposal's PP has no queue or unit reservation yet (both
// start at its accept), so the record is replaced.
bool GalacticAiWorld::Impl::resolve_pp(PlayerAi& pa, const Goal& g) {
    ALAMO_PROFILE_SCOPE("ai.goals.resolve_pp");
    const auto it = pps.find(g.pp_handle);
    if (it == pps.end()) return false;
    PotentialPlanRec rec;
    if (!solve_potential_plan(pa, it->second.plan, g.type, g.target, rec, false)) {
        ++stats[defs.goals[g.type].name + " re-solve failed (" + library.plans[it->second.plan].name + ")"];
        return false;
    }
    rec.contrast_ok = it->second.contrast_ok;
    it->second = std::move(rec);
    return true;
}

// 0x6c2d60 -> 0x6c2b20 (A1_READINGS §28.4): +0x30 = this PP for every PP+0x108 unit still on the free store,
// overwriting any other PP's value (no check).
void GalacticAiWorld::Impl::reserve_pp_units(int32_t handle) {
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    for (const objects::ObjectId id : it->second.reserved_units)
        if (on_free_store(it->second.player, id)) unit_reserved[id] = handle;
}

// 0x6c0be0 at Commit start (§28.6 step 2): the PP's +0x30 entries are cleared until 0x6c2d60 re-asserts them.
void GalacticAiWorld::Impl::suspend_pp_units(int32_t handle) {
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    for (const objects::ObjectId id : it->second.reserved_units) {
        const auto r = unit_reserved.find(id);
        if (r != unit_reserved.end() && r->second == handle) unit_reserved.erase(r);
    }
}

// 0x6c45e0 (from 0x6c47c0): invalid when a PP+0x108 unit still on the free store is reserved by another PP.
bool GalacticAiWorld::Impl::pp_stolen(int32_t handle) const {
    const auto it = pps.find(handle);
    if (it == pps.end()) return false;
    for (const objects::ObjectId id : it->second.reserved_units) {
        const auto r = unit_reserved.find(id);
        if (r != unit_reserved.end() && r->second != handle && on_free_store(it->second.player, id)) return true;
    }
    return false;
}

// 0x6c27d0 (PP, unit) for a unit leaving a task force of plan `plan_id`: +0x30 = 0 if it is the plan's PP, and the unit
// leaves PP+0x108 (later re-asserts skip it). The galactic free store takes it back by itself (derived).
void GalacticAiWorld::Impl::pp_unit_left(int32_t plan_id, ObjectHandle u) {
    // Release admits the unit afresh. A script cannot remove it while a task force holds it
    // (0x57edbc removes only an existing free-store entry).
    if (store.alive(u) && script_prevents_ai(u)) story.objects->state(store.id(u)).prevent_ai_usage = false;
    const auto pit = plans.find(plan_id);
    if (pit == plans.end() || pit->second.pp < 0) return;
    const auto it = pps.find(pit->second.pp);
    if (it == pps.end()) return;
    const objects::ObjectId id = store.id(u);
    const auto r = unit_reserved.find(id);
    if (r != unit_reserved.end() && r->second == pit->second.pp) unit_reserved.erase(r);
    auto& v = it->second.reserved_units;
    v.erase(std::remove(v.begin(), v.end(), id), v.end());
}

// 0x6c27d0 (PP, unit) for a claimed unit a null-destination build task gives back (A2M_T03_PRODUCE_FORCE_CLAIMS
// Q3) [H]: the reservation goes, the unit leaves PP +0x108 and its selection slot leaves the PP's lists (PP +0x58 ...),
// so Are_All_Units_On_Free_Store, AllowedTime and the validity test no longer see it.
void GalacticAiWorld::Impl::pp_handed_back(int32_t plan_id, ObjectHandle u) {
    pp_unit_left(plan_id, u);
    const auto pit = plans.find(plan_id);
    if (pit == plans.end() || pit->second.pp < 0) return;
    const auto it = pps.find(pit->second.pp);
    if (it == pps.end()) return;
    auto& sel = it->second.sel;
    const auto s = std::find_if(sel.begin(), sel.end(), [u](const PpSelection& x) { return x.unit == u; });
    if (s != sel.end()) sel.erase(s);
}

void GalacticAiWorld::Impl::release_pp(int32_t handle) {
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    for (const objects::ObjectId id : it->second.reserved_units) {
        const auto r = unit_reserved.find(id);
        if (r != unit_reserved.end() && r->second == handle) unit_reserved.erase(r);
    }
    it->second.reserved_units.clear();
    // The queue slots: 0x6c2520 (from the PP destructor 0x6bec20), not the free-store unreserve 0x6c2320 above
    // (legacy docs/re/BKG1_RE_ANSWERS.md §5 b0122 port consequence (c)).
    if (it->second.queues_reserved) {
        for (const PpSelection& s : it->second.sel) {
            if (s.unit || s.source == kInvalidPlanet || s.source >= planet_queues.size()) continue;
            planet_queues[s.source][s.queue].release_slots(handle);
        }
        it->second.queues_reserved = false;
    }
}

// ---- AIPlanetBuildQueue slots (#196, legacy docs/re/BKG1_RE_ANSWERS.md §5 b0122) [H] ----
// The vector is positional: a slot keeps its index for its whole life, removal clears (type, owner) in place and only
// 0x53bda0's tail cut shrinks it. Retail links a PP to its slots by index (PP+0x168[i]) and every write by index checks
// "in range, live, owner == this PP" (0x53bee0 / 0x53c730); the port finds a PP's slots by owner instead. That is the
// same set: only 0x53b810 writes an owner, always for the PP that stores the index, and nothing moves a live slot, so
// the PP's live slots are exactly the ones its indices still reach (a slot the cut removed and another PP reused at the
// same index has another owner and is left alone, as retail's owner check leaves it).

// 0x53b810 (Q, type, PP): the first empty slot, else a new one at the end; flag 0. Returns the index.
size_t PlanetBuildQueue::reserve_slot(int32_t pp, uint32_t type, float time) {
    const QueueReservation slot{pp, type, time, false};
    for (size_t i = 0; i < reservations.size(); ++i)
        if (!reservations[i].live()) {
            reservations[i] = slot;
            return i;
        }
    reservations.push_back(slot);
    return reservations.size() - 1;
}

// A slot cleared in place: type := 0 and owner := 0; the flag byte stays (no reader looks at an empty slot's flag, and
// 0x53b810 writes 0 when it reuses the slot).
static void clear_slot(QueueReservation& r) {
    r.type = gal::kNoIndex;
    r.pp = -1;
    r.time = 0.0f;
}

// The PP destructor 0x6bec20 -> 0x6c2520(PP, 0) -> 0x53c730(source queue, index, PP) for each selection's slot.
void PlanetBuildQueue::release_slots(int32_t pp) {
    for (QueueReservation& r : reservations)
        if (r.live() && r.pp == pp) clear_slot(r);
}

// Market step 5 (0x53cd60, the production start): this queue's first slot of (type, PP), cleared in place.
bool PlanetBuildQueue::consume_slot(uint32_t type, int32_t pp) {
    for (QueueReservation& r : reservations)
        if (r.live() && r.type == type && r.pp == pp) {
            clear_slot(r);
            return true;
        }
    return false;
}

// 0x53bee0 (Q, index, PP, flag) for each of the PP's slots: writes only a live slot that PP owns.
void PlanetBuildQueue::flag_slots(int32_t pp, bool suspended) {
    for (QueueReservation& r : reservations)
        if (r.live() && r.pp == pp) r.suspended = suspended;
}

// 0x53bda0's sum: the build times of the live flag-0 slots.
float PlanetBuildQueue::counted_time(float t) const {
    for (const QueueReservation& r : reservations)
        if (r.live() && !r.suspended) t += r.time;
    return t;
}

// 0x53bda0's cut (0x53d530, a plain resize): when a live flag-0 slot exists, the vector ends after the last one, so
// trailing empty and trailing flag-1 slots are gone for good (a later 0x53bee0 of their PP fails its range / owner
// check). Nothing is cut without a live flag-0 slot.
void PlanetBuildQueue::cut_tail() {
    for (size_t i = reservations.size(); i-- > 0;)
        if (reservations[i].live() && !reservations[i].suspended) {
            reservations.resize(i + 1);
            return;
        }
}

size_t PlanetBuildQueue::live_slots() const {
    size_t n = 0;
    for (const QueueReservation& r : reservations) n += r.live() ? 1 : 0;
    return n;
}

// a2m r4: 0x6c2d60 makes the PP's AIPlanetBuildQueue slots at accept, inside Resolve_Category (A1_READINGS §28.6
// step 3; it is the PP function that calls the slot insert 0x53b810, 0x6c0be0 calls only the flag 0x53bee0). They were
// made at the next Commit's step 4 before, after the plan had started, so the production start (market step 5,
// AI_GALACTIC_2 §2.3) could not clear them and a finished build kept counting for the goal's whole life. Once per PP
// (PP+0x100); a later 0x6c2d60 of the kept goal only re-flags its slots 0 (reserve_pp). #196: each slot goes into the
// queue's first empty slot (0x53b810).
void GalacticAiWorld::Impl::reserve_pp_queues(int32_t handle) {
    const auto it = pps.find(handle);
    if (it == pps.end() || it->second.queues_reserved) return;
    it->second.queues_reserved = true;
    for (const PpSelection& s : it->second.sel) {
        if (s.unit || s.source == kInvalidPlanet || s.source >= planet_queues.size()) continue;
        planet_queues[s.source][s.queue].reserve_slot(handle, s.type, s.btime);
    }
}

// 0x53bee0(slot, flag) over the PP's slots: 1 at Commit start (0x6c0be0), 0 when 0x6c2d60 re-asserts the kept goal.
// A slot a re-solve's tail cut removed in between is not restored (#196).
static void flag_pp_slots(std::vector<std::array<PlanetBuildQueue, 2>>& queues, const PotentialPlanRec& pp, int32_t handle,
                          bool flag) {
    if (!pp.queues_reserved) return;
    for (const PpSelection& s : pp.sel) {
        if (s.unit || s.source == kInvalidPlanet || s.source >= queues.size()) continue;
        queues[s.source][s.queue].flag_slots(handle, flag);
    }
}

void GalacticAiWorld::Impl::reserve_pp(int32_t handle) {
    reserve_pp_units(handle);
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    if (it->second.queues_reserved) flag_pp_slots(planet_queues, it->second, handle, false);
    else reserve_pp_queues(handle);
}

void GalacticAiWorld::Impl::suspend_pp(int32_t handle) {
    suspend_pp_units(handle);
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    flag_pp_slots(planet_queues, it->second, handle, true);
}

// The AIPlanetBuildQueue time of a planet queue (0x53bb20(..., 1, 0)) [M]: the sim queue's remaining time (head:
// its remaining seconds, others their build time) + claimed AI tasks not yet producing + committed reservations.
// 0x401ba0 (A2M_R2_RE_A §1.5): the planet production queue's own time, the current item's remaining time plus the build
// times of the rest of the queue.
float GalacticAiWorld::Impl::production_queue_time(PlanetIndex p, uint32_t q) const {
    if (!valid_planet(p) || q > 1) return 0.0f;
    float t = 0.0f;
    const auto queue = sim.queue_of(p, q);  // A2 galactic: GalacticSim::queue_of
    for (size_t i = 0; i < queue.size(); ++i) t += i == 0 ? queue[i].remaining : queue[i].build_time;
    return t;
}

float GalacticAiWorld::Impl::planet_queue_base_time(PlanetIndex p, uint32_t q) const {
    if (!valid_planet(p) || q > 1) return 0.0f;
    float t = production_queue_time(p, q);
    for (const int32_t id : planet_queues[p][q].tasks) {
        const auto it = builds.find(id);
        if (it != builds.end() && it->second.state == BuildState::Queued)
            t += btime_at(it->second.player, it->second.type, p);
    }
    return t;
}

// 0x53bb20(Q, 1, 0) = Q's time + 0x53bda0(Q). Only the re-solves read it (GalPp::first_solve false: the accept re-solve
// 0x6c4a50 clears the first-solve byte 0x140b3a524, Init 0x6c0d00 sets it), never a first solve
// (legacy docs/re/BKG1_RE_ANSWERS.md §5 b0122 "Who reads the flag"). #196: 0x53bda0 is not const; after the sum it cuts
// the vector after the last live flag-0 slot (PlanetBuildQueue::cut_tail).
float GalacticAiWorld::Impl::planet_queue_time(PlanetIndex p, uint32_t q) {
    if (!valid_planet(p) || q > 1) return 0.0f;
    PlanetBuildQueue& pq = planet_queues[p][q];
    const float t = pq.counted_time(planet_queue_base_time(p, q));  // 0x53bda0: flag-1 slots left out [M, a2m r4]
    pq.cut_tail();
    return t;
}

}  // namespace alamo::ai
