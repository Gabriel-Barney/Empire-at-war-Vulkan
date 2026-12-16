#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

// ---------------------------------------------------------------- leaf cache readers and the signal 0xE

bool GalacticSimTokenResolver::enemy_force(int32_t self, PlanetIndex planet, bool space, uint64_t mask, double& out) const {
    EvalContext c;
    c.self = self;
    c.target = static_cast<int32_t>(planet);
    const Impl x(*this, c);
    if (!x.valid_planet(c.target)) return false;
    // 0x5f2430 binds Parameter_Category only for a non-zero mask (§9.9 "Consequence"): mask 0 is the no-parameter entry an
    // equation or a Game.<side> sum shares. Stable per-mask Param nodes let param_key_memo hit on every contrast row.
    std::span<const Param> params;
    if (mask != 0) {
        thread_local std::unordered_map<uint64_t, Param> mask_params;
        auto [it, inserted] = mask_params.try_emplace(mask);
        if (inserted) {
            it->second.name = "Parameter_Category";
            it->second.value.kind = ParamValue::Kind::Identifier;
            it->second.value.text = mask_text(mask);
        }
        params = std::span<const Param>(&it->second, 1);
    }
    return x.force_unn(planet, true, space, params, out);
}

size_t GalacticSimTokenResolver::cache_size() const {
    size_t total = 0;
    for (CacheShard& sh : cache_.shards) {
        std::lock_guard<std::mutex> lock(sh.mu);
        total += sh.entries.size();
    }
    return total;
}

uint32_t GalacticSimTokenResolver::visible_flags(PlanetIndex planet, int32_t player) const {
    if (player < 0 || static_cast<size_t>(player) >= visible_.size()) return 0;
    const std::vector<uint32_t>& v = visible_[static_cast<size_t>(player)];
    return planet < v.size() ? v[planet] : 0u;
}

void GalacticSimTokenResolver::raise_presence(PlanetIndex planet, int32_t player) {
    // The presence fold 0x3fd080 (GRC 2.3-2.4) signals the player's presence level: -1 when it owns the planet, else its
    // faction default | 0x71 (own fleet in orbit) | 0x191 (own surface unit). Only players with an AI system.
    const auto players = sim_->players();
    if (player < 0 || static_cast<size_t>(player) >= players.size() || !players[static_cast<size_t>(player)].ai) return;
    visibility_event(planet, player, sim_->visibility_presence(planet, player));
}

void GalacticSimTokenResolver::visibility_event(PlanetIndex planet, int32_t player, uint32_t mask) {
    ++epoch_;  // CachedProbe: entries may change here
    const auto planets = sim_->planets();
    const auto players = sim_->players();
    if (planet >= planets.size() || !planets[planet].is_planet || player < 0 || static_cast<size_t>(player) >= players.size()) return;
    if (visible_.size() < players.size()) visible_.resize(players.size());
    std::vector<uint32_t>& row = visible_[static_cast<size_t>(player)];
    if (row.size() < planets.size()) row.resize(planets.size(), 0u);
    visibility_event_body(planet, player, mask);
}

namespace {
struct FoggedInfo {
    std::string key;
    std::string path;
    uint64_t leaf_hash = 0;
    size_t shard_idx = 0;
    uint32_t path_hash = 0;
    uint32_t fog = 0;
    bool is_force = false;
};

const std::vector<FoggedInfo>& fogged_table() {
    static const std::vector<FoggedInfo> fogged = [] {
        std::array<std::vector<const TokenSpec*>, 2> groups;  // [0] planet (Target rows), [1] force (Force rows)
        for (const TokenSpec& t : kTokenSpecs)
            if (t.fog != 0) groups[t.scope == TokenScope::Force ? 1 : 0].push_back(&t);
        for (auto& v : groups)  // fog_order is unique per group (token_specs_valid)
            std::stable_sort(v.begin(), v.end(), [](const TokenSpec* a, const TokenSpec* b) { return a->fog_order < b->fog_order; });
        std::vector<FoggedInfo> out;
        auto push = [&](std::string key, std::string path, uint32_t fog, bool is_force) {
            FoggedInfo info;
            info.leaf_hash = GalacticSimTokenResolver::CacheKey::text_hash(key);
            info.shard_idx = static_cast<size_t>(info.leaf_hash >> 58);
            info.path_hash = token_key_hash(path);
            info.key = std::move(key);
            info.path = std::move(path);
            info.fog = fog;
            info.is_force = is_force;
            out.push_back(std::move(info));
        };
        for (const TokenSpec* t : groups[0]) push(std::string(t->key), std::string(t->path), t->fog, false);
        for (const bool enemy : {false, true})  // FriendlyForce (+0xA8) is created before EnemyForce (+0xB0) [M: listener order]
            for (const TokenSpec* t : groups[1])
                push(std::string(t->key_for(enemy)), std::string(enemy ? "ENEMYFORCE." : "FRIENDLYFORCE.") + std::string(t->path), t->fog, true);
        return out;
    }();
    return fogged;
}
}  // namespace

