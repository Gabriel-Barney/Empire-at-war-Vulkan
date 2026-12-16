#include "alamo/ai/galactic_ai_tokens.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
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

uint64_t galactic_ai_structure_mask(std::span<const GalacticAiTypeInfo> types, uint32_t type,
                                   const objects::EnumConverter* categories) {
    const uint64_t m = type < types.size() ? types[type].garrison_mask : 0u;
    return m != 0 ? m : ai_category_bit("Capital", categories);
}

bool GalacticAiTypeInfo::has_category(std::string_view c) const {
    for (const std::string& s : categories)
        if (ai_iequal(s, c)) return true;
    return false;
}

uint64_t ai_category_bit(std::string_view name, const objects::EnumConverter* categories) {
    static const objects::EnumRegistry reg;
    // A2k t06 (OBJECT_TYPES §9.1): a discarded converter fails every conversion (0), it does not fall back.
    const objects::EnumConverter& c = categories ? *categories : reg.get(objects::EnumId::GameObjectCategory);
    const auto v = c.lookup(name);
    return v ? static_cast<uint64_t>(*v) : 0u;
}

void fill_category_masks(std::vector<GalacticAiTypeInfo>& types, const objects::EnumConverter* categories) {
    for (GalacticAiTypeInfo& t : types) {
        uint64_t m = 0;
        for (const std::string& c : t.categories) m |= ai_category_bit(c, categories);
        t.category_mask = m;
    }
}

double galactic_ai_member_force(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types, uint32_t type,
                                int32_t owner, uint64_t mask, bool exact) {
    const auto& gt = sim.rules().types;
    double sum = 0.0;
    if (type >= types.size()) return sum;
    // Per-tech members (0x373f40 count / 0x373e30 type / 0x373d30 count, tech = the owner's tech level +0x84).
    // A level without entries falls back to the highest lower level with entries for the planet-level leaves (0x373f40 /
    // 0x373e30 / 0x373d30 [H]); the player-level tokens use the exact list (0x373fd0 / 0x373ee0, `exact`, no fall back)
    // (A2F_RE_READS §2). The original returns nothing for tech >= 6; the port clamps to slot 5 (unreachable in vanilla).
    const auto players = sim.players();
    const int32_t tech = owner >= 0 && static_cast<size_t>(owner) < players.size() ? players[static_cast<size_t>(owner)].tech_level : 0;
    for (int32_t n = std::min(tech, static_cast<int32_t>(kSpawnTechSlots) - 1); n >= 0; --n) {
        const std::vector<SpawnMember>& list = types[type].spawn_tech[static_cast<size_t>(n)];
        if (list.empty()) {
            if (exact) break;
            continue;
        }
        for (const SpawnMember& m : list)
            if (m.type < types.size() && m.type < gt.size() && m.count > 0 && (types[m.type].category_mask & mask) != 0)
                sum += static_cast<double>(gt[m.type].ai_combat_power) * static_cast<double>(m.count);
        break;
    }
    return sum;
}

