#pragma once

#include "galactic_ai_token_specs.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <unordered_map>

#include "alamo/ai/ai_budget.hpp"
#include "alamo/ai/ai_free_store_path.hpp"
#include "alamo/ai/ai_types.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/economy.hpp"  // build_time_t0 (0x371230)
#include "alamo/galactic/fleet_path.hpp"
#include "alamo/objects/enums.hpp"
#include "galactic_slots.hpp"

namespace alamo::ai {

namespace gal = alamo::galactic;
using objects::ObjectHandle;

namespace token_detail {

extern thread_local bool t_cache_uncounted;
extern thread_local uint64_t t_leaf_reads;
extern thread_local bool* t_probe;
extern thread_local bool* t_token_cached;
extern thread_local int32_t t_leaf_depth;

std::vector<std::string_view> param_texts(std::span<const Param> params, std::string_view name);
bool has_param(std::span<const Param> params, std::string_view name);
bool param_number(std::span<const Param> params, std::string_view name, double& out);
uint64_t category_mask_of(std::span<const Param> params, const objects::EnumConverter* categories);
std::string mask_text(uint64_t m);
const std::string& param_key_memo(std::span<const Param> params, bool category_as_mask, const objects::EnumConverter* categories,
                                  uint32_t* id);

inline constexpr double kNever = 1.0e18;              // TimeSince* of an event that never happened [H]
// the GameConstants the tokens normalise by are read from the data (AI_GALACTIC_TOKENS §2 neighbour lists and
// the §4 / §5 tables [H]): MaximumFleetMovementDistance GC+0x108 (the galaxy map's copy), MaximumPoliticalControl +0xF0,
// MaximumStarbaseLevel +0xF4, MaximumGroundbaseLevel +0xF8, MaximumSpecialStructures +0xFC (EconomyConstants). A
// divisor of 0 divides as retail does (double; only MaxStructureSlots fails, its §4 row), except the fleet distance:
// [port] a radius of 0 divides by 1e-30, so the planet's own d = 0 term is 0 instead of retail's 0/0 NaN (a NaN score
// would reach the AI's sorts, where it is undefined behaviour).
inline double fleet_distance(const gal::GalacticSim& s) { return std::max(static_cast<double>(s.map().max_fleet_move_distance), 1e-30); }
inline double gc_int(int32_t v) { return static_cast<double>(v); }

// Galactic_Hints hint-set defaults [H].
inline constexpr std::string_view kGalacticHints[] = {"CHOKEPOINT", "OFFENSEDELAYGROUND", "OFFENSEDELAYSPACE", "PRIORITYTARGET"};

inline double b2d(bool b) { return b ? 1.0 : 0.0; }
// Normalisation rule of the suffix leaves [H]: num 0 -> 0; num <= den -> num/den (>= 0); else 1.
inline double normalise(double num, double den) {
    if (num == 0.0) return 0.0;
    if (num <= den) return std::clamp(num / den, 0.0, 1.0);
    return 1.0;
}

inline bool space_kind(gal::UnitKind k) { return k == gal::UnitKind::SpaceUnit || k == gal::UnitKind::Squadron; }
inline bool ground_kind(gal::UnitKind k) { return k == gal::UnitKind::GroundUnit; }

}  // namespace token_detail
using namespace token_detail;

// ---------------------------------------------------------------- evaluation helpers

struct GalacticSimTokenResolver::Impl {
    const GalacticSimTokenResolver& r;
    const EvalContext& ctx;
    const gal::GalacticSim& sim;
    const gal::GalacticRules& rules;
    const objects::ObjectStore& st;
    std::span<const gal::PlanetState> planets;
    std::span<const gal::PlayerState> players;

    // set when a handler finds no branch for the path (dispatches(); nullptr in evaluation).
    bool* unmatched = nullptr;

    Impl(const GalacticSimTokenResolver& res, const EvalContext& c)
        : r(res), ctx(c), sim(*res.sim_), rules(res.sim_->rules()), st(res.sim_->store()), planets(res.sim_->planets()),
          players(res.sim_->players()) {}

    // The end of a handler's chain: the path is not one it evaluates (a failure, as before; the probe notes it).
    bool no_path() const {
        if (unmatched) *unmatched = true;
        return false;
    }

