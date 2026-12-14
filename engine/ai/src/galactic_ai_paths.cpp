#include "galactic_ai_impl.hpp"

#include "alamo/core/sim_crc.hpp"

namespace alamo::ai {

// ================================================================ AI execution path finder (legacy docs/re/GALACTIC.md Â§4)

// One recompute's inputs: Node_Weight from this world's perception (published by this frame's update), the
// Is_Planet_Revealed fog gate only for a non-human AI player (GalacticPerception::all_pairs_input, Q8 step 2) and the
// Layer_Z_Adjust of each planet's type (Q2). The spans point into perc / planet_zoff (valid for this call).
gal::AllPairsInput GalacticAiWorld::Impl::path_input(int32_t player) {
    const auto planets = sim.planets();
    if (planet_zoff.size() != planets.size()) {
        planet_zoff.assign(planets.size(), 0.0f);
        for (size_t i = 0; i < planets.size() && types; ++i) {
            const gal::PlanetState& ps = planets[i];
            if (!ps.is_planet || !store.alive(ps.object)) continue;
            const objects::TypeIndex t = store.type(ps.object);
            if (t < types->size()) planet_zoff[i] = types->get(t, objects::tags::Layer_Z_Adjust);
        }
    }
    gal::AllPairsInput in = perc.all_pairs_input(player);
    in.z_offset = planet_zoff;
    return in;
}

AiPathFinder* GalacticAiWorld::Impl::ensure_path_finder(int32_t player) {
    PlayerAi* pa = player_ai(player);
    if (!pa) return nullptr;
    if (!pa->paths.created()) pa->paths.create_lazy(sim.graph(), path_input(player), cfg.path_pf);  // 0x524c10 [M]
    return &pa->paths;
}

// AiPathQuery (Lua Find_Path): only a CREATED finder answers; a non-AI player or one whose AI has not had its first
// service yet gets false, and the binding falls back to its own path [port: the original's lazy getter 0x524c10 would
// create the finder here; kept on GalacticAiWorld::path() only, so a Lua query never changes AI state].
bool GalacticAiWorld::Impl::ai_path(int32_t player, PlanetIndex from, PlanetIndex to, std::vector<PlanetIndex>& out) {
    out.clear();
    const PlayerAi* pa = player_ai(player);
    if (!pa || !pa->paths.created()) return false;
    pa->paths.get_path(from, to, out);
    return true;
}

std::vector<PlanetIndex> GalacticAiWorld::path(int32_t player, PlanetIndex from, PlanetIndex to) {
    std::vector<PlanetIndex> out;
    if (AiPathFinder* f = impl_->ensure_path_finder(player)) f->get_path(from, to, out);
    return out;
}

const AiPathFinder* GalacticAiWorld::path_finder(int32_t player) const {
    const PlayerAi* pa = impl_->player_ai(player);
    return pa ? &pa->paths : nullptr;
}

AiPathQuery& GalacticAiWorld::path_query() { return *impl_; }

void GalacticAiWorld::hash_paths(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(impl_->ai.size()));
    for (const auto& pa : impl_->ai) {
        h.boolean(pa != nullptr);
        if (pa) pa->paths.hash(h);
    }
}

void GalacticAiWorld::register_path_crc(CrcRegistry& registry, const std::string& name) const {
    registry.add(name, [this](StateHasher& h) { hash_paths(h); });
}

}  // namespace alamo::ai
