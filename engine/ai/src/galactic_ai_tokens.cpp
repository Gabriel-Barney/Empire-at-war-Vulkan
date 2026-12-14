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

GalacticSimTokenResolver::GalacticSimTokenResolver(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                                   Hooks hooks)
    : sim_(&sim), types_(types), hooks_(std::move(hooks)) {}

uint32_t GalacticSimTokenResolver::params_id(const std::string& key) {
    if (key.empty()) return 0;
    static std::mutex mu;
    static std::unordered_map<std::string, uint32_t> ids;
    std::lock_guard<std::mutex> lock(mu);
    return ids.try_emplace(key, static_cast<uint32_t>(ids.size() + 1)).first->second;
}

void GalacticSimTokenResolver::index_all() {
    index_.clear();
    index_.reserve(cache_.size());
    for (auto& node : cache_) index_.emplace(LeafIndexKey{node.first.leaf, node.first.inst, node.first.self, params_id(node.first.params)}, &node);
}

size_t GalacticSimTokenResolver::LeafIndexHash::operator()(const LeafIndexKey& k) const {
    // the leaf name's length and its first and last 8 bytes (the leaves of one root share a prefix and end apart; equal
    // hashes compare the whole key anyway): every lookup hashes, so not a loop over the name
    const std::string_view s = k.leaf;
    const auto load8 = [](const char* p) {  // a fixed 8-byte copy: one load
        uint64_t v;
        std::memcpy(&v, p, 8);
        return v;
    };
    uint64_t h = 1469598103934665603ull ^ s.size();
    if (s.size() >= 8) {
        h = (h ^ load8(s.data())) * 0x9E3779B97F4A7C15ull;
        h = (h ^ load8(s.data() + s.size() - 8)) * 0xC2B2AE3D27D4EB4Full;
    } else {
        uint64_t v = 0;
        for (size_t i = 0; i < s.size(); ++i) v |= static_cast<uint64_t>(static_cast<uint8_t>(s[i])) << (8 * i);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    }
    h ^= h >> 31;
    h ^= static_cast<uint32_t>(k.inst) + 0x7F4A7C159E3779B9ull + (h << 6) + (h >> 2);
    h ^= (static_cast<uint64_t>(static_cast<uint32_t>(k.self)) << 32 | k.params) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return static_cast<size_t>(h ^ (h >> 29));
}