    // ---- the leaf cache (AI_GALACTIC_TOKENS §9.9 [H]) ----
    // The node = (leaf, evaluator instance, the system's player); the entry = the parameter set. `force_leaf` /
    // `force_inst`: the node a 0xE recompute runs for (no lookup, the result is stored and re-stamped).
    const std::string* force_leaf = nullptr;
    int32_t force_inst = -1;
    template <class F>
    bool leaf(std::string_view key, int32_t inst, int32_t life, std::span<const Param> params, F&& compute, double& out) const {
        std::string pk;  // sp4a: the lookup builds only the parameter key (empty for no parameters); the leaf name is a view
        uint32_t pk_id = 0;  // its number (index_)
        if (life != 0 && t_leaf_depth == 0 && t_token_cached) *t_token_cached = true;  // CachedProbe
        bool absent = false;  // the lookup found no node: a new one is built before the exclusive lock
        if (life != 0) {
            // the memo's key is only valid until the next leaf on this thread (compute() may run one): a hit uses it at
            // once, a miss copies it below before computing.
            uint32_t pid = 0;  // the parameter key's number (0: no parameters)
            const std::string_view memo = params.empty() ? std::string_view() : std::string_view(param_key_memo(params, key.substr(0, 3) == "PF:", r.categories_, &pid));
            const bool forced = force_leaf != nullptr && *force_leaf == key && force_inst == inst;
            if (!forced) {
                bool hit = false;
                {  // a lookup only reads the cache: shared, so the batched values do not queue on it
                    std::shared_lock<std::shared_mutex> lock(r.mu_);
                    const auto ix = r.index_.find(LeafIndexKey{key, inst, ctx.self, pid});
                    const LeafCache::value_type* node = ix == r.index_.end() ? nullptr : ix->second;
                    absent = node == nullptr;
                    if (node && node->second.stamp != 0 &&
                        (life == kLifeForever ||
                         static_cast<int64_t>(r.frame_) <= static_cast<int64_t>(node->second.stamp) + static_cast<int64_t>(life) * kAiFps)) {
                        out = node->second.value;
                        hit = true;
                    }
                }
                if (hit) {
                    if (!t_cache_uncounted) r.hits_.fetch_add(1, std::memory_order_relaxed);  // counted callers are serial
                    return true;
                }
            }
            pk.assign(memo);
            pk_id = pid;
        }
        bool computed = false;
        {
            ++t_leaf_depth;  // compute() may resolve other leaves: they are part of this one's value
            struct Depth {
                ~Depth() { --t_leaf_depth; }
            } depth;
            computed = compute(out);
        }
        if (!computed) return false;  // failures are never cached
        if (life != 0) {
            // A new key's node (its strings and parameters) is allocated here, outside the exclusive lock the batched
            // values share; under the lock it is spliced in (no allocation), or dropped after the lock when another
            // thread stored the key first.
            LeafCache::node_type fresh_node;
            const auto build = [&] {
                LeafCache one;
                CacheKey ck{std::string(key), inst, ctx.self, std::move(pk)};
                ck.rehash();
                const auto it = one.try_emplace(std::move(ck)).first;
                it->second.params.assign(params.begin(), params.end());
                return one.extract(it);
            };
            if (absent) fresh_node = build();
            std::lock_guard<std::shared_mutex> lock(r.mu_);
            // an expired node is stored again in place: the index (complete) finds it without the map's key compares
            LeafCache::value_type* node = nullptr;
            bool inserted = false;
            if (const auto ix = r.index_.find(LeafIndexKey{key, inst, ctx.self, pk_id}); ix != r.index_.end()) {
                node = ix->second;
            } else {
                if (fresh_node.empty()) fresh_node = build();
                auto res = r.cache_.insert(std::move(fresh_node));
                node = &*res.position;
                inserted = res.inserted;
                if (inserted) r.index_.emplace(LeafIndexKey{node->first.leaf, inst, ctx.self, pk_id}, node);
                else fresh_node = std::move(res.node);  // dropped with the lock released
            }
            if (inserted || node->second.crc_ready) r.dirty_.emplace_back(&node->first, &node->second);
            node->second.store(out, r.frame_);  // #152: the CRC bytes are rebuilt at the next capture
        }
        return true;
    }