void GalacticSimTokenResolver::visibility_event_body(PlanetIndex planet, int32_t player, uint32_t mask) {
    std::vector<uint32_t>& row = visible_[static_cast<size_t>(player)];
    // Listener 0x661a50 / 0x6dde60 per node (M is one bit): covered -> recompute, visible := 1; else visible -> recompute,
    // visible := 0. So the recomputed masks are (mask | visible) and the new flags are the covered ones.
    const uint32_t recompute = (mask | row[planet]) & kFoggedBits;
    row[planet] = mask & kFoggedBits;
    if (recompute == 0) return;
    // Recompute 0x65ac40 / 0x6d8f80: a fresh context, Self := the event's player (= the system's), Target := the planet
    // (Enemy := the opponent [port: no fogged leaf reads it, left unbound]).
    EvalContext c;
    c.self = player;
    c.target = static_cast<int32_t>(planet);
    Impl x(*this, c);
    const auto ip = static_cast<int32_t>(planet);
    const bool need_lock = cache_.locking_needed();
    const std::vector<FoggedInfo>& fogged = fogged_table();
    thread_local std::vector<LeafCache::value_type*> nodes;
    thread_local CacheKey lo;
    for (const FoggedInfo& info : fogged) {
        if ((info.fog & recompute) == 0) continue;
        CacheShard& sh = cache_.shards[info.shard_idx];
        nodes.clear();
        {
            std::unique_lock<std::mutex> lock(sh.mu, std::defer_lock);
            if (need_lock) lock.lock();
            if (sh.entries.empty()) continue;
            lo.leaf = info.key;
            lo.leaf_hash = info.leaf_hash;
            lo.inst = ip;
            lo.self = player;
            lo.params.clear();
            lo.params_hash = 0;
            for (auto it = sh.entries.lower_bound(lo);
                 it != sh.entries.end() && it->first.leaf_hash == info.leaf_hash && it->first.leaf == info.key &&
                 it->first.inst == ip && it->first.self == player;
                 ++it) {
                nodes.push_back(&*it);
                if (nodes.size() > kRecomputeMaxEntries) break;
            }
        }
        if (nodes.empty() || nodes.size() > kRecomputeMaxEntries) continue;
        for (LeafCache::value_type* nd : nodes) {
            x.force_node = nd;
            x.cur_params_data = nd->second.params.data();
            x.cur_param_uid = nd->second.param_uid;
            double v = 0.0;
            (void)x.resolve_target(planet, info.path, nd->second.params, v, info.path_hash);  // success stores value+stamp NOW
        }
        x.force_node = nullptr;
        x.cur_params_data = nullptr;
        x.cur_param_uid = 0;
    }
}