double galactic_ai_planet_force(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types, PlanetIndex planet,
                                int32_t self, bool enemy, bool space, uint64_t mask, const objects::EnumConverter* categories) {
    const auto planets = sim.planets();
    const auto players = sim.players();
    const gal::GalacticRules& rules = sim.rules();
    const objects::ObjectStore& st = sim.store();
    if (static_cast<size_t>(planet) >= planets.size()) return 0.0;
    auto valid = [&](int32_t p) { return p >= 0 && static_cast<size_t>(p) < players.size(); };
    auto neutral = [&](int32_t p) {
        const uint32_t f = valid(p) ? players[static_cast<size_t>(p)].faction : gal::kNoIndex;
        return f < rules.factions.size() && rules.factions[f].is_neutral;
    };
    // Side filter [H]: Enemy 0x39a4e0 (hostile to Self), Friendly 0x39a2c0 (Self or an ally); unowned matches neither.
    auto side = [&](int32_t owner) {
        if (!valid(owner) || !valid(self)) return false;
        if (enemy) return sim.is_hostile(self, owner);
        return owner == self || (!sim.is_hostile(self, owner) && !neutral(owner) && !neutral(self));
    };
    auto power = [&](uint32_t t) { return t < rules.types.size() ? static_cast<double>(rules.types[t].ai_combat_power) : 0.0; };
    auto type_mask = [&](uint32_t t) { return t < types.size() ? types[t].category_mask : uint64_t{0}; };
    const gal::PlanetState& ps = planets[static_cast<size_t>(planet)];
    double sum = 0.0;
    if (space) {  // 0x6dbd50
        for (const uint32_t f : ps.orbit) {
            if (f >= sim.fleets().size()) continue;
            const gal::FleetState& fl = sim.fleets()[f];
            if (!fl.alive || fl.moving || !side(fl.owner)) continue;
            for (const ObjectHandle u : fl.contents) {
                if (!st.alive(u)) continue;
                const uint32_t t = static_cast<uint32_t>(st.type(u));
                if ((type_mask(t) & mask) != 0) sum += power(t);
                sum += galactic_ai_member_force(sim, types, t, fl.owner, mask);  // "+ its per-tech members" [H; port list]
            }
        }
        if (side(ps.owner)) {
            // A2I_TOKENS_RE §2.1 [H]. The starbase type's per-tech members with the tech of its owner (D +0x74; the port
            // reads the starbase object's owner: PlanetState::starbase_owner can be -1 while the object lives, seen in the
            // HotM human run), none when that owner is no player; not the starbase's own power.
            if (ps.starbase && st.alive(ps.starbase) && valid(st.owner(ps.starbase)))
                sum += galactic_ai_member_force(sim, types, static_cast<uint32_t>(st.type(ps.starbase)), st.owner(ps.starbase), mask);
            // Then the own power of the ground structures D +0x158 whose type byte +0x1E (Is_Special_Weapon_In_Space) is
            // set, then of every orbital structure D +0x170 (no +0x1E test), each when `mask` meets the type's structure
            // mask +0x1658 (Capital when 0, Capital from `categories`). The port keeps both families in `structures`:
            // DUMMY_ORBITAL_STRUCTURE (0x60) types are the orbital ones. Vanilla: none of these types has AI_Combat_Power,
            // so this adds 0.
            uint64_t capital_bit = 0;
            bool capital_bit_ready = false;
            for (const bool orbital : {false, true})
                for (const ObjectHandle s : ps.structures) {
                    if (!st.alive(s)) continue;
                    const uint32_t t = static_cast<uint32_t>(st.type(s));
                    if (t >= rules.types.size() || gal::is_orbital_structure_type(rules.types[t]) != orbital) continue;
                    if (!orbital && !(t < types.size() && types[t].special_weapon_space)) continue;
                    uint64_t sm = t < types.size() ? types[t].garrison_mask : 0u;
                    if (sm == 0) {
                        if (!capital_bit_ready) {
                            capital_bit = ai_category_bit("Capital", categories);
                            capital_bit_ready = true;
                        }
                        sm = capital_bit;
                    }
                    if ((mask & sm) != 0) sum += power(t);
                }
        }
    } else {  // 0x6d95d0
        for (const ObjectHandle u : ps.surface)
            if (st.alive(u) && side(st.owner(u)) && (type_mask(static_cast<uint32_t>(st.type(u))) & mask) != 0)
                sum += power(static_cast<uint32_t>(st.type(u)));
        // The per-tech members of every ground structure (D +0x158 only: orbital structures are skipped) with the tech of
        // the structure's own owner (S +0x58), not their own power and no structure mask (A2I_TOKENS_RE §2.2) [H].
        if (side(ps.owner))
            for (const ObjectHandle s : ps.structures) {
                if (!st.alive(s)) continue;
                const uint32_t t = static_cast<uint32_t>(st.type(s));
                if (t < rules.types.size() && gal::is_orbital_structure_type(rules.types[t])) continue;
                sum += galactic_ai_member_force(sim, types, t, st.owner(s), mask);
            }
        // mcx8 t08 (AI_GALACTIC_TOKENS §2 row GroundTotalUnnormalized, §7 item 4) [H]: with side Enemy and a total > 0,
        // + the power (int) of every Potential_Indigenous_Power entry of the planet's type (type +0x20C8, list order) whose
        // unit type is affiliated (0x3751a0) with some player hostile to Self. No category mask or fog test.
        if (enemy && sum > 0.0 && ps.type < types.size() && valid(self))
            for (const SpawnMember& e : types[ps.type].indigenous_power) {
                bool hostile = false;
                for (int32_t q = 0; q < static_cast<int32_t>(players.size()) && !hostile; ++q)
                    hostile = sim.is_hostile(self, q) && sim.type_affiliated(e.type, q);
                if (hostile) sum += static_cast<double>(e.count);
            }
    }
    return sum;
}