    // a cached leaf whose key and lifetime come from its token spec row (`enemy` picks a Force row's side).
    template <class F>
    bool cached(const TokenSpec& spec, bool enemy, int32_t inst, std::span<const Param> params, F&& compute, double& out) const {
        return leaf(spec.key_for(enemy), inst, spec.life, params, std::forward<F>(compute), out);
    }
    // ... of a path the caller matched at run time (no row: not a path this resolver evaluates).
    template <class F>
    bool cached_path(TokenScope scope, std::string_view path, bool enemy, int32_t inst, std::span<const Param> params, F&& compute,
                     double& out) const {
        const TokenSpec* spec = spec_of(scope, path);
        if (!spec) return no_path();
        return cached(*spec, enemy, inst, params, std::forward<F>(compute), out);
    }
    bool valid_player(int32_t p) const { return p >= 0 && static_cast<size_t>(p) < players.size(); }
    bool valid_planet(int32_t p) const { return p >= 0 && static_cast<size_t>(p) < planets.size() && planets[static_cast<size_t>(p)].is_planet; }
    bool neutral(int32_t p) const {
        const uint32_t f = valid_player(p) ? players[static_cast<size_t>(p)].faction : gal::kNoIndex;
        return f < rules.factions.size() && rules.factions[f].is_neutral;
    }
    // Side filter of an owner relative to Self [H]: Enemy 0x39a4e0 (hostile), Friendly 0x39a2c0 (self or ally).
    bool side(bool enemy, int32_t owner) const {
        if (!valid_player(owner) || !valid_player(ctx.self)) return false;
        if (enemy) return sim.is_hostile(ctx.self, owner);
        return owner == ctx.self || (!sim.is_hostile(ctx.self, owner) && !neutral(owner) && !neutral(ctx.self));
    }
    uint64_t type_mask(uint32_t t) const { return t < r.types_.size() ? r.types_[t].category_mask : 0u; }
    double power(uint32_t t) const { return t < rules.types.size() ? static_cast<double>(rules.types[t].ai_combat_power) : 0.0; }
    uint64_t category_param(std::span<const Param> params) const { return category_mask_of(params, r.categories_); }
    // BudgetAllocation's key (§8.3): ai_budget_key (ai_budget.hpp), shared with the tactical leaf.
    int32_t budget_key(std::span<const Param> params) const {
        return ai_budget_key(params, r.hooks_.goal_category,
                             [this](std::string_view n) { return ai_category_bit(n, r.categories_); });
    }
    bool type_named(uint32_t t, std::span<const std::string_view> names) const {
        if (t >= rules.types.size()) return false;
        for (const std::string_view n : names)
            if (ai_iequal(rules.types[t].name, n)) return true;
        return false;
    }
    // D+0x230 = the planet type's Special_Structures_Land (+0x92C) (MaxStructureSlots; MaxGroundbaseLevel takes
    // min(5, it) [M: the D path 0x4b7eb0 is unread, the no-D path is type+0x92C]); not the legacy <Max_Ground_Base>
    // (0 on every shipped planet). Tag absent (-1) -> 5 [port] (galactic_slots.hpp, A2 f t01).
    int32_t max_ground_base(size_t p) const {
        const int32_t m = galactic_ai_ground_slot_max(sim, static_cast<PlanetIndex>(p));
        return m >= 0 ? m : 5;
    }
    int32_t max_space_base(size_t p) const {  // 0x372780: the map's Max_Space_Base, or STATISTIC_CHANGE's value (mcx6)
        return sim.max_starbase_level(static_cast<PlanetIndex>(p));
    }
    double distance(size_t a, size_t b) const {
        const double dx = static_cast<double>(planets[a].position.x) - planets[b].position.x;
        const double dy = static_cast<double>(planets[a].position.y) - planets[b].position.y;
        const double dz = static_cast<double>(planets[a].position.z) - planets[b].position.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    // ---- the AI connectivity graph (MCX4_GAL2_RE_ANSWERS Q1, 0x662b30 / 0x662c90 / 0x662140) [H] ----
    bool friendly_to(int32_t a, int32_t b) const {  // relation table entry 0: self or ally; an invalid id fails
        if (!valid_player(a) || !valid_player(b)) return false;
        const gal::Relation rel = sim.relation(a, b);
        return rel == gal::Relation::Self || rel == gal::Relation::Ally;
    }
    bool trade_linked(size_t a, size_t b) const {  // 0x3f7b30: a campaign trade route joins the pair
        const GalaxyMap& m = sim.map();
        for (const uint32_t rt : planets[a].links)
            if (rt < m.routes.size() && ((m.routes.point_a[rt] == a && m.routes.point_b[rt] == b) ||
                                         (m.routes.point_b[rt] == a && m.routes.point_a[rt] == b)))
                return true;
        return false;
    }
    // 0x662b30: the edge length for `player`'s internal (both ends held) or external (the start held) graph; -1 = no edge.
    // A planet is held when its political control is > 0 and its controller is `player` or an ally.
    float connectivity_edge(int32_t player, bool internal, size_t a, size_t b) const {
        if (a == b) return 0.0f;
        const auto held = [&](size_t i) { return planets[i].control > 0.0f && friendly_to(player, planets[i].owner); };
        if (!held(a) || (internal && !held(b))) return -1.0f;
        const float dx = planets[a].position.x - planets[b].position.x, dy = planets[a].position.y - planets[b].position.y,
                    dz = planets[a].position.z - planets[b].position.z;
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (trade_linked(a, b))  // no length limit; the divide is in double [M: the matrix element width]
            return static_cast<float>(static_cast<double>(d) / static_cast<double>(rules.constants.trade_route_movement_factor));
        return d <= sim.map().max_fleet_move_distance ? d : -1.0f;  // inclusive
    }
    // 0x662c90: the value of every planet for `player` (-1 = the planet has none). Planets in index order (the GOM order),
    // kept when they have an edge either way with another one; all-pairs shortest paths (k outermost, an entry replaced
    // when still -1 or strictly shorter, so ties keep the first path); every planet strictly inside the shortest path of
    // an ordered pair (internal: u < v only) counts 1; value = count / the largest count (0 when that is 0).
    // [port] computed when a leaf asks (cache life 15 s) instead of on each derived-owner change: retail keeps the
    // values of the last owner change, so the two differ when a planet's control crosses 0 without one.
    std::vector<double> connectivity(int32_t player, bool internal) const {
        const size_t n = planets.size();
        std::vector<double> value(n, -1.0);
        std::vector<size_t> all, nodes;
        for (size_t i = 0; i < n; ++i)
            if (planets[i].is_planet) all.push_back(i);
        for (const size_t a : all) {
            bool keep = false;
            for (size_t j = 0; j < all.size() && !keep; ++j)
                keep = all[j] != a && (connectivity_edge(player, internal, a, all[j]) >= 0.0f ||
                                       connectivity_edge(player, internal, all[j], a) >= 0.0f);
            if (keep) nodes.push_back(a);
        }
        const size_t m = nodes.size();
        std::vector<float> dist(m * m);
        std::vector<int32_t> pred(m * m, -1);
        for (size_t i = 0; i < m; ++i)
            for (size_t j = 0; j < m; ++j)
                dist[i * m + j] = internal && i > j ? dist[j * m + i] : connectivity_edge(player, internal, nodes[i], nodes[j]);
        for (size_t i = 0; i < m; ++i)
            for (size_t j = 0; j < m; ++j)
                if (dist[i * m + j] > 0.0f) pred[i * m + j] = static_cast<int32_t>(i);  // -1 (none) and 0 are no edge
        for (size_t k = 0; k < m; ++k)
            for (size_t i = 0; i < m; ++i) {
                if (!(dist[i * m + k] > 0.0f)) continue;
                for (size_t j = 0; j < m; ++j) {
                    if (!(dist[k * m + j] > 0.0f)) continue;
                    const float sum = dist[i * m + k] + dist[k * m + j];
                    float& e = dist[i * m + j];
                    if (e == -1.0f || sum < e) {
                        e = sum;
                        pred[i * m + j] = pred[k * m + j];
                    }
                }
            }
        std::vector<uint32_t> count(m, 0);
        for (size_t u = 0; u < m; ++u)
            for (size_t v = internal ? u + 1 : 0; v < m; ++v) {
                if (u == v || !(dist[u * m + v] > 0.0f)) continue;
                for (int32_t x = pred[u * m + v]; x >= 0 && static_cast<size_t>(x) != u; x = pred[u * m + static_cast<size_t>(x)])
                    ++count[static_cast<size_t>(x)];
            }
        uint32_t most = 0;
        for (const uint32_t c : count) most = std::max(most, c);
        for (size_t i = 0; i < m; ++i)
            value[nodes[i]] = most == 0 ? 0.0 : static_cast<double>(count[i]) / static_cast<double>(most);
        return value;
    }

    // Planet income, read-only (Planet_Income(P, gross = 0) 0x3f68b0 without the side effects) [port].
    double planet_income(size_t i) const { return static_cast<double>(sim.planet_income_preview(static_cast<PlanetIndex>(i))); }

    // Potential income 0x3f83b0 (A2I_TOKENS_RE §1.4) [H]: the planet's income at full political control, in float, in this
    // order: base x black-market multiplier, the force-alignment term (as Planet_Income), the political term at
    // MaximumPoliticalControl when the owner is not the neutral player, trade routes over every qualifying link whatever
    // the neighbour's owner (none when the owner is no player). No halt, ability entries, min / max clamp or siphon.
    double potential_income(size_t i) const {
        const gal::PlanetState& p = planets[i];
        if (!p.is_planet || p.type >= rules.types.size()) return 0.0;
        const gal::EconomyConstants& c = rules.constants;
        const int32_t b = p.destroyed ? rules.types[p.type].destroyed_credit_value : p.base_value;
        float sum = gal::econ::income_base(b, p.black_market);
        bool keep = false;
        const gal::ForceSide owner_side =
            valid_player(p.owner) && players[static_cast<size_t>(p.owner)].faction < rules.factions.size()
                ? rules.factions[players[static_cast<size_t>(p.owner)].faction].force_alignment
                : gal::ForceSide::Neutral;
        const float force = gal::econ::income_force(b, owner_side, rules.types[p.type].the_force, rules.types[p.type].force_strength,
                                                    c.credit_alignment_bonus, c.credit_alignment_penalty, &keep);
        if (keep) sum += force;
        if (p.owner != sim.neutral_player())
            sum += gal::econ::income_political(b, static_cast<float>(c.max_political_control), c.political_income_curve);  // 0x3f8483
        float gain = 0.0f;
        if (valid_player(p.owner)) {
            const GalaxyMap& m = sim.map();
            for (const uint32_t rt : p.links) {
                const PlanetIndex nb = m.routes.point_a[rt] == i ? m.routes.point_b[rt] : m.routes.point_a[rt];
                const float factor = m.routes.credit_gain_factor[rt];
                if (nb < planets.size() && planets[nb].is_planet && factor > 0.0f) gain += factor;
            }
        }
        sum += gal::econ::income_trade(b, gain);
        return static_cast<double>(sum);
    }

    // ---------------- planet force (PlanetForce 0x6dcb70) ----------------
    // Target.<side>.MaintenanceUnnormalized 0x6daf20 (A2I_TOKENS_RE §1.2) [H], lifetime 15 (fogged leaf, mask 0x40: not
    // modelled, like every fogged leaf of this resolver; AIUsesFogOfWarGalactic is False in the shipped data, so the leaf
    // is live; A2J_T07_LITERALS §4 has the fog-on rule): over the orbiting, non-moving fleets of that side, every
    // member M of type T with f = the Maintenance_Cost of M's OWNER's faction and u = T's Maintenance_Cost: skip
    // f x u = 0, btime(T, none) = 0, or a non-zero Parameter_Category (default all bits; 0 = no test) that T's
    // CategoryMask does not meet; add (double)(f x u x (cost / btime / 30)) in float.
    bool force_maintenance_unn(size_t p, bool enemy, std::span<const Param> params, double& out) const {
        const uint64_t cat = category_param(params);
        return cached(token_spec(TokenScope::Force, "MAINTENANCEUNNORMALIZED"), enemy, static_cast<int32_t>(p), params, [&](double& v) {
            v = 0.0;
            for (const uint32_t f : planets[p].orbit) {
                if (f >= sim.fleets().size()) continue;
                const gal::FleetState& fl = sim.fleets()[f];
                if (!fl.alive || fl.moving || !side(enemy, fl.owner)) continue;
                for (const ObjectHandle u : fl.contents) {
                    if (!st.alive(u)) continue;
                    const uint32_t t = st.type(u);
                    if (t >= rules.types.size()) continue;
                    const gal::TypeInfo& ti = rules.types[t];
                    const int32_t mo = st.owner(u);
                    const uint32_t fac = valid_player(mo) ? players[static_cast<size_t>(mo)].faction : gal::kNoIndex;
                    const float fm = fac < rules.factions.size() ? rules.factions[fac].maintenance_cost : 0.0f;
                    const float fu = fm * ti.maintenance_cost;
                    if (fu == 0.0f) continue;
                    const float bt = gal::econ::build_time_t0(ti.build_time_seconds, rules.constants.production_speed_factor);
                    if (bt == 0.0f) continue;
                    if (cat != 0 && (type_mask(t) & cat) == 0) continue;
                    v += static_cast<double>(fu * (static_cast<float>(ti.build_cost) / bt / static_cast<float>(kAiFps)));
                }
            }
            return true;
        }, out);
    }
    // Target.<side>.Maintenance 0x6dabc0 (A2I_TOKENS_RE §1.3) [H], lifetime 15: num = the side's MaintenanceUnnormalized
    // (no caller parameters); 0 -> 0; den = Variable_Enemy (Enemy side) / Variable_Self (Friendly side)
    // .GrossIncomeUnnormalized, its success ignored; den > 0 -> num / den, else the token fails.
    bool force_maintenance(size_t p, bool enemy, std::span<const Param> params, double& out) const {
        return cached(token_spec(TokenScope::Force, "MAINTENANCE"), enemy, static_cast<int32_t>(p), params, [&](double& v) {
            double num = 0.0;
            if (!force_maintenance_unn(p, enemy, {}, num)) return false;
            if (num == 0.0) {
                v = 0.0;
                return true;
            }
            double den = 0.0;
            if (!resolve_player(enemy ? ctx.enemy : ctx.self, "GROSSINCOMEUNNORMALIZED", {}, den)) den = 0.0;
            if (!(den > 0.0)) return false;
            v = num / den;
            return true;
        }, out);
    }
    // GroundTotalUnnormalized 0x6d95d0 / SpaceTotalUnnormalized 0x6dbd50 (live; the cache is the caller's).
    double force_raw(size_t p, bool enemy, bool space, uint64_t cat) const {
        return galactic_ai_planet_force(sim, r.types_, static_cast<PlanetIndex>(p), ctx.self, enemy, space, cat, r.categories_);
    }
    bool force_unn(size_t p, bool enemy, bool space, std::span<const Param> params, double& out) const {
        static constexpr const TokenSpec* kSpec[2] = {&token_spec(TokenScope::Force, "GROUNDTOTALUNNORMALIZED"),
                                                      &token_spec(TokenScope::Force, "SPACETOTALUNNORMALIZED")};
        return cached(*kSpec[space ? 1 : 0], enemy, static_cast<int32_t>(p), params, [&](double& v) {
            v = force_raw(p, enemy, space, category_param(params));  // the category mask on a miss only
            return true;
        }, out);
    }
    // Game.<side>.X (GameForce 0x6e3a10): Σ over the target list with the caller's params dropped; 30 s.
    bool game_force(bool enemy, bool space, bool max_of, double& out) const {
        // [enemy][space][max_of]: the Game.<side> paths this sum serves
        static constexpr const TokenSpec* kGameForce[2][2][2] = {
            {{&token_spec(TokenScope::Game, "FRIENDLYFORCE.GROUNDTOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "FRIENDLYFORCE.PERTARGETMAXGROUNDFORCE")},
             {&token_spec(TokenScope::Game, "FRIENDLYFORCE.SPACETOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "FRIENDLYFORCE.PERTARGETMAXSPACEFORCE")}},
            {{&token_spec(TokenScope::Game, "ENEMYFORCE.GROUNDTOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "ENEMYFORCE.PERTARGETMAXGROUNDFORCE")},
             {&token_spec(TokenScope::Game, "ENEMYFORCE.SPACETOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "ENEMYFORCE.PERTARGETMAXSPACEFORCE")}}};
        return cached(*kGameForce[enemy ? 1 : 0][space ? 1 : 0][max_of ? 1 : 0], true, -1, {}, [&](double& v) {
            v = 0.0;
            for (size_t p = 0; p < planets.size(); ++p) {
                if (!planets[p].is_planet) continue;
                double x = 0.0;
                if (!force_unn(p, enemy, space, {}, x)) return false;
                v = max_of ? std::max(v, x) : v + x;
            }
            return true;
        }, out);
    }
    bool has_force(size_t p, bool enemy, bool space, std::span<const Param> params, double& out) const {
        const TokenSpec& spec = space ? token_spec(TokenScope::Force, "HASSPACEFORCE") : token_spec(TokenScope::Force, "HASGROUNDFORCE");
        const std::vector<std::string_view> fac = param_texts(params, "Parameter_Faction");
        auto faction_ok = [&](int32_t owner) {
            if (fac.empty()) return true;
            const uint32_t f = valid_player(owner) ? players[static_cast<size_t>(owner)].faction : gal::kNoIndex;
            for (const std::string_view n : fac)
                if (f < rules.factions.size() && ai_iequal(rules.factions[f].name, n)) return true;
            return false;
        };
        return cached(spec, enemy, static_cast<int32_t>(p), params, [&](double& v) {
            bool any = false;
            const gal::PlanetState& ps = planets[p];
            if (space) {
                for (const uint32_t f : ps.orbit)
                    if (f < sim.fleets().size() && sim.fleets()[f].alive && !sim.fleets()[f].moving &&
                        side(enemy, sim.fleets()[f].owner) && faction_ok(sim.fleets()[f].owner))
                        any = true;
            } else {
                for (const ObjectHandle u : ps.surface)
                    if (st.alive(u) && side(enemy, st.owner(u)) && faction_ok(st.owner(u))) any = true;
            }
            v = b2d(any);
            return true;
        }, out);
    }

    bool resolve_force(size_t p, bool enemy, std::string_view k, std::span<const Param> params, double& out) const;

    // ---------------- target (planet) ----------------
    int32_t political_player(size_t p) const { return planets[p].owner; }  // TargetPlayerID [M: owner = control record]
    bool has_structure(size_t p, std::span<const Param> params, bool count, double& out) const {
        if (!has_param(params, "Parameter_Type")) return false;
        return cached(count ? token_spec(TokenScope::Target, "STRUCTURECOUNT") : token_spec(TokenScope::Target, "HASSTRUCTURE"), true,
                      static_cast<int32_t>(p), params, [&](double& v) {
            const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");  // on a miss only
            double only_complete = 0.0;
            param_number(params, "Parameter_Only_Consider_Complete", only_complete);
            const gal::PlanetState& ps = planets[p];
            int32_t n = 0;
            for (const ObjectHandle s : ps.structures) n += st.alive(s) && type_named(st.type(s), names) ? 1 : 0;
            if (ps.starbase && st.alive(ps.starbase) && type_named(st.type(ps.starbase), names)) ++n;
            if (only_complete != 1.0)
                for (const auto& q : ps.queue)
                    for (size_t i = 0; i < q.size(); ++i)
                        if ((count || i == 0) && type_named(q[i].type, names)) ++n;
            v = count ? static_cast<double>(n) : b2d(n > 0);
            return true;
        }, out);
    }
    bool has_base_of_level(size_t p, bool ground, std::span<const Param> params, double& out) const {
        double level = 1.0;
        param_number(params, "Parameter_Level", level);
        const auto l = static_cast<int32_t>(level + 0.5);
        if (l <= 0) return false;
        const int32_t have = ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level;
        out = b2d(have >= l);
        return true;
    }
    bool is_faction(int32_t owner, std::span<const Param> params, double& out) const {
        if (!has_param(params, "Parameter_Faction")) return false;
        const uint32_t f = valid_player(owner) ? players[static_cast<size_t>(owner)].faction : gal::kNoIndex;
        bool is = false;
        for (const std::string_view n : param_texts(params, "Parameter_Faction"))
            is = is || (f < rules.factions.size() && ai_iequal(rules.factions[f].name, n));
        out = b2d(is);
        return true;
    }
    // Island analysis 0x4e4850 for Self [port: hop-count shortest paths]: components of Self's planets over the
    // routes, sizes, and the flags of the planets on the paths between islands.
    struct Islands {
        std::vector<int32_t> sizes;  // per island
        std::vector<uint8_t> connects, largest;
    };
    Islands islands(int32_t self) const {
        Islands is;
        const size_t n = planets.size();
        is.connects.assign(n, 0);
        is.largest.assign(n, 0);
        std::vector<int32_t> comp(n, -1);
        const gal::PlanetGraph& g = sim.graph();
        for (size_t i = 0; i < n; ++i) {
            if (comp[i] >= 0 || !planets[i].is_planet || planets[i].owner != self || !g.included(static_cast<PlanetIndex>(i))) continue;
            const auto c = static_cast<int32_t>(is.sizes.size());
            is.sizes.push_back(0);
            std::vector<PlanetIndex> stack{static_cast<PlanetIndex>(i)};
            comp[i] = c;
            while (!stack.empty()) {
                const PlanetIndex x = stack.back();
                stack.pop_back();
                ++is.sizes.back();
                for (uint32_t e = g.edge_begin(x); e < g.edge_end(x); ++e) {
                    const PlanetIndex y = g.neighbour(e);
                    if (y < n && comp[y] < 0 && planets[y].is_planet && planets[y].owner == self) {
                        comp[y] = c;
                        stack.push_back(y);
                    }
                }
            }
        }
        if (is.sizes.size() < 2) return is;
        // BFS from every planet of island a; the shortest path to the nearest planet of each other island.
        auto mark_path = [&](int32_t a, int32_t b, std::vector<uint8_t>& flags) {
            std::vector<int32_t> prev(n, -2);
            std::vector<PlanetIndex> q;
            for (size_t i = 0; i < n; ++i)
                if (comp[i] == a) {
                    prev[i] = -1;
                    q.push_back(static_cast<PlanetIndex>(i));
                }
            for (size_t h = 0; h < q.size(); ++h) {
                const PlanetIndex x = q[h];
                if (comp[x] == b) {
                    for (int32_t y = prev[x]; y >= 0 && comp[static_cast<size_t>(y)] != a; y = prev[static_cast<size_t>(y)])
                        flags[static_cast<size_t>(y)] = 1;
                    return;
                }
                for (uint32_t e = g.edge_begin(x); e < g.edge_end(x); ++e) {
                    const PlanetIndex y = g.neighbour(e);
                    if (y < n && prev[y] == -2 && planets[y].is_planet) {
                        prev[y] = static_cast<int32_t>(x);
                        q.push_back(y);
                    }
                }
            }
        };
        for (int32_t a = 0; a < static_cast<int32_t>(is.sizes.size()); ++a)
            for (int32_t b = 0; b < static_cast<int32_t>(is.sizes.size()); ++b)
                if (a != b) mark_path(a, b, is.connects);
        int32_t l1 = 0, l2 = -1;
        for (int32_t c = 1; c < static_cast<int32_t>(is.sizes.size()); ++c)
            if (is.sizes[static_cast<size_t>(c)] > is.sizes[static_cast<size_t>(l1)]) l1 = c;
        for (int32_t c = 0; c < static_cast<int32_t>(is.sizes.size()); ++c)
            if (c != l1 && (l2 < 0 || is.sizes[static_cast<size_t>(c)] > is.sizes[static_cast<size_t>(l2)])) l2 = c;
        if (l2 >= 0) mark_path(l1, l2, is.largest);
        return is;
    }

    // P4 ai: BlackMarketAbilitiesAvailable 0x65c280 / BlackMarketMinimumAbilityPrice 0x65e5e0 (AI_GALACTIC_TOKENS rows,
    // P4_SIM_SYSTEMS §1.7) [H unless marked]. Items = the black-market table (file order) offered on the planet: item
    // faction unset or the planet owner's faction ([inferred] the offer rule of P4 §1.3); "used" = purchased by the
    // Parameter_Faction player (the first player of that faction, index order [inferred]; none = nothing purchased).
    // Available: the planet carries Corruption_Black_Market (6) and some item is not purchased. Minimum price: min over
    // those items of Base_Cost x (Uncommon_Price_Multiplier when the item's faction lags its tech: P4 §1.3 single-player
    // rule) + Planet_Black_Market_Modifier; none -> 1e18 + modifier. [port] The tutorial costs are not used here.
    bool black_market(size_t p, std::span<const Param> params, bool available, double& v) const {
        uint32_t fac = gal::kNoIndex;
        for (const std::string_view n : param_texts(params, "Parameter_Faction")) {
            fac = rules.find_faction(n);
            if (fac != gal::kNoIndex) break;
        }
        if (fac == gal::kNoIndex) return false;  // faction parameter absent / unknown [H]
        int32_t buyer = -1;
        for (size_t i = 0; i < players.size() && buyer < 0; ++i)
            if (players[i].faction == fac) buyer = static_cast<int32_t>(i);
        const gal::PlanetState& ps = planets[p];
        const gal::SpecialRules& sp = rules.special;
        const uint32_t owner_fac = valid_player(ps.owner) ? players[static_cast<size_t>(ps.owner)].faction : gal::kNoIndex;
        const double modifier = static_cast<double>(sp.type(ps.type).black_market_modifier);
        constexpr int8_t kCorruptionBlackMarket = 6;  // Corruption_Black_Market
        bool any = false;
        double best = kNever;
        for (uint32_t i = 0; i < sp.items.size(); ++i) {
            const gal::BlackMarketItemDef& it = sp.items[i];
            if (it.faction != gal::kNoIndex && it.faction != owner_fac) continue;
            if (buyer >= 0 && sim.bm_has_item(buyer, i)) continue;
            any = true;
            float u = 1.0f;
            if (it.faction != gal::kNoIndex)
                for (size_t q = 0; q < players.size(); ++q)
                    if (players[q].faction == it.faction && sim.player_tech(static_cast<int32_t>(q)) < it.tech_level) {
                        u = it.uncommon_price_multiplier;
                        break;
                    }
            best = std::min(best, static_cast<double>(static_cast<float>(it.base_cost) * u));
        }
        if (available) {
            v = b2d(ps.corruption == kCorruptionBlackMarket && any);
            return true;
        }
        v = best + modifier;
        return true;
    }

    bool resolve_target(size_t p, std::string_view k, std::span<const Param> params, double& out) const;

    // ---------------- players ----------------
    std::vector<size_t> owned(int32_t pl) const {
        std::vector<size_t> o;
        for (size_t i = 0; i < planets.size(); ++i)
            if (planets[i].is_planet && political_player(i) == pl) o.push_back(i);
        return o;
    }
    // Player-object walk incl. units in transit (0x2acb70): fleet members, surface units, starbases, structures.
    template <class F>
    void player_objects(int32_t pl, F&& fn) const {
        for (const gal::FleetState& f : sim.fleets())
            if (f.alive && f.owner == pl)
                for (const ObjectHandle u : f.contents)
                    if (st.alive(u)) fn(u);
        for (const gal::PlanetState& ps : planets) {
            for (const ObjectHandle u : ps.surface)
                if (st.alive(u) && st.owner(u) == pl) fn(u);
            if (ps.starbase && st.alive(ps.starbase) && st.owner(ps.starbase) == pl) fn(ps.starbase);
            for (const ObjectHandle s : ps.structures)
                if (st.alive(s) && st.owner(s) == pl) fn(s);
        }
    }
    double player_total(int32_t pl, bool space, uint64_t cat) const {
        double s = 0.0;
        player_objects(pl, [&](ObjectHandle u) {
            const uint32_t t = st.type(u);
            if (t >= rules.types.size()) return;
            const gal::UnitKind kind = rules.types[t].kind;
            // A galactic starbase is a type pointer on the planet (PD +0x140), not a GOM object, so 0x66b1c0's object
            // walk never reaches it: neither its power nor its members count (A2GAL_READINGS §2.1; A2H_T02_SPACE_TOTAL:
            // retail HST 21135 / SST 24250 fit exactly without starbases) [H].
            if (kind == gal::UnitKind::StarBase) return;
            if (space) {
                // DUMMY_STARSHIP / DUMMY_SPACE_FIGHTER_SQUADRON: power by +0x1648. Any other type (A2I_TOKENS_RE §2.4, the
                // 0x66b1c0 correction) [H]: power when its byte +0x1E (Is_Special_Weapon_In_Space) is set or it is a
                // DUMMY_ORBITAL_STRUCTURE, and `cat` meets its structure mask +0x1658 (Capital when 0). With the default
                // all-bits category the mask always passes; companies and plain ground structures are out because they
                // are neither. Vanilla: those types have no AI_Combat_Power, so the branch adds 0.
                if (space_kind(kind)) {
                    if ((type_mask(t) & cat) != 0) s += power(t);
                } else if ((t < r.types_.size() && r.types_[t].special_weapon_space) || gal::is_orbital_structure_type(rules.types[t])) {
                    if ((cat & galactic_ai_structure_mask(r.types_, t, r.categories_)) != 0) s += power(t);
                }
            } else if (ground_kind(kind) && (type_mask(t) & cat) != 0) {
                s += power(t);  // DUMMY_GROUND_COMPANY only
            }
            // "+ per-tech members (0x373fd0 / 0x373ee0) matching +0x1648" for every walked object, in both variants
            // (AI_GALACTIC_TOKENS §3; exact list, A2F_RE_READS §2.3 [H]).
            s += galactic_ai_member_force(sim, r.types_, t, pl, cat, true);
        });
        return s;
    }
    // Owned planets where the Target leaf `fn` is > 0; failures propagate.
    template <class F>
    bool count_owned(int32_t pl, F&& fn, int32_t& n) const {
        n = 0;
        for (const size_t p : owned(pl)) {
            double v = 0.0;
            if (!fn(p, v)) return false;
            if (v > 0.0) ++n;
        }
        return true;
    }
    // MaintenanceUnnormalized 0x669420 (A2H_GALACTIC_AI_RE §3) [H]: 0 for a neutral faction; for Self, over the player's
    // fleets (orbiting and in transit), every member by its type (a company by its company type): k = type
    // Maintenance_Cost x faction Maintenance_Cost (float); when k != 0 and btime(T, no planet) != 0, + (cost / btime / 30) x k
    // (float terms, double sum). Surface units, starbases and structures add nothing. Another (non-neutral) root player
    // (A2I_TOKENS_RE §1.1) [H]: Σ over the target list of Target.EnemyForce.MaintenanceUnnormalized (the planet leaf,
    // no parameters), relative to Self, so the value does not depend on the root; fleets in transit add nothing. A planet
    // failure fails.
    bool maintenance_unnormalized(int32_t pl, bool self, double& out) const {
        out = 0.0;
        if (!valid_player(pl) || neutral(pl)) return true;
        if (!self) {
            for (size_t p = 0; p < planets.size(); ++p) {
                if (!planets[p].is_planet) continue;
                double x = 0.0;
                if (!force_maintenance_unn(p, true, {}, x)) return false;
                out += x;
            }
            return true;
        }
        const uint32_t f = players[static_cast<size_t>(pl)].faction;
        const float fm = f < rules.factions.size() ? rules.factions[f].maintenance_cost : 0.0f;
        double s = 0.0;
        for (const gal::FleetState& fl : sim.fleets()) {
            if (!fl.alive || fl.owner != pl) continue;
            for (const ObjectHandle u : fl.contents) {
                if (!st.alive(u)) continue;
                const uint32_t t = st.type(u);
                if (t >= rules.types.size()) continue;
                const gal::TypeInfo& ti = rules.types[t];
                const float k = ti.maintenance_cost * fm;
                if (k == 0.0f) continue;
                const float bt = gal::econ::build_time_t0(ti.build_time_seconds, rules.constants.production_speed_factor);
                if (bt == 0.0f) continue;
                s += static_cast<double>(static_cast<float>(ti.build_cost) / bt / static_cast<float>(kAiFps) * k);
            }
        }
        out = s;
        return true;
    }
    double gross_income(int32_t pl) const {
        double s = 0.0;
        for (const size_t p : owned(pl)) s += planet_income(p);
        return s;
    }
    uint32_t next_tech_type(int32_t pl) const {
        const int32_t tech = players[static_cast<size_t>(pl)].tech_level;
        for (size_t t = 0; t < rules.types.size(); ++t) {
            const gal::TypeInfo& ti = rules.types[t];
            if (ti.advances_tech == 0 || ti.tech_level != tech) continue;
            if (!ti.affiliation.empty() &&
                std::find(ti.affiliation.begin(), ti.affiliation.end(), players[static_cast<size_t>(pl)].faction) == ti.affiliation.end())
                continue;
            return static_cast<uint32_t>(t);
        }
        return gal::kNoIndex;
    }

    bool resolve_player(int32_t pl, std::string_view k, std::span<const Param> params, double& out) const;

    // ---------------- game ----------------
    bool resolve_game(std::string_view k, std::span<const Param> params, double& out) const {
        if (k == "AGE") return out = galactic_ai_game_age(static_cast<int32_t>(sim.frame())), true;  // 0x6e1f20, a2m t09 [H]
        if (k == "TIMELINE") {
            // #243: 0x6e2140 = the current mode's int +0x9C, the highest tech level (+0x84) over the whole player list
            // (A2I_T01_FRAME_ORDER §3.1; written by 0x490580 at the end of the common tick 0x3639d0, after the T5 GOM
            // service; T9 only reads it; the era of TEXT_CURRENT_TIME_ERA). [port] read live: a tech change later in the
            // same frame (AI, Lua, a story SET_TECH_LEVEL at T9) shows one frame early; tier 1 (HotM parity unmoved).
            int32_t era = 0;
            for (const gal::PlayerState& p : sim.players()) era = std::max(era, p.tech_level);
            return out = static_cast<double>(era), true;
        }
        if (k == "ISSETUPPHASE" || k == "ISLANDCONTROLGAME") return out = 0.0, true;
        if (k == "ISCAMPAIGNGAME") return out = 1.0, true;  // galactic mode
        if (k == "ISSTORYCAMPAIGN") return out = b2d(r.hooks_.story_campaign), true;
        // mcx8 t07 InterventionsEnabled (0x6e1fb0, registered by the base Game evaluator 0x6e2170, lifetime 0) [H]: the
        // global game-settings flags (0x140b154bc): flag 0x20 (advanced options changed) clear -> 1.0, else flag 0x10
        // (random events) ? 1.0 : 0.0. Never fails. The host folds the two flags into the hook.
        if (k == "INTERVENTIONSENABLED") return out = b2d(r.hooks_.interventions_enabled), true;
        if (k == "PLANETSCORRUPTED" || k == "PLANETSCORRUPTEDUNNORMALIZED")
            return cached_path(TokenScope::Game, k, true, -1, params, [&](double& v) {
                int32_t n = 0, total = 0;
                for (const gal::PlanetState& ps : planets) {
                    if (!ps.is_planet) continue;
                    ++total;
                    n += ps.corruption != gal::kCorruptionNone ? 1 : 0;
                }
                v = k == "PLANETSCORRUPTED" ? (total ? static_cast<double>(n) / total : 0.0) : static_cast<double>(n);
                return true;
            }, out);
        for (const bool enemy : {true, false}) {
            const std::string_view pre = enemy ? "ENEMYFORCE." : "FRIENDLYFORCE.";
            if (k.substr(0, pre.size()) != pre) continue;
            const std::string_view leaf_name = k.substr(pre.size());
            if (!valid_player(ctx.self)) return false;
            if (leaf_name == "SPACETOTALUNNORMALIZED") return game_force(enemy, true, false, out);
            if (leaf_name == "GROUNDTOTALUNNORMALIZED") return game_force(enemy, false, false, out);
            if (leaf_name == "PERTARGETMAXSPACEFORCE") return game_force(enemy, true, true, out);
            if (leaf_name == "PERTARGETMAXGROUNDFORCE") return game_force(enemy, false, true, out);
            return no_path();
        }
        return no_path();  // ForceVisibility is not registered on the galactic Game [H]
    }
};

}  // namespace alamo::ai