void GalacticSimTokenResolver::refresh_visibility_batch(std::span<const size_t> active_players,
                                                        const std::vector<std::vector<PlanetIndex>>& per_player,
                                                        const ParallelFor& pf) {
    struct RefreshJob {
        PlanetIndex planet = 0;
        uint16_t fog_idx = 0;
        uint8_t was_crc_ready = 0;
        uint8_t stored = 0;
        LeafCache::value_type* node = nullptr;
    };
    const std::vector<FoggedInfo>& fogged = fogged_table();
    const size_t n_planets = sim_->planets().size();
    thread_local std::vector<std::vector<RefreshJob>> player_jobs;
    thread_local std::vector<LeafCache::value_type*> tmp_nodes;
    thread_local std::vector<uint8_t> seen_planet;
    thread_local std::vector<PlanetIndex> touched_planets;
    thread_local std::vector<size_t> active_idx;
    thread_local CacheKey lo;
    player_jobs.resize(active_players.size());
    seen_planet.assign(n_planets, 0);
    touched_planets.clear();
    active_idx.clear();
    size_t total_jobs = 0;
    bool any_force_job = false;

    // Phase 1 (serial, zero shard locks): update visible_ bits and gather all fogged cache nodes in exact
    // (planet, fog_order) order, then pre-warm planet_income() and planet_force_summary() so Phase 2
    // workers never contend on CacheShard::mu, FunctionMemo::graph_mu, or FunctionMemo::force_mu.
    {
        const SerialGuard serial(*this);
        for (size_t idx = 0; idx < active_players.size(); ++idx) {
            const size_t q = active_players[idx];
            const auto pq = static_cast<int32_t>(q);
            std::vector<uint32_t>& row = visible_[q];
            std::vector<RefreshJob>& jobs = player_jobs[idx];
            jobs.clear();
            for (const PlanetIndex pi : per_player[q]) {
                const uint32_t mask = sim_->visibility_presence(pi, pq);
                const uint32_t recompute = (mask | row[pi]) & kFoggedBits;
                row[pi] = mask & kFoggedBits;
                if (recompute == 0) continue;
                const auto ip = static_cast<int32_t>(pi);
                for (size_t fi = 0; fi < fogged.size(); ++fi) {
                    const FoggedInfo& info = fogged[fi];
                    if ((info.fog & recompute) == 0) continue;
                    CacheShard& sh = cache_.shards[info.shard_idx];
                    if (sh.entries.empty()) continue;
                    tmp_nodes.clear();
                    lo.leaf = info.key;
                    lo.leaf_hash = info.leaf_hash;
                    lo.inst = ip;
                    lo.self = pq;
                    lo.params.clear();
                    lo.params_hash = 0;
                    for (auto it = sh.entries.lower_bound(lo);
                         it != sh.entries.end() && it->first.leaf_hash == info.leaf_hash && it->first.leaf == info.key &&
                         it->first.inst == ip && it->first.self == pq;
                         ++it) {
                        tmp_nodes.push_back(&*it);
                        if (tmp_nodes.size() > kRecomputeMaxEntries) break;
                    }
                    if (tmp_nodes.empty() || tmp_nodes.size() > kRecomputeMaxEntries) continue;
                    if (!seen_planet[pi]) {
                        seen_planet[pi] = 1;
                        touched_planets.push_back(pi);
                    }
                    if (info.is_force) any_force_job = true;
                    for (LeafCache::value_type* nd : tmp_nodes) {
                        jobs.push_back(RefreshJob{pi, static_cast<uint16_t>(fi),
                                                  static_cast<uint8_t>(nd->second.crc_ready ? 1u : 0u), 0u, nd});
                    }
                }
            }
            if (!jobs.empty()) {
                active_idx.push_back(idx);
                total_jobs += jobs.size();
            }
        }
        if (total_jobs == 0) return;
        EvalContext warm_ctx;
        const Impl warm(*this, warm_ctx);
        for (const PlanetIndex pi : touched_planets) (void)warm.planet_income(pi);
        if (any_force_job) {
            const auto planets = sim_->planets();
            for (size_t pi = 0; pi < planets.size(); ++pi)
                if (planets[pi].is_planet) (void)warm.planet_force_summary(pi);
        } else {
            for (const PlanetIndex pi : touched_planets) (void)warm.planet_force_summary(pi);
        }
    }

    // Phase 2: recompute each player's disjoint (self == q) fogged nodes with defer_dirty = true (zero
    // CacheShard::mu contention). Fan out only when work amortizes thread wakeup.
    constexpr size_t kRefreshParallelMinJobs = 64;  // limit: guard (amortize ParallelFor wakeup over fogged recomputes)
    const auto run_player = [this, &active_players, &fogged](size_t idx, std::vector<RefreshJob>& jobs) {
        const auto pq = static_cast<int32_t>(active_players[idx]);
        EvalContext c;
        c.self = pq;
        Impl x(*this, c);
        x.defer_dirty = true;
        for (RefreshJob& job : jobs) {
            c.target = static_cast<int32_t>(job.planet);
            x.force_node = job.node;
            x.cur_params_data = job.node->second.params.data();
            x.cur_param_uid = job.node->second.param_uid;
            bool stored = false;
            x.force_stored = &stored;
            double v = 0.0;
            const FoggedInfo& info = fogged[job.fog_idx];
            (void)x.resolve_target(job.planet, info.path, job.node->second.params, v, info.path_hash);
            job.stored = stored ? 1u : 0u;
        }
    };
    if (active_idx.size() >= 2 && total_jobs >= kRefreshParallelMinJobs && pf) {
        auto& pj = player_jobs;
        const auto& ai = active_idx;
        const ParallelGuard parallel(*this);
        pf(static_cast<uint32_t>(ai.size()), 1, [&run_player, &ai, &pj](uint32_t b, uint32_t e) {
            for (uint32_t k = b; k < e; ++k) {
                const size_t idx = ai[k];
                run_player(idx, pj[idx]);
            }
        });
    } else {
        const SerialGuard serial(*this);
        for (const size_t idx : active_idx) run_player(idx, player_jobs[idx]);
    }

    // Phase 3 (serial, zero shard locks): append previously crc_ready stored nodes to each shard's dirty list.
    const SerialGuard serial(*this);
    for (const size_t idx : active_idx) {
        for (const RefreshJob& job : player_jobs[idx]) {
            if (job.stored && job.was_crc_ready)
                cache_.shards[shard_of(job.node->first.leaf_hash)].dirty.emplace_back(&job.node->first, &job.node->second);
        }
    }
}

}  // namespace alamo::ai
