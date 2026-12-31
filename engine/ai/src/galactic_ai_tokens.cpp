// Galactic AI perception tokens on the S3 GalacticSim (see galactic_ai_tokens.hpp). The rule of every leaf is
// legacy docs/re/AI_GALACTIC_TOKENS.md; [port] marks a stand-in for data the port does not have.
#include "galactic_ai_tokens_impl.hpp"

#include <cstring>

namespace alamo::ai {

namespace token_detail {
thread_local bool t_cache_uncounted = false;  // GalacticSimTokenResolver::Uncounted
thread_local uint64_t t_leaf_reads = 0;  // top-level cached leaf reads under a probe (evaluate_function's hit credit)
thread_local bool* t_probe = nullptr;      // the live CachedProbe's flag
thread_local bool* t_token_cached = nullptr;  // resolve(): set when the token's own leaf is a cached one
thread_local int32_t t_leaf_depth = 0;     // leaf() computes in progress (a nested leaf is part of its parent's value)
}  // namespace token_detail

// ================================================================ resolver

GalacticSimTokenResolver::LeafStore::LeafStore() : param_memo(std::make_unique<ParamMemo>()) {}
GalacticSimTokenResolver::LeafStore::~LeafStore() = default;

GalacticSimTokenResolver::GalacticSimTokenResolver(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                                   Hooks hooks)
    : sim_(&sim), types_(types), hooks_(std::move(hooks)) {}

GalacticSimTokenResolver::~GalacticSimTokenResolver() = default;

void GalacticSimTokenResolver::set_category_enum(const objects::EnumConverter* categories) {
    if (categories_ != categories) {
        categories_ = categories;
        cache_.param_memo->clear_keys();
    }
    ++epoch_;
}

uint64_t GalacticSimTokenResolver::direct_param_set_id() const noexcept {
    return cache_.param_memo->direct_set_id.load(std::memory_order_acquire);
}

uint32_t GalacticSimTokenResolver::params_id(std::string_view key) const {
    if (key.empty()) return 0;
    ParamMemo& pm = *cache_.param_memo;
    const bool need_lock = cache_.locking_needed();
    {
        std::shared_lock<std::shared_mutex> lock(pm.id_mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (const auto it = pm.id_map.find(key); it != pm.id_map.end()) return it->second;
    }
    std::unique_lock<std::shared_mutex> lock(pm.id_mu, std::defer_lock);
    if (need_lock) lock.lock();
    if (const auto it = pm.id_map.find(key); it != pm.id_map.end()) return it->second;
    pm.id_strings.emplace_back(key);
    const auto next = static_cast<uint32_t>(pm.id_strings.size());
    pm.id_map.emplace(std::string_view(pm.id_strings.back()), next);
    return next;
}

void GalacticSimTokenResolver::index_all() {
    cache_.param_memo->clear_all();
    for (IndexShard& ix : cache_.index) ix.map.clear();
    for (CacheShard& sh : cache_.shards) {
        for (auto& node : sh.entries) {
            const LeafIndexKey ik{node.first.leaf, node.first.inst, node.first.self, params_id(node.first.params)};
            const size_t h = LeafIndexHash{}(ik);
            cache_.index[index_shard_of(h)].map.emplace(ik, h, &node);
        }
    }
}

void GalacticSimTokenResolver::clear_cache() {
    for (IndexShard& ix : cache_.index) {
        std::lock_guard<std::shared_mutex> lock(ix.mu);
        ix.map.clear();
    }
    for (CacheShard& sh : cache_.shards) {
        std::lock_guard<std::mutex> lock(sh.mu);
        sh.entries.clear();
        sh.dirty.clear();
        sh.reset_chunks();
    }
    cache_.prepare_dirty.clear();
    cache_.prepare_dirty.shrink_to_fit();
    cache_.param_memo->clear_all();
    cache_.param_memo->scratch.clear_and_shrink();
    ++epoch_;
}

void GalacticSimTokenResolver::function_memo_clear() const {
    const bool need_lock = cache_.locking_needed();
    uint64_t mask = fmemo_.nonempty_mask.exchange(0, std::memory_order_acq_rel);
    while (mask != 0) {
        const unsigned idx = static_cast<unsigned>(std::countr_zero(mask));
        mask &= mask - 1;
        FunctionMemo::Shard& sh = fmemo_.shards[idx];
        std::unique_lock<std::shared_mutex> lock(sh.mu, std::defer_lock);
        if (need_lock) lock.lock();
        sh.map.clear();
    }
    const bool clear_owned = fmemo_.owned_planets_ready.load(std::memory_order_relaxed);
    if (!fmemo_.connectivity_cache.empty() || !fmemo_.islands_cache.empty() || fmemo_.planet_income_dirty || clear_owned) {
        std::unique_lock<std::shared_mutex> lock(fmemo_.graph_mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (!fmemo_.connectivity_cache.empty()) fmemo_.connectivity_cache.clear();
        if (!fmemo_.islands_cache.empty()) fmemo_.islands_cache.clear();
        if (fmemo_.planet_income_dirty) {
            std::fill(fmemo_.planet_income_ready.begin(), fmemo_.planet_income_ready.end(), uint8_t{0});
            fmemo_.planet_income_dirty = false;
        }
        if (clear_owned) {
            for (auto& v : fmemo_.owned_planets) v.clear();
            fmemo_.total_planets = 0;
            fmemo_.owned_planets_ready.store(false, std::memory_order_relaxed);
        }
    }
}

uint64_t GalacticSimTokenResolver::sync_function_memo() const {
    // None of frame_stable_token()'s uncached leaves read ObjectStore directly (all mutable state they depend on is
    // covered by galaxy_meta_gen(), frame, or resolver epoch_), so fleet detaches/creates (FreeStore.Move_Object)
    // do not invalidate FunctionMemo mid-tick, while any ownership/structure/queue/relation/stat mutation bumps
    // galaxy_meta_gen() and clears FunctionMemo in O(1) without scanning every planet.
    const int64_t fr = sim_->frame();
    const uint64_t ep = epoch_;
    const uint64_t mg = sim_->galaxy_meta_gen();
    if (fr == fmemo_.guard_frame && ep == fmemo_.guard_epoch && mg == fmemo_.guard_meta_gen)
        return fmemo_.guard_clears;
    fmemo_.guard_frame = fr;
    fmemo_.guard_epoch = ep;
    fmemo_.guard_meta_gen = mg;
    function_memo_clear();
    return ++fmemo_.guard_clears;
}

void GalacticSimTokenResolver::ensure_auto_random_free(const EquationSet& set) const {
    if (fmemo_.auto_set == &set && fmemo_.auto_set_size == set.size()) return;
    const size_t n = set.size();
    fmemo_.auto_random_free.assign(n, 0);
    std::vector<uint8_t> state(n, 0);  // 0 = unvisited, 1 = visiting, 2 = done
    auto visit = [&](auto&& self, uint32_t i) -> bool {
        if (i >= n) return false;
        if (state[i] == 2) return fmemo_.auto_random_free[i] != 0;
        if (state[i] == 1) return false;
        state[i] = 1;
        const Equation& e = set.equation(i);
        bool ok = e.parsed && !e.expr.empty();
        for (const ExprNode& nd : e.expr.nodes) {
            if (!ok) break;
            if (nd.op == Op::Random || nd.op == Op::Script) {
                ok = false;
            } else if (nd.op == Op::Function) {
                ok = nd.ref != kUnresolved && self(self, nd.ref);
            }
        }
        fmemo_.auto_random_free[i] = ok ? 1 : 0;
        state[i] = 2;
        return ok;
    };
    for (uint32_t i = 0; i < n; ++i) visit(visit, i);
    fmemo_.auto_set = &set;
    fmemo_.auto_set_size = n;
}

GalacticSimTokenResolver::Uncounted::Uncounted() : prev_(t_cache_uncounted) { t_cache_uncounted = true; }
GalacticSimTokenResolver::Uncounted::~Uncounted() { t_cache_uncounted = prev_; }

GalacticSimTokenResolver::CachedProbe::CachedProbe() : prev_(t_probe) { t_probe = &all_; }
GalacticSimTokenResolver::CachedProbe::~CachedProbe() {
    t_probe = prev_;
    if (prev_ && !all_) *prev_ = false;
}

uint64_t GalacticSimTokenResolver::cache_hits() const {
    return hits_.load(std::memory_order_relaxed);
}

// Planet evaluator neighbours (0x661da0) [H]: every other planet within GC+0x108 (3-D) or joined by a campaign trade route
// (0x3f7b30: the planet's trade-route list, docs/re/PLANET_TRADE_ROUTE_LIST.md).
void GalacticSimTokenResolver::build_neighbours() {
    const auto planets = sim_->planets();
    const GalaxyMap& m = sim_->map();
    const size_t n = planets.size();
    neighbours_.assign(n, {});
    for (size_t i = 0; i < n; ++i) {
        if (!planets[i].is_planet) continue;
        for (size_t j = 0; j < n; ++j) {
            if (j == i || !planets[j].is_planet) continue;
            const double dx = static_cast<double>(planets[i].position.x) - planets[j].position.x;
            const double dy = static_cast<double>(planets[i].position.y) - planets[j].position.y;
            const double dz = static_cast<double>(planets[i].position.z) - planets[j].position.z;
            bool near = std::sqrt(dx * dx + dy * dy + dz * dz) <= fleet_distance(*sim_);
            for (const uint32_t rt : planets[i].links)
                near = near || (rt < m.routes.size() && ((m.routes.point_a[rt] == i && m.routes.point_b[rt] == j) ||
                                                        (m.routes.point_b[rt] == i && m.routes.point_a[rt] == j)));
            if (near) neighbours_[i].push_back(static_cast<uint32_t>(j));
        }
    }
}

void GalacticSimTokenResolver::refresh(int32_t frame, int64_t logic_frame, const ParallelFor& pf) {
    ++epoch_;  // CachedProbe: entries may change here
    frame_ = frame;
    logic_frame_ = logic_frame >= 0 ? static_cast<int32_t>(logic_frame) : frame;
    hooks_.refresh_story(static_cast<uint32_t>(logic_frame_));
    for (std::vector<int32_t>& s : player_stamps_)
        if (s.size() < sim_->players().size()) s.resize(sim_->players().size(), -1);
    const auto planets = sim_->planets();
    const size_t n = planets.size();
    bool setup = false;
    if (neighbours_.size() != n) {
        setup = true;
        build_neighbours();
        stamp_space_.assign(n, -1);
        stamp_ground_.assign(n, -1);
        stamp_conversion_.assign(n, -1);
        stamp_corruption_.assign(n, 0);  // D+0x2F0 [M: starts at frame 0]
        last_owner_.assign(n, gal::kNoPlayer);
        last_corruption_.assign(n, gal::kCorruptionNone);
        last_battle_.assign(n, 0);
        for (size_t i = 0; i < n; ++i) {
            last_owner_[i] = planets[i].owner;
            last_corruption_[i] = planets[i].corruption;
        }
    }
    // Event stamps: 0x1A conversion here [H]; 0x12 space / 0x14 ground conflict in observe_conflicts.
    const objects::ObjectStore& st = sim_->store();
    ParamMemo::RefreshScratch& scratch = cache_.param_memo->scratch;
    std::vector<uint8_t>& owner_changed = scratch.owner_changed;
    owner_changed.assign(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const gal::PlanetState& ps = planets[i];
        if (ps.owner != last_owner_[i]) {
            stamp_conversion_[i] = frame;
            last_owner_[i] = ps.owner;
            owner_changed[i] = 1;
        }
        if (ps.corruption != last_corruption_[i]) {
            stamp_corruption_[i] = frame;
            last_corruption_[i] = ps.corruption;
        }
        // bkg3 t04 (AI_GALACTIC_TOKENS §8.2 [H]): signals 0x12 / 0x14 are raised at battle END (0x2a7580), so the space and
        // ground stamps are written from the conflict log (observe_conflicts), not from the conflict flag's rising edge
        // (which a battle resolved inside one galactic tick never shows: the stamps stayed at 'never' in headless runs).
        const uint8_t battle = ps.in_battle ? 1 : 0;
        last_battle_[i] = battle;
    }
    // q6 t18 (AI_GALACTIC_TOKENS §9.9): the presence fold's visibility signal 0xE, planet order, players in id order:
    //   * galaxy setup (0x295cf0 -> 0x2b5a30, the first refresh): every planet, every AI player;
    //   * a planet owner change (0x3fb040): every AI player;
    //   * units landing (0x4f3430 / 0x4f40c0): the owner of each unit new on the surface since the last refresh [M: a unit
    //     spawned on the surface counts too; the port has no landing signal].
    // The port reads the state once per frame (before the AI services), so several events of one frame are one signal.
    if (last_surface_.size() != n) last_surface_.assign(n, {});
    const auto players = sim_->players();
    const size_t pn = players.size();
    std::vector<int32_t>& now_surface = scratch.now_surface;
    std::vector<uint8_t>& landed = scratch.landed;
    landed.assign(pn, 0);
    std::vector<std::vector<PlanetIndex>>& per_player = scratch.per_player;
    per_player.resize(pn);
    for (auto& v : per_player) v.clear();
    for (size_t i = 0; i < n; ++i) {
        now_surface.clear();
        for (const ObjectHandle u : planets[i].surface)
            if (st.alive(u)) now_surface.push_back(st.id(u));
        std::sort(now_surface.begin(), now_surface.end());
        bool any_landed = false;
        if (setup) {
            last_surface_[i] = now_surface;
        } else if (now_surface != last_surface_[i]) {
            std::fill(landed.begin(), landed.end(), uint8_t{0});
            const std::vector<int32_t>& before = last_surface_[i];
            for (const ObjectHandle u : planets[i].surface) {
                if (!st.alive(u) || std::binary_search(before.begin(), before.end(), st.id(u))) continue;
                const int32_t o = st.owner(u);
                if (o >= 0 && static_cast<size_t>(o) < pn) {
                    landed[static_cast<size_t>(o)] = 1;
                    any_landed = true;
                }
            }
            last_surface_[i] = now_surface;
        }
        if (!planets[i].is_planet) continue;
        const auto pi = static_cast<PlanetIndex>(i);
        if (setup || owner_changed[i]) {
            for (size_t q = 0; q < pn; ++q)
                if (players[q].ai) per_player[q].push_back(pi);
        } else if (any_landed) {
            for (size_t q = 0; q < pn; ++q)
                if (landed[q] && players[q].ai) per_player[q].push_back(pi);
        }
    }
    std::vector<size_t>& active_players = scratch.active_players;
    active_players.clear();
    for (size_t q = 0; q < pn; ++q)
        if (!per_player[q].empty()) active_players.push_back(q);
    if (active_players.empty()) return;
    ++epoch_;  // CachedProbe: entries may change here
    sync_function_memo();
    if (visible_.size() < pn) visible_.resize(pn);
    for (const size_t q : active_players)
        if (visible_[q].size() < n) visible_[q].resize(n, 0u);
    refresh_visibility_batch(active_players, per_player, pf);
}

bool GalacticSimTokenResolver::implements(Root root, std::span<const TokenId> path, const TokenTable& tokens) const {
    std::string k;
    for (const TokenId id : path) {
        if (!k.empty()) k += '.';
        k += ai_upper_copy(tokens.name(id));
    }
    return path_registered(root, k);
}

bool GalacticSimTokenResolver::resolve_script(const EvalContext& ctx, std::string_view name, std::span<const Param> params,
                                              double& out) const {
    return hooks_.script && hooks_.script(ctx, name, params, out);
}

bool GalacticSimTokenResolver::dispatches(const EvalContext& ctx, Root root, std::string_view path) const {
    bool unmatched = false;
    double out = 0.0;
    switch (root) {
        case Root::Self:
        case Root::Human:
        case Root::Enemy: {
            Impl x(*this, ctx);
            x.unmatched = &unmatched;
            const int32_t p = root == Root::Self ? ctx.self : root == Root::Human ? ctx.human : ctx.enemy;
            (void)x.resolve_player(p, path, {}, out);
            break;
        }
        case Root::Target:
        case Root::Location: {
            Impl x(*this, ctx);
            x.unmatched = &unmatched;
            if (!x.valid_planet(ctx.target)) return false;
            (void)x.resolve_target(static_cast<size_t>(ctx.target), path, {}, out);
            break;
        }
        case Root::Game: {
            Impl x(*this, ctx);
            x.unmatched = &unmatched;
            (void)x.resolve_game(path, {}, out);
            break;
        }
    }
    return !unmatched;
}

namespace {
// The parser's key, or the path's names upper-cased and joined (resolve_token's rule).
std::string key_of(const TokenRef& token) {
    if (!token.key.empty() || !token.tokens) return std::string(token.key);
    std::string built;
    for (const TokenId id : token.path) {
        if (!built.empty()) built += '.';
        built += ai_upper_copy(token.tokens->name(id));
    }
    return built;
}
// The uncached tokens a CachedProbe still counts as reusable: they read only static map/type data, hooks (epoch_),
// refresh stamps (epoch_), or planet/player fields guarded by galaxy_fingerprint() + object-store stamp.
bool frame_stable_token(Root root, std::string_view k, uint32_t kh) {
    const uint32_t h = kh != 0 ? kh : token_key_hash(k);
    switch (root) {
        case Root::Game:
            switch (h) {
                case token_key_hash("AGE"): return k == "AGE";
                case token_key_hash("TIMELINE"): return k == "TIMELINE";
                case token_key_hash("ISSETUPPHASE"): return k == "ISSETUPPHASE";
                case token_key_hash("ISLANDCONTROLGAME"): return k == "ISLANDCONTROLGAME";
                case token_key_hash("ISCAMPAIGNGAME"): return k == "ISCAMPAIGNGAME";
                case token_key_hash("ISSTORYCAMPAIGN"): return k == "ISSTORYCAMPAIGN";
                case token_key_hash("INTERVENTIONSENABLED"): return k == "INTERVENTIONSENABLED";
                default: return false;
            }
        case Root::Self:
        case Root::Enemy:
        case Root::Human:
            switch (h) {
                case token_key_hash("ISFACTION"): return k == "ISFACTION";
                case token_key_hash("TECHLEVEL"): return k == "TECHLEVEL";
                case token_key_hash("ISDIFFICULTY"): return k == "ISDIFFICULTY";
                case token_key_hash("WORSTISLANDFRACTIONOFLARGEST"): return k == "WORSTISLANDFRACTIONOFLARGEST";
                case token_key_hash("AVERAGEAGEOFSPACEINTELLIGENCE"): return k == "AVERAGEAGEOFSPACEINTELLIGENCE";
                case token_key_hash("AVERAGEAGEOFGROUNDINTELLIGENCE"): return k == "AVERAGEAGEOFGROUNDINTELLIGENCE";
                case token_key_hash("TIMESINCESPACEDEFENDER"): return k == "TIMESINCESPACEDEFENDER";
                case token_key_hash("TIMESINCESPACEATTACKER"): return k == "TIMESINCESPACEATTACKER";
                case token_key_hash("TIMESINCEGROUNDDEFENDER"): return k == "TIMESINCEGROUNDDEFENDER";
                case token_key_hash("TIMESINCEGROUNDATTACKER"): return k == "TIMESINCEGROUNDATTACKER";
                default: return false;
            }
        case Root::Target:
        case Root::Location:
            switch (h) {
                case token_key_hash("ISFACTION"): return k == "ISFACTION";
                case token_key_hash("OWNER.ISFACTION"): return k == "OWNER.ISFACTION";
                case token_key_hash("TYPE.ISTYPE"): return k == "TYPE.ISTYPE";
                case token_key_hash("TYPE.TOKEN"): return k == "TYPE.TOKEN";
                case token_key_hash("ISSURFACEACCESSIBLE"): return k == "ISSURFACEACCESSIBLE";
                case token_key_hash("ISBUILDING"): return k == "ISBUILDING";
                case token_key_hash("STARBASELEVEL"): return k == "STARBASELEVEL";
                case token_key_hash("STARBASELEVELUNNORMALIZED"): return k == "STARBASELEVELUNNORMALIZED";
                case token_key_hash("HASSTARBASEOFLEVEL"): return k == "HASSTARBASEOFLEVEL";
                case token_key_hash("GROUNDBASELEVEL"): return k == "GROUNDBASELEVEL";
                case token_key_hash("GROUNDBASELEVELUNNORMALIZED"): return k == "GROUNDBASELEVELUNNORMALIZED";
                case token_key_hash("HASGROUNDBASEOFLEVEL"): return k == "HASGROUNDBASEOFLEVEL";
                case token_key_hash("MAXSTARBASELEVEL"): return k == "MAXSTARBASELEVEL";
                case token_key_hash("MAXSTARBASELEVELUNNORMALIZED"): return k == "MAXSTARBASELEVELUNNORMALIZED";
                case token_key_hash("MAXGROUNDBASELEVEL"): return k == "MAXGROUNDBASELEVEL";
                case token_key_hash("MAXGROUNDBASELEVELUNNORMALIZED"): return k == "MAXGROUNDBASELEVELUNNORMALIZED";
                case token_key_hash("MAXSTRUCTURESLOTS"): return k == "MAXSTRUCTURESLOTS";
                case token_key_hash("MAXSTRUCTURESLOTSUNNORMALIZED"): return k == "MAXSTRUCTURESLOTSUNNORMALIZED";
                case token_key_hash("OPENSTRUCTURESLOTSUNNORMALIZED"): return k == "OPENSTRUCTURESLOTSUNNORMALIZED";
                case token_key_hash("CONNECTSISOLATEDPLANETSBYFORCE"): return k == "CONNECTSISOLATEDPLANETSBYFORCE";
                case token_key_hash("CONNECTSISOLATEDPLANETSBYLENGTH"): return k == "CONNECTSISOLATEDPLANETSBYLENGTH";
                case token_key_hash("CONNECTSLARGESTISLANDS"): return k == "CONNECTSLARGESTISLANDS";
                case token_key_hash("ISHUMANCONTROLLED"): return k == "ISHUMANCONTROLLED";
                case token_key_hash("TARGETPLAYERID"): return k == "TARGETPLAYERID";
                case token_key_hash("TARGETPOLITICALCONTROL"): return k == "TARGETPOLITICALCONTROL";
                case token_key_hash("HASCREDITSIPHON"): return k == "HASCREDITSIPHON";
                case token_key_hash("RETAINSRESIDUALINFLUENCE"): return k == "RETAINSRESIDUALINFLUENCE";
                case token_key_hash("HASINDIGENOUSUNITS"): return k == "HASINDIGENOUSUNITS";
                case token_key_hash("TIMESINCECONVERSION"): return k == "TIMESINCECONVERSION";
                case token_key_hash("TIMESINCECORRUPTIONCHANGE"): return k == "TIMESINCECORRUPTIONCHANGE";
                case token_key_hash("TIMESINCESPACECONFLICT"): return k == "TIMESINCESPACECONFLICT";
                case token_key_hash("TIMESINCEGROUNDCONFLICT"): return k == "TIMESINCEGROUNDCONFLICT";
                case token_key_hash("OWNER.TIMESINCESPACEDEFENDER"): return k == "OWNER.TIMESINCESPACEDEFENDER";
                case token_key_hash("OWNER.TIMESINCESPACEATTACKER"): return k == "OWNER.TIMESINCESPACEATTACKER";
                case token_key_hash("OWNER.TIMESINCEGROUNDDEFENDER"): return k == "OWNER.TIMESINCEGROUNDDEFENDER";
                case token_key_hash("OWNER.TIMESINCEGROUNDATTACKER"): return k == "OWNER.TIMESINCEGROUNDATTACKER";
                case token_key_hash("ENEMYFORCE.SPACETOTAL.TIMELASTSEEN"): return k == "ENEMYFORCE.SPACETOTAL.TIMELASTSEEN";
                case token_key_hash("ENEMYFORCE.SPACETOTAL.TIMELASTSEENUNNORMALIZED"):
                    return k == "ENEMYFORCE.SPACETOTAL.TIMELASTSEENUNNORMALIZED";
                case token_key_hash("ENEMYFORCE.GROUNDTOTAL.TIMELASTSEEN"): return k == "ENEMYFORCE.GROUNDTOTAL.TIMELASTSEEN";
                case token_key_hash("ENEMYFORCE.GROUNDTOTAL.TIMELASTSEENUNNORMALIZED"):
                    return k == "ENEMYFORCE.GROUNDTOTAL.TIMELASTSEENUNNORMALIZED";
                case token_key_hash("FRIENDLYFORCE.SPACETOTAL.TIMELASTSEEN"): return k == "FRIENDLYFORCE.SPACETOTAL.TIMELASTSEEN";
                case token_key_hash("FRIENDLYFORCE.SPACETOTAL.TIMELASTSEENUNNORMALIZED"):
                    return k == "FRIENDLYFORCE.SPACETOTAL.TIMELASTSEENUNNORMALIZED";
                case token_key_hash("FRIENDLYFORCE.GROUNDTOTAL.TIMELASTSEEN"): return k == "FRIENDLYFORCE.GROUNDTOTAL.TIMELASTSEEN";
                case token_key_hash("FRIENDLYFORCE.GROUNDTOTAL.TIMELASTSEENUNNORMALIZED"):
                    return k == "FRIENDLYFORCE.GROUNDTOTAL.TIMELASTSEENUNNORMALIZED";
                default: return k.starts_with("HINTS.");
            }
    }
    return false;
}
}  // namespace

bool GalacticSimTokenResolver::resolve(const EvalContext& ctx, const TokenRef& token, double& out) const {
    if (!t_probe) return resolve_token(ctx, token, out);
    bool cached = false;  // CachedProbe: did this token's value come from a cached leaf?
    bool* const outer = std::exchange(t_token_cached, &cached);
    const bool ok = resolve_token(ctx, token, out);
    t_token_cached = outer;
    if (cached) ++t_leaf_reads;
    else {
        const std::string built = token.key.empty() ? key_of(token) : std::string();
        const std::string_view k = token.key.empty() ? std::string_view(built) : token.key;
        if (!frame_stable_token(token.root, k, token.key_hash)) *t_probe = false;
    }
    return ok;
}

bool GalacticSimTokenResolver::evaluate_function(const EvalContext& ctx, uint32_t ref, FunctionRun run, void* state,
                                                 double& out) const {
    if (!fmemo_.on || ref >= fmemo_.random_free.size() || !fmemo_.random_free[ref]) return run(state, out);
    const FunctionMemo::Key key{ref, ctx.self, ctx.target, ctx.enemy, ctx.human, ctx.location};
    const size_t shard_idx = (static_cast<uint64_t>(FunctionMemo::KeyHash{}(key)) >> 58) & (FunctionMemo::kMemoShards - 1);
    FunctionMemo::Shard& sh = fmemo_.shards[shard_idx];
    const bool need_lock = cache_.locking_needed();
    uint64_t leaves = 0;
    bool found = false;
    {
        std::shared_lock<std::shared_mutex> lock(sh.mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (const auto it = sh.map.find(key); it != sh.map.end()) {
            out = it->second.value;  // its tokens were all cached rows or frame-stable: the calling probe stays as it is
            leaves = it->second.leaves;
            found = true;
        }
    }
    if (found) {
        t_leaf_reads += leaves;
        if (!t_cache_uncounted) hits_.fetch_add(leaves, std::memory_order_relaxed);  // every one of those reads would hit now
        return true;
    }
    bool ok = false, keep = false;
    const uint64_t reads0 = t_leaf_reads;
    {
        const CachedProbe probe;  // an uncached token clears the caller's probe too
        ok = run(state, out);
        keep = ok && probe.all_cached();
    }
    if (keep) {
        std::unique_lock<std::shared_mutex> lock(sh.mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (sh.map.emplace(key, FunctionMemo::Kept{out, t_leaf_reads - reads0}).second) {
            const uint64_t bit = uint64_t{1} << shard_idx;
            if ((fmemo_.nonempty_mask.load(std::memory_order_relaxed) & bit) == 0)
                fmemo_.nonempty_mask.fetch_or(bit, std::memory_order_relaxed);
        }
    }
    return ok;
}

EvalResult GalacticSimTokenResolver::evaluate_equation(const EquationSet& set, uint32_t equation, const EvalContext& ctx) const {
    if (equation >= set.size() || !set.equation(equation).parsed || set.equation(equation).expr.empty())
        return evaluate(set, equation, ctx, *this);
    const bool serial = cache_.parallel_depth == 0;
    if (serial) ++cache_.serial_depth;
    struct SerialRelease {
        LeafStore& c;
        bool active;
        ~SerialRelease() {
            if (active) --c.serial_depth;
        }
    } serial_release{cache_, serial};
    if (serial) {
        sync_function_memo();
        ensure_auto_random_free(set);
    }
    const bool can_memo = equation < fmemo_.auto_random_free.size() && fmemo_.auto_random_free[equation] != 0;
    const FunctionMemo::Key key{equation, ctx.self, ctx.target, ctx.enemy, ctx.human, ctx.location};
    const size_t shard_idx = (static_cast<uint64_t>(FunctionMemo::KeyHash{}(key)) >> 58) & (FunctionMemo::kMemoShards - 1);
    FunctionMemo::Shard& sh = fmemo_.shards[shard_idx];
    const bool need_lock = cache_.locking_needed();
    if (can_memo) {
        double val = 0.0;
        uint64_t leaves = 0;
        bool found = false;
        {
            std::shared_lock<std::shared_mutex> lock(sh.mu, std::defer_lock);
            if (need_lock) lock.lock();
            if (const auto it = sh.map.find(key); it != sh.map.end()) {
                val = it->second.value;
                leaves = it->second.leaves;
                found = true;
            }
        }
        if (found) {
            t_leaf_reads += leaves;
            if (!t_cache_uncounted) hits_.fetch_add(leaves, std::memory_order_relaxed);
            EvalResult r;
            r.ok = true;
            r.value = val;
            return r;
        }
    }
    struct MemoScope {
        FunctionMemo& fm;
        bool active;
        bool prev_on;
        std::span<const uint8_t> prev_rf;
        MemoScope(FunctionMemo& m, bool enable)
            : fm(m), active(enable), prev_on(m.on), prev_rf(m.random_free) {
            if (active) {
                fm.random_free = fm.auto_random_free;
                fm.on = true;
            }
        }
        ~MemoScope() {
            if (active) {
                fm.on = prev_on;
                fm.random_free = prev_rf;
            }
        }
    } scope(fmemo_, serial && !fmemo_.auto_random_free.empty());
    if (!can_memo) return evaluate(set, equation, ctx, *this);
    const uint64_t reads0 = t_leaf_reads;
    bool keep = false;
    EvalResult r;
    {
        const CachedProbe probe;
        r = evaluate(set, equation, ctx, *this);
        keep = r.ok && probe.all_cached();
    }
    if (keep) {
        std::unique_lock<std::shared_mutex> lock(sh.mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (sh.map.emplace(key, FunctionMemo::Kept{r.value, t_leaf_reads - reads0}).second) {
            const uint64_t bit = uint64_t{1} << shard_idx;
            if ((fmemo_.nonempty_mask.load(std::memory_order_relaxed) & bit) == 0)
                fmemo_.nonempty_mask.fetch_or(bit, std::memory_order_relaxed);
        }
    }
    return r;
}

bool GalacticSimTokenResolver::resolve_sum(const EvalContext& ctx, const TokenRun& run, double& out, size_t& failed) const {
    const ExprNode& first = run.x->nodes[run.x->sums[run.node->sum_begin]];
    if (!run.node->sum_cache) return TokenResolver::resolve_sum(ctx, run, out, failed);
    const bool is_type = (first.root == Root::Target || first.root == Root::Location) && first.path_key == "TYPE.ISTYPE";
    const bool is_target_fac =
        (first.root == Root::Target || first.root == Root::Location) && (first.path_key == "ISFACTION" || first.path_key == "OWNER.ISFACTION");
    const bool is_player_fac =
        (first.root == Root::Self || first.root == Root::Enemy || first.root == Root::Human) && first.path_key == "ISFACTION";
    if (!is_type && !is_target_fac && !is_player_fac) return TokenResolver::resolve_sum(ctx, run, out, failed);
    if (is_target_fac || is_player_fac) {
        const auto& factions = sim_->rules().factions;
        constexpr uint32_t kUncounted = 0xFFFFFFFFu;
        constexpr uint32_t kInvalidTerm = 0xFFFFFFFEu;
        int32_t pl = -1;
        if (is_target_fac) {
            const int32_t at = first.root == Root::Location && ctx.location >= 0 ? ctx.location : ctx.target;
            if (at < 0 || static_cast<size_t>(at) >= sim_->planets().size() || !sim_->planets()[static_cast<size_t>(at)].is_planet)
                return TokenResolver::resolve_sum(ctx, run, out, failed);
            pl = sim_->planets()[static_cast<size_t>(at)].owner;
        } else {
            pl = first.root == Root::Self ? ctx.self : first.root == Root::Human ? ctx.human : ctx.enemy;
            if (pl < 0 || static_cast<size_t>(pl) >= sim_->players().size())
                return TokenResolver::resolve_sum(ctx, run, out, failed);
        }
        const uint32_t fac = (pl >= 0 && static_cast<size_t>(pl) < sim_->players().size())
                                 ? sim_->players()[static_cast<size_t>(pl)].faction
                                 : gal::kNoIndex;
        const size_t slot = fac < factions.size() ? static_cast<size_t>(fac) : factions.size();
        const size_t table_size = factions.size() + 1;
        uint32_t named = kUncounted;
        TokenSumCache& c = *run.node->sum_cache;
        if (c.owner.load(std::memory_order_acquire) == &factions && slot < c.owner_size)
            named = c.counts[slot].load(std::memory_order_relaxed);
        if (named == kUncounted) {
            std::lock_guard<std::mutex> lock(c.mu);
            if (c.owner.load(std::memory_order_relaxed) != &factions || c.owner_size != table_size) {
                c.counts = std::make_unique<std::atomic<uint32_t>[]>(table_size);
                for (size_t i = 0; i < table_size; ++i) c.counts[i].store(kUncounted, std::memory_order_relaxed);
                c.owner_size = table_size;
                c.owner.store(&factions, std::memory_order_release);
            }
            named = c.counts[slot].load(std::memory_order_relaxed);
            if (named == kUncounted) {
                uint32_t n = 0;
                bool bad = false;
                for (size_t i = 1; i < run.size(); ++i) {
                    const TokenRef tr = run.term(i);
                    const ParamResolvedRef pr_ref =
                        cache_.param_memo->resolved_memo(tr.params, sim_->rules(), tr.param_uid, tr.param_set_id);
                    if (!pr_ref->has_faction) {
                        bad = true;
                        break;
                    }
                    if (fac < factions.size() && pr_ref->has_faction_id(fac)) ++n;
                }
                named = bad ? kInvalidTerm : n;
                c.counts[slot].store(named, std::memory_order_relaxed);
            }
        }
        if (named == kInvalidTerm) return TokenResolver::resolve_sum(ctx, run, out, failed);
        double v0 = 0.0;
        if (!resolve(ctx, run.term(0), v0)) {
            failed = 0;
            return false;
        }
        out = out + v0;
        for (uint32_t i = 0; i < named; ++i) out = out + 1.0;
        if (named + 1 < run.size()) out = out + 0.0;
        return true;
    }
    double v0 = 0.0;
    if (!resolve(ctx, run.term(0), v0)) {
        failed = 0;
        return false;
    }
    out = out + v0;
    // the planet the first term read (resolve_token: Location falls back to the target) and its type, in range there
    const int32_t at = first.root == Root::Location && ctx.location >= 0 ? ctx.location : ctx.target;
    const uint32_t type = sim_->planets()[static_cast<size_t>(at)].type;
    const auto& types = sim_->rules().types;
    constexpr uint32_t kUncounted = 0xFFFFFFFFu;
    uint32_t named = kUncounted;
    TokenSumCache& c = *run.node->sum_cache;
    if (c.owner.load(std::memory_order_acquire) == &types && type < c.owner_size)
        named = c.counts[type].load(std::memory_order_relaxed);
    if (named == kUncounted) {
        std::lock_guard<std::mutex> lock(c.mu);
        if (c.owner.load(std::memory_order_relaxed) != &types || c.owner_size != types.size()) {
            c.counts = std::make_unique<std::atomic<uint32_t>[]>(types.size());
            for (size_t i = 0; i < types.size(); ++i) c.counts[i].store(kUncounted, std::memory_order_relaxed);
            c.owner_size = types.size();
            c.owner.store(&types, std::memory_order_release);
        }
        named = c.counts[type].load(std::memory_order_relaxed);
        if (named == kUncounted) {  // the first run on a planet of this type: how many of terms 1.. name it
            const std::string_view own = types[type].name;
            uint32_t n = 0;
            for (size_t i = 1; i < run.size(); ++i) {  // TYPE.ISTYPE's test, term by term
                bool hit = false;
                for (const Param& q : run.term(i).params) {
                    if (hit || !ai_iequal(q.name, "Parameter_Type")) continue;
                    if (q.value.kind == ParamValue::Kind::Enum) {
                        for (const std::string& e : q.value.enum_values) hit = hit || ai_iequal(own, e);
                    } else if (q.value.kind != ParamValue::Kind::Number) {
                        hit = ai_iequal(own, q.value.text);
                    }
                }
                n += hit ? 1u : 0u;
            }
            c.counts[type].store(n, std::memory_order_relaxed);
            named = n;
        }
    }
    // the other terms' values in any order give the same sum: 1.0 per naming term, and 0.0 changes only a -0.0
    for (uint32_t i = 0; i < named; ++i) out = out + 1.0;
    if (named + 1 < run.size()) out = out + 0.0;
    return true;
}

bool GalacticSimTokenResolver::resolve_token(const EvalContext& ctx, const TokenRef& token, double& out) const {
    if (!token.tokens) return false;
    std::string built;  // sp4a (S7): only for a token without the parser's key
    std::string_view key = token.key;
    uint32_t kh = token.key_hash;
    if (key.empty()) {
        for (const TokenId id : token.path) {
            if (!built.empty()) built += '.';
            built += ai_upper_copy(token.tokens->name(id));
        }
        key = built;
        kh = token_key_hash(key);
    }
    if (key.empty()) return false;
    switch (token.root) {
        case Root::Self:
        case Root::Human:
        case Root::Enemy: {
            const int32_t p = token.root == Root::Self ? ctx.self : token.root == Root::Human ? ctx.human : ctx.enemy;
            Impl x(*this, ctx);
            x.cur_params_data = token.params.data();
            x.cur_param_uid = token.param_uid;
            x.cur_param_set_id = token.param_set_id;
            return x.resolve_player(p, key, token.params, out, kh);
        }
        case Root::Target:
        case Root::Location: {
            EvalContext c = ctx;
            if (token.root == Root::Location) c.target = ctx.location >= 0 ? ctx.location : ctx.target;
            Impl x(*this, c);
            if (!x.valid_planet(c.target)) return false;
            x.cur_params_data = token.params.data();
            x.cur_param_uid = token.param_uid;
            x.cur_param_set_id = token.param_set_id;
            return x.resolve_target(static_cast<size_t>(c.target), key, token.params, out, kh);
        }
        case Root::Game: {
            Impl x(*this, ctx);
            x.cur_params_data = token.params.data();
            x.cur_param_uid = token.param_uid;
            x.cur_param_set_id = token.param_set_id;
            return x.resolve_game(key, token.params, out, kh);
        }
    }
    return false;
}

}  // namespace alamo::ai