void GalacticSimTokenResolver::clear_cache() {
    std::lock_guard<std::shared_mutex> lock(mu_);
    cache_.clear();
    dirty_.clear();
    index_.clear();
    ++epoch_;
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

void GalacticSimTokenResolver::refresh(int32_t frame, int64_t logic_frame) {
    ++epoch_;  // CachedProbe: entries may change here
    frame_ = frame;
    logic_frame_ = logic_frame >= 0 ? static_cast<int32_t>(logic_frame) : frame;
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
    std::vector<uint8_t> owner_changed(n, 0);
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
    const size_t pn = sim_->players().size();
    std::vector<int32_t> now_surface;
    std::vector<uint8_t> landed(pn, 0);
    for (size_t i = 0; i < n; ++i) {
        now_surface.clear();
        for (const ObjectHandle u : planets[i].surface)
            if (st.alive(u)) now_surface.push_back(st.id(u));
        std::sort(now_surface.begin(), now_surface.end());
        std::fill(landed.begin(), landed.end(), uint8_t{0});
        bool any_landed = false;
        if (!setup) {
            const std::vector<int32_t>& before = last_surface_[i];
            for (const ObjectHandle u : planets[i].surface) {
                if (!st.alive(u) || std::binary_search(before.begin(), before.end(), st.id(u))) continue;
                const int32_t o = st.owner(u);
                if (o >= 0 && static_cast<size_t>(o) < pn) {
                    landed[static_cast<size_t>(o)] = 1;
                    any_landed = true;
                }
            }
        }
        last_surface_[i] = now_surface;
        if (!planets[i].is_planet) continue;
        const auto pi = static_cast<PlanetIndex>(i);
        if (setup || owner_changed[i]) {
            for (size_t q = 0; q < pn; ++q) raise_presence(pi, static_cast<int32_t>(q));
        } else if (any_landed) {
            for (size_t q = 0; q < pn; ++q)
                if (landed[q]) raise_presence(pi, static_cast<int32_t>(q));
        }
    }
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
// The uncached tokens a CachedProbe still counts as reusable: they read only the map (planet type, hints, slot and
// starbase limits), each planet's owner, starbase level and surface, the players' factions, and the conflict / conversion
// stamps with the logic frame (both set by refresh, which moves the epoch). A caller reusing a value checks the
// planets' owners, starbase levels and surfaces and the players' factions itself (GalacticAiWorld's find_target memo).
bool frame_stable_token(Root root, std::string_view k) {
    if (root == Root::Self) return k == "ISFACTION";
    if (root != Root::Target && root != Root::Location) return false;
    return k == "ISFACTION" || k == "OWNER.ISFACTION" || k == "TYPE.ISTYPE" || k == "ISSURFACEACCESSIBLE" || k == "STARBASELEVEL" ||
           k == "STARBASELEVELUNNORMALIZED" || k == "MAXSTARBASELEVEL" || k == "MAXSTRUCTURESLOTSUNNORMALIZED" ||
           k.starts_with("HINTS.") || k == "TIMESINCECONVERSION" || k == "TIMESINCESPACECONFLICT" || k == "TIMESINCEGROUNDCONFLICT";
}
}  // namespace

bool GalacticSimTokenResolver::resolve(const EvalContext& ctx, const TokenRef& token, double& out) const {
    if (!t_probe) return resolve_token(ctx, token, out);
    bool cached = false;  // CachedProbe: did this token's value come from a cached leaf?
    bool* const outer = std::exchange(t_token_cached, &cached);
    const bool ok = resolve_token(ctx, token, out);
    t_token_cached = outer;
    if (cached) ++t_leaf_reads;
    else if (!frame_stable_token(token.root, key_of(token))) *t_probe = false;
    return ok;
}

bool GalacticSimTokenResolver::evaluate_function(const EvalContext& ctx, uint32_t ref, FunctionRun run, void* state,
                                                 double& out) const {
    if (!fmemo_.on || ref >= fmemo_.random_free.size() || !fmemo_.random_free[ref]) return run(state, out);
    const auto key = std::tuple{ref, ctx.self, ctx.target, ctx.enemy, ctx.human};
    uint64_t leaves = 0;
    bool found = false;
    {
        std::shared_lock<std::shared_mutex> lock(fmemo_.mu);
        if (const auto it = fmemo_.values.find(key); it != fmemo_.values.end()) {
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
        std::lock_guard<std::shared_mutex> lock(fmemo_.mu);
        fmemo_.values.emplace(key, FunctionMemo::Kept{out, t_leaf_reads - reads0});
    }
    return ok;
}

bool GalacticSimTokenResolver::resolve_sum(const EvalContext& ctx, const TokenRun& run, double& out, size_t& failed) const {
    const ExprNode& first = run.x->nodes[run.x->sums[run.node->sum_begin]];
    if ((first.root != Root::Target && first.root != Root::Location) || first.path_key != "TYPE.ISTYPE" || !run.node->sum_cache)
        return TokenResolver::resolve_sum(ctx, run, out, failed);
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
    uint32_t named = 0;
    {
        TokenSumCache& c = *run.node->sum_cache;
        std::lock_guard<std::mutex> lock(c.mu);
        if (c.owner != &types || c.owner_size != types.size()) {
            c.counts.assign(types.size(), kUncounted);
            c.owner = &types;
            c.owner_size = types.size();
        }
        if (c.counts[type] == kUncounted) {  // the first run on a planet of this type: how many of terms 1.. name it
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
            c.counts[type] = n;
        }
        named = c.counts[type];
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
    if (key.empty()) {
        for (const TokenId id : token.path) {
            if (!built.empty()) built += '.';
            built += ai_upper_copy(token.tokens->name(id));
        }
        key = built;
    }
    if (key.empty()) return false;
    switch (token.root) {
        case Root::Self:
        case Root::Human:
        case Root::Enemy: {
            const int32_t p = token.root == Root::Self ? ctx.self : token.root == Root::Human ? ctx.human : ctx.enemy;
            const Impl x(*this, ctx);
            return x.resolve_player(p, key, token.params, out);
        }
        case Root::Target:
        case Root::Location: {
            EvalContext c = ctx;
            if (token.root == Root::Location) c.target = ctx.location >= 0 ? ctx.location : ctx.target;
            const Impl x(*this, c);
            if (!x.valid_planet(c.target)) return false;
            return x.resolve_target(static_cast<size_t>(c.target), key, token.params, out);
        }
        case Root::Game: {
            const Impl x(*this, ctx);
            return x.resolve_game(key, token.params, out);
        }
    }
    return false;
}

}  // namespace alamo::ai
