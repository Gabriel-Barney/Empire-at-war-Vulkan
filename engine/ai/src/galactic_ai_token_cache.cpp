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
    // equation or a Game.<side> sum shares.
    std::vector<Param> params;
    if (mask != 0) {
        Param p;
        p.name = "Parameter_Category";
        p.value.kind = ParamValue::Kind::Identifier;
        p.value.text = mask_text(mask);
        params.push_back(std::move(p));
    }
    return x.force_unn(planet, true, space, params, out);
}

size_t GalacticSimTokenResolver::cache_size() const {
    std::lock_guard<std::shared_mutex> lock(mu_);
    return cache_.size();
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
    visibility_event(planet, player, sim_->visibility_sources(planet, player).presence);
}

void GalacticSimTokenResolver::visibility_event(PlanetIndex planet, int32_t player, uint32_t mask) {
    ++epoch_;  // CachedProbe: entries may change here
    const auto planets = sim_->planets();
    const auto players = sim_->players();
    if (planet >= planets.size() || !planets[planet].is_planet || player < 0 || static_cast<size_t>(player) >= players.size()) return;
    if (visible_.size() < players.size()) visible_.resize(players.size());
    std::vector<uint32_t>& row = visible_[static_cast<size_t>(player)];
    if (row.size() < planets.size()) row.resize(planets.size(), 0u);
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
    auto node = [&](const std::string& key, const std::string& path) {
        std::vector<std::vector<Param>> entries;
        {
            std::lock_guard<std::shared_mutex> lock(mu_);
            CacheKey lo;
            lo.leaf = key;
            lo.inst = ip;
            lo.self = player;
            lo.rehash();
            for (auto it = cache_.lower_bound(lo); it != cache_.end() && it->first.leaf == key && it->first.inst == ip &&
                                                   it->first.self == player;
                 ++it)
                entries.push_back(it->second.params);
        }
        if (entries.empty() || entries.size() > kRecomputeMaxEntries) return;
        x.force_leaf = &key;
        x.force_inst = ip;
        for (const std::vector<Param>& params : entries) {
            double v = 0.0;
            (void)x.resolve_target(planet, path, params, v);  // a success stores value and stamp NOW; a failure keeps the entry
        }
        x.force_leaf = nullptr;
        x.force_inst = -1;
    };
    // the fogged rows of the token spec table, each evaluator's in fog_order.
    static const auto fogged = [] {
        std::array<std::vector<const TokenSpec*>, 2> o;  // [0] planet (Target rows), [1] force (Force rows)
        for (const TokenSpec& t : kTokenSpecs)
            if (t.fog != 0) o[t.scope == TokenScope::Force ? 1 : 0].push_back(&t);
        for (auto& v : o)  // fog_order is unique per group (token_specs_valid)
            std::stable_sort(v.begin(), v.end(), [](const TokenSpec* a, const TokenSpec* b) { return a->fog_order < b->fog_order; });
        return o;
    }();
    for (const TokenSpec* t : fogged[0])
        if ((t->fog & recompute) != 0) node(std::string(t->key), std::string(t->path));
    for (const bool enemy : {false, true})  // FriendlyForce (+0xA8) is created before EnemyForce (+0xB0) [M: listener order]
        for (const TokenSpec* t : fogged[1])
            if ((t->fog & recompute) != 0)
                node(std::string(t->key_for(enemy)), std::string(enemy ? "ENEMYFORCE." : "FRIENDLYFORCE.") + std::string(t->path));
}

}  // namespace alamo::ai