double galactic_ai_game_age(int32_t frame) {
    return static_cast<double>(frame) * static_cast<double>(kAiSecondsPerFrame);
}

double galactic_ai_time_since_corruption_change(int32_t frame, int32_t stamp) {
    const auto d = static_cast<uint32_t>(frame) - static_cast<uint32_t>(stamp);  // 32-bit subtraction, read unsigned
    const float t = static_cast<float>(d) * kAiSecondsPerFrame;                    // cvtsi2ss (64-bit source), mulss
    return static_cast<double>(t);
}

double galactic_ai_time_since_stamp(int32_t frame, int32_t stamp) {
    if (stamp < 0) return static_cast<double>(1.0e18f);  // f64 constant 0x85b8c0 = 999999984306749440.0
    const auto d = static_cast<int32_t>(static_cast<uint32_t>(frame) - static_cast<uint32_t>(stamp));
    return static_cast<double>(d) * static_cast<double>(kAiSecondsPerFrame);
}

double galactic_ai_hull_fraction(float health, float max_health) {
    if (!(max_health > 0.0f) || !(health > 0.0f)) return 1.0;
    return static_cast<double>(health) / static_cast<double>(max_health);
}

double galactic_ai_enemy_strength(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types, PlanetIndex planet,
                                  int32_t self, bool space, uint64_t mask, const objects::EnumConverter* categories,
                                  const GalacticSimTokenResolver* leaves) {
    // AI_GALACTIC_TOKENS §9.2 [H]. Effective mask = the given mask, or all bits for 0 (the leaf binds no Parameter_Category).
    const uint64_t m = mask != 0 ? mask : kAllCategories;
    // 2. The perception leaf Target.EnemyForce.<layer>TotalUnnormalized (members only; a failing leaf counts 0.0). Through
    // the AI's leaf cache when given (§9.6 / §9.9: the entry an equation or an earlier contrast stored, up to 15 s old).
    double s = 0.0;
    if (leaves) {
        if (!leaves->enemy_force(self, planet, space, mask, s)) s = 0.0;
    } else {
        s = galactic_ai_planet_force(sim, types, planet, self, true, space, m, categories);
    }
    if (static_cast<size_t>(planet) >= sim.planets().size()) return s;
    const gal::PlanetState& ps = sim.planets()[static_cast<size_t>(planet)];
    // 3. Ownership gate 0x4ad9f0 (PHASE2_ANSWERS §7): held by the AI or an ally (owner set, relation Self / Ally, control
    // > 0) -> nothing more. Every other owner passes, pirates, the neutral player and an unowned planet included.
    if (ps.owner >= 0 && sim.allied(self, ps.owner) && ps.control > 0.0f) return s;
    const objects::ObjectStore& st = sim.store();
    const auto& gt = sim.rules().types;
    auto power = [&](uint32_t t) { return t < gt.size() ? static_cast<double>(gt[t].ai_combat_power) : 0.0; };
    auto matches = [&](uint32_t t) { return t < types.size() && (types[t].category_mask & m) != 0; };
    if (space) {
        // 5. The starbase TYPE (D+0xB8 -> +0x140, 0x3f8b40) when its category mask +0x1648 meets the mask: + its own power.
        const uint32_t t = sim.starbase_type(planet);
        if (t != gal::kNoIndex && matches(t)) s += power(t);
    } else {
        // 6. Every ground structure (D+0x158, list order; the port's orbital structures are not in that list) whose type
        // meets the mask: + its own power. Then 0x4b8000(D, mask): the persisted tactical built objects (planet data +0x10,
        // §9.4) in list order, the float AI_Combat_Power of each record whose type's category mask +0x1648 meets the mask
        // (no owner or alive test: the records are types), summed in float and added widened.
        for (const ObjectHandle u : ps.structures) {
            if (!st.alive(u)) continue;
            const auto t = static_cast<uint32_t>(st.type(u));
            if (t < gt.size() && gal::is_orbital_structure_type(gt[t])) continue;
            if (matches(t)) s += power(t);
        }
        float persisted = 0.0f;
        for (const gal::PersistedBuiltObject& r : ps.built_objects)
            if (r.type < gt.size() && matches(r.type)) persisted += gt[r.type].ai_combat_power;
        s += static_cast<double>(persisted);
    }
    return s;
}

std::vector<GalacticContrastEntry> galactic_ai_contrast_list(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                                             PlanetIndex planet, int32_t self, std::span<const uint64_t> row_masks,
                                                             double scale, const objects::EnumConverter* categories,
                                                             const GalacticSimTokenResolver* leaves) {
    // 0x5f1990 (AI_GALACTIC_TOKENS §9.2 layer order) [H]: ground total (flag 1), space total (flag 0), the typed ground rows,
    // the typed space rows; a layer's typed rows are 0 when its total is <= 0; the totals are not scaled.
    std::vector<GalacticContrastEntry> out;
    out.reserve(2 + 2 * row_masks.size());
    const double ground = galactic_ai_enemy_strength(sim, types, planet, self, false, 0, categories, leaves);
    const double space = galactic_ai_enemy_strength(sim, types, planet, self, true, 0, categories, leaves);
    out.push_back({-1, false, ground});
    out.push_back({-1, true, space});
    for (const bool sp : {false, true}) {
        const double total = sp ? space : ground;
        for (size_t j = 0; j < row_masks.size(); ++j) {
            const double v =
                total > 0.0 ? galactic_ai_enemy_strength(sim, types, planet, self, sp, row_masks[j], categories, leaves) * scale : 0.0;
            out.push_back({static_cast<int32_t>(j), sp, v});
        }
    }
    return out;
}

// ================================================================ buildability mirror

bool galactic_ai_player_can_build(const gal::GalacticSim& sim, int32_t player, uint32_t type) {
    const auto& rules = sim.rules();
    if (type >= rules.types.size() || player < 0 || static_cast<size_t>(player) >= sim.players().size()) return false;
    const gal::TypeInfo& t = rules.types[type];
    if (t.build_cost <= 0) return false;
    // Story DISABLE_BUILDABLE (production-disabled list 0x282510, REMAINING_GAPS §1.5) [port: also for team picks].
    if (sim.production_disabled(player, type)) return false;
    if (!t.affiliation.empty()) {
        const uint32_t f = sim.players()[static_cast<size_t>(player)].faction;
        if (std::find(t.affiliation.begin(), t.affiliation.end(), f) == t.affiliation.end()) return false;
    }
    return t.tech_level <= sim.players()[static_cast<size_t>(player)].tech_level;
}

bool galactic_ai_can_build(const gal::GalacticSim& sim, int32_t player, uint32_t type, PlanetIndex p) {
    // GalacticSim::buildable = cost >= 1, a queue kind and GalacticSim::build_check (buildability 0x2804d0 in the
    // STRATEGIC_GAPS §1.3 order: next starbase level, surface, Required_Special_Structures OR groups, ...; credits
    // not checked). The former AI-side copies of those rules are gone (OI ai follow-up).
    return sim.buildable(p, player, type);
}

// ================================================================ delivery path class (REMAINING_GAPS §6.2)

int galactic_ai_delivery_mode(bool stealth_company, bool task_flag_da) {
    if (stealth_company) return static_cast<int>(Reachability::Any);
    return static_cast<int>(task_flag_da ? Reachability::EnemyUndefended : Reachability::EnemyDestination);
}

std::vector<uint8_t> galactic_ai_delivery_flood(const gal::GalacticSim& sim, int32_t owner, PlanetIndex from, int mode,
                                                const gal::Bitset* dangerous) {
    const size_t n = sim.planets().size();
    std::vector<uint8_t> r(n, 0);
    const gal::PlanetGraph& g = sim.graph();
    if (from >= n || !sim.planets()[from].is_planet || !g.included(from) || owner < 0 ||
        static_cast<size_t>(owner) >= sim.players().size())
        return r;
    // The flood 0x3f12e0 under the corrected AI request flags (FIXPASS_GALACTIC §1.4, ai_reach_flood). Request flags 0
    // and 1 are equal at every AI level, so the perceived-owner bit (ai_perceived_non_neutral, which the sim's view now
    // fills with the true owner, the AI's own view overlays the remembered one) is behaviourally inert for this flood
    // for now. Danger (flags 2 / 3) reads `dangerous` (the AI's Is_Planet_Dangerous, none when null).
    gal::PlayerView view = sim.player_view(owner, true);  // flood: path rules only
    if (dangerous) view.dangerous = *dangerous;
    const PlanetIndex start[1] = {from};
    ai_reach_flood(g, view, start, mode, &r);
    r.resize(n, 0);
    return r;
}

}  // namespace alamo::ai
