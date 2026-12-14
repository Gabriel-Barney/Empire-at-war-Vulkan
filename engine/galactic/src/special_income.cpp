#include <algorithm>

#include "alamo/core/frames.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/galactic/campaign.hpp"

namespace alamo::galactic {

// ---- income abilities (P4 4) ------------------------------------------------------------------------------------------

void GalacticSim::service_income_abilities(PlanetIndex planet) {
    if (!valid_planet(planet)) return;
    PlanetState& p = planets_[planet];
    // Sources: the planet owner's objects at the planet (structures, surface, stationary orbit fleets) whose
    // type has an income ability. Accept 0x707fc0 / 0x48df20 [M]: same planet and owner [inferred]. Applied once on
    // arrival (value fixed at apply time [H as read]); removed when the source is gone (vf31 0x708020).
    struct Want {
        uint32_t def;
        ObjectHandle src;
    };
    std::vector<Want> want;
    auto add = [&](ObjectHandle h) {
        if (!store_->alive(h) || store_->owner(h) != p.owner) return;
        const TypeSpecial& ts = special_type(h);
        if (!ts.has_income_ability) return;
        for (uint32_t ai : ts.abilities) {
            const SpecialAbilityDef& a = special().abilities[ai];
            if ((a.cls == SpecialAbilityClass::IncomeBonus || a.cls == SpecialAbilityClass::IncomeGambling) && a.initially_enabled)
                want.push_back({ai, h});
        }
    };
    if (!special().types.empty() && valid_player(p.owner)) {
        // #1470: retail Set_Starbase (0x3fe750 -> 0x4bda40) stores a type and level on the planet.
        // The port's primary starbase handle has no retail object to apply a galactic income ability.
        for (ObjectHandle s : p.structures) add(s);
        for (ObjectHandle u : p.surface) add(u);
        for (uint32_t f : p.orbit)
            if (fleets_[f].alive && !fleets_[f].moving && fleets_[f].owner == p.owner)
                for (ObjectHandle m : fleets_[f].contents) add(m);
    }
    if (want.empty()) {
        bool any = false;
        for (const IncomeEntry& e : p.income) any = any || e.ability != 0;
        if (!any) return;
    }
    auto key_of = [this](const Want& w) {
        return std::pair<uint32_t, int32_t>{special().abilities[w.def].name_crc, static_cast<int32_t>(store_->id(w.src))};
    };
    // Remove stale entries (source gone, changed owner, or moved away).
    p.income.erase(std::remove_if(p.income.begin(), p.income.end(),
                                  [&](const IncomeEntry& e) {
                                      if (e.ability == 0) return false;
                                      for (const Want& w : want)
                                          if (key_of(w) == std::pair<uint32_t, int32_t>{e.ability, e.source}) return false;
                                      return true;
                                  }),
                   p.income.end());
    const float b = static_cast<float>(planet_base(p));  // 0x3733c0: runtime base or the destroyed value; no BM multiplier
    const bool mining = special().type(p.type).mining_colony;
    for (const Want& w : want) {
        const SpecialAbilityDef& a = special().abilities[w.def];
        const auto key = key_of(w);
        IncomeEntry* e = nullptr;
        for (IncomeEntry& x : p.income)
            if (x.ability == key.first && x.source == key.second) e = &x;
        if (a.cls == SpecialAbilityClass::IncomeBonus) {
            if (e) continue;  // fixed at apply time
            IncomeEntry n;
            n.kind = kIncomeAbility;
            float v = b * a.income_percentage + a.income_absolute;  // ((base x P) + A) x M [H]
            if (mining) v *= a.mining_multiplier;
            n.value = v;
            n.ability = key.first;
            n.source = key.second;
            n.tag = a.source_tag != 0 ? a.source_tag : special_type(w.src).text_crc;
            n.def = w.def;
            p.income.push_back(n);  // appended at the tail [H]
            continue;
        }
        // Gambling (vf4 0x708430): evaluated when due (service interval = Evaluation_Interval_In_Secs [M]); the first
        // service evaluates at once [inferred]. u = Get_Float01; m = u < Chance ? Get_Float(0, Max) : Get_Float(Min, 0).
        if (e && e->next_eval > frame_) continue;
        const float u = rng_->inline_unit_float();
        const float m = u < a.chance_to_win ? rng_->inline_range_float(0.0f, a.max_income_modifier)
                                            : rng_->inline_range_float(a.min_income_modifier, 0.0f);
        const int32_t next = frame_ + econ::timer_frames(a.evaluation_interval);
        if (e) {
            e->value = m * b;
            e->next_eval = next;
            continue;
        }
        IncomeEntry n;
        n.kind = kIncomeAbility;
        n.value = m * b;
        n.ability = key.first;
        n.source = key.second;
        n.tag = special_type(w.src).text_crc;
        n.next_eval = next;
        n.def = w.def;
        p.income.push_back(n);
    }
}

std::vector<EconomyRow> GalacticSim::economy_breakdown_by_tag(int32_t player) const {
    // 0x4b1950 [H]: every breakdown entry of every owned planet summed per source tag; siphon out / in and the piracy
    // pool as their own rows. Display values of the entries as last refreshed (no recomputation here).
    std::vector<EconomyRow> rows;
    auto add = [&rows](uint32_t tag, uint8_t kind, float v) {
        for (EconomyRow& r : rows)
            if (r.tag == tag && r.kind == kind) {
                r.value += v;
                return;
            }
        EconomyRow r;
        r.tag = tag;
        r.kind = kind;
        r.value = v;
        rows.push_back(r);
    };
    if (!valid_player(player)) return rows;
    const uint32_t smuggling = special_name_crc("TEXT_ECONOMY_SMUGGLING"), smuggler = special_name_crc("TEXT_INCOME_SMUGGLER"),
                   piracy = special_name_crc("TEXT_INCOME_PIRACY");
    for (const PlanetState& p : planets_) {
        if (!p.is_planet) continue;
        if (p.owner == player) {
            for (const IncomeEntry& e : p.income) add(e.kind == kIncomeAbility ? e.tag : 0u, e.kind, e.value);
            if (valid_player(p.siphon_player) && p.siphon_player != player) add(smuggling, kIncomeAbility, -p.siphon_amount);
        }
        if (p.siphon_player == player && p.owner != player) add(smuggler, kIncomeAbility, p.siphon_amount);
        if (benefits(player) && p.piracy_pool > 0.0f) add(piracy, kIncomeAbility, p.piracy_pool);
    }
    return rows;
}

float GalacticSim::economy_income_for_tag(int32_t player, uint32_t tag) const {
    float s = 0.0f;
    for (const EconomyRow& r : economy_breakdown_by_tag(player))
        if (r.tag == tag && r.kind == kIncomeAbility) s += r.value;
    return s;
}

// ---- corruption (P4 5) ------------------------------------------------------------------------------------------------

std::span<const CorruptionChoiceDef> GalacticSim::corruption_choices(PlanetIndex planet) const {
    if (!valid_planet(planet)) return {};
    if (story_.gates.has(planet, StoryGates::kNoCorruption)) return {};  // RESTRICT_CORRUPTION (STY1)
    return special().type(planets_[planet].type).corruption;
}

const CorruptionChoiceDef* GalacticSim::corruption_choice(PlanetIndex planet, int8_t type) const {
    for (const CorruptionChoiceDef& c : corruption_choices(planet))
        if (c.type == type) return &c;
    return nullptr;
}

bool GalacticSim::corruption_accepts(PlanetIndex planet, ObjectHandle defiler) const {
    // vf5 0x52be20 [H]. The T(X) byte +0xBA test is not applied [inferred]: its field mapping (Planet_Retains_Residual_
    // Influence) is [M] and would refuse 62 of the 65 shipped FoC planets.
    if (!valid_planet(planet) || !store_->alive(defiler)) return false;
    const PlanetState& p = planets_[planet];
    const int32_t player = store_->owner(defiler);
    return valid_player(p.owner) && p.owner != player && p.owner != neutral_player_ && !p.corruption_protected &&
           p.corruption == kCorruptionNone && !p.destroyed && !corruption_choices(planet).empty();
}

int32_t GalacticSim::count_required_units(int32_t player, const std::vector<uint32_t>& types) const {
    // 0x523950 [H]: every object of the listed types owned by P, anywhere in the galaxy; a container counted once. [port]
    // galactic teams are single objects: an object counts when its type, or one of its Company_Units, is listed.
    int32_t n = 0;
    for (ObjectHandle h : store_->owned_by(player)) {
        if (!store_->alive(h)) continue;
        const uint32_t t = static_cast<uint32_t>(store_->type(h));
        bool match = std::find(types.begin(), types.end(), t) != types.end();
        for (uint32_t m : special().type(t).members) match = match || std::find(types.begin(), types.end(), m) != types.end();
        if (match) ++n;
    }
    return n;
}

CorruptionRequirements GalacticSim::corruption_requirements(int32_t player, PlanetIndex planet, const CorruptionChoiceDef& c) const {
    CorruptionRequirements r;
    r.cost = c.credit_cost;
    if (!valid_player(player)) {
        r.credits = r.mission = r.units = r.planets = false;
        return r;
    }
    (void)planet;
    r.credits = c.credit_cost <= 0.0f || c.credit_cost <= credits(player);  // 0x523780
    r.mission_need = c.required_mission_count;  // 0x5237b0
    if (c.required_mission >= 0 && c.required_mission < 8 && c.required_mission_count >= 1) {
        r.mission_have = players_[static_cast<size_t>(player)].corruptions_completed[static_cast<size_t>(c.required_mission)];
        r.mission = r.mission_have >= r.mission_need;
    }
    r.units_need = c.required_unit_count;  // 0x523950
    if (!c.required_unit_types.empty() && c.required_unit_count >= 1) {
        r.units_have = count_required_units(player, c.required_unit_types);
        r.units = r.units_have >= r.units_need;
    }
    if (!c.required_planets.empty()) {  // 0x523810: P owns >= 1 planet of a listed type
        r.planets_need = 1;
        for (const PlanetState& p : planets_)
            if (p.is_planet && p.owner == player && std::find(c.required_planets.begin(), c.required_planets.end(), p.type) != c.required_planets.end())
                ++r.planets_have;
        r.planets = r.planets_have >= 1;
    }
    return r;
}

int32_t GalacticSim::corruption_ai_pick(int32_t player, PlanetIndex planet) {
    const std::span<const CorruptionChoiceDef> choices = corruption_choices(planet);
    if (!valid_player(player) || choices.empty()) return -1;
    const std::array<int32_t, 8>& n = players_[static_cast<size_t>(player)].corruptions_completed;
    auto inv = [&n](size_t t) { return 1.0f / static_cast<float>(n[t] + 1); };
    std::vector<int32_t> cand;
    std::vector<float> cum;
    float total = 0.0f;
    for (size_t i = 0; i < choices.size(); ++i) {
        const CorruptionChoiceDef& c = choices[i];
        if (!corruption_requirements(player, planet, c).all()) continue;
        float w = 0.0f;  // 0x52b160 weights [H]
        switch (c.type) {
        case 0: w = 2.0f * inv(0); break;
        case 1: w = 1.0f + inv(1); break;
        case 2: w = 0.75f; break;
        case 3: w = 1.5f; break;
        case 4: w = 0.5f + inv(4); break;
        case 5: w = 0.25f; break;
        case 6: w = 2.5f; break;
        case 7: w = 0.75f; break;
        default: break;
        }
        total += w;
        cand.push_back(static_cast<int32_t>(i));
        cum.push_back(total);
    }
    if (cand.empty() || !(total > 0.0f)) return -1;
    const float x = rng_->inline_range_float(0.0f, total);
    for (size_t k = 0; k < cum.size(); ++k)
        if (cum[k] >= x) return cand[k];
    return cand.back();
}

void GalacticSim::consume_prerequisites(int32_t player, PlanetIndex planet, const CorruptionChoiceDef& c) {
    // 0x52b870 [H]: when Required_Unit_Count > 0, the first listed type with live objects of P, if that type has
    // Destroy_When_Used_As_Corruption_Prereq (vanilla: none).
    if (c.required_unit_count <= 0) return;
    for (uint32_t t : c.required_unit_types) {
        std::vector<ObjectHandle> objs;
        for (ObjectHandle h : store_->owned_by(player)) {
            if (!store_->alive(h)) continue;
            const uint32_t ht = static_cast<uint32_t>(store_->type(h));
            const std::vector<uint32_t>& mem = special().type(ht).members;
            if (ht == t || std::find(mem.begin(), mem.end(), t) != mem.end()) objs.push_back(h);
        }
        if (objs.empty()) continue;
        if (!special().type(t).destroy_when_prereq) return;
        if (special().type(t).named_hero) {  // the first object gets a default-time respawn at X and is despawned
            hero_depart(objs.front(), planet, 0.0f);
            return;
        }
        // Candidates on a planet, a Get_Float(0, 4) weight each (list order), max-heap; pop Required_Unit_Count times.
        std::vector<std::pair<float, size_t>> heap;
        for (size_t i = 0; i < objs.size(); ++i) {
            if (location_of(objs[i]) == kInvalidPlanet) continue;
            heap.push_back({rng_->inline_range_float(0.0f, 4.0f), i});
        }
        // Max weight first; equal weights: earlier candidate first [inferred: heap tie order not recovered].
        std::stable_sort(heap.begin(), heap.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t k = 0; k < heap.size() && k < static_cast<size_t>(c.required_unit_count); ++k)
            destroy_object(objs[heap[k].second]);
        return;
    }
}

CorruptionCharge GalacticSim::corruption_charge(int32_t player, PlanetIndex planet, int8_t type, float fallback_cost) {
    if (!valid_player(player)) return CorruptionCharge::NoCredits;
    const CorruptionChoiceDef* c = corruption_choice(planet, type);
    const float cost = c ? c->credit_cost : fallback_cost;
    if (!(cost <= 0.0f || cost <= credits(player))) return CorruptionCharge::NoCredits;
    if (cost > 0.0f) add_credits(player, -cost, false);  // notify off (A2K_T10 Q3); charged BEFORE the unit check [H as read]
    if (c) {
        if (!corruption_requirements(player, planet, *c).units) return CorruptionCharge::UnitsUnmet;  // no refund [H]
        consume_prerequisites(player, planet, *c);
    }
    return CorruptionCharge::Charged;
}

void GalacticSim::count_corruption(int32_t player, int8_t type) {
    if (valid_player(player) && type >= 0 && type < 8)
        ++players_[static_cast<size_t>(player)].corruptions_completed[static_cast<size_t>(type)];
}

int32_t GalacticSim::corruptions_completed(int32_t player, int8_t type) const {
    if (!valid_player(player) || type < 0 || type >= 8) return 0;
    return players_[static_cast<size_t>(player)].corruptions_completed[static_cast<size_t>(type)];
}

bool GalacticSim::apply_corruption(ObjectHandle defiler, int32_t player, PlanetIndex planet) {
    // vf30 0x52b160 [H].
    if (corruption_choices(planet).empty()) {
        emit_special(GalacticEventKind::SpecialError, player, planet, defiler, kNoIndex, 0, -1);
        return false;
    }
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (ps.human) {  // the corruption dialog ("corruption_dialog" story hook); the choice is command kind 6 (apps/sim)
        emit_special(GalacticEventKind::SpecialDialog, player, planet, defiler, kNoIndex, 0, static_cast<int32_t>(kSpecialCorruption));
        return false;
    }
    if (!ps.ai) return false;
    const int32_t pick = corruption_ai_pick(player, planet);
    if (pick < 0) return false;
    const CorruptionChoiceDef c = corruption_choices(planet)[static_cast<size_t>(pick)];
    // Executor 0x52bf50, direct path (an AI never takes the mission path, L1_S4 4.5): credits then units, apply, the
    // completed counter (0x2820a0), departure: respawn at X with the default time, despawn (P4 5.5).
    if (corruption_charge(player, planet, c.type, c.credit_cost) != CorruptionCharge::Charged) return false;
    begin_corruption_gain(planet, c.type, player, 5.0f);  // GRC 4.3: direct path, 5 s transition (wrapper 0x3f6810)
    count_corruption(player, c.type);
    hero_depart(defiler, planet, 0.0f);
    return true;
}

// ---- Rebel tech theft (REMAINING_GAPS 1) -------------------------------------------------------------------------------

bool GalacticSim::slice_accepts(int32_t player, PlanetIndex planet) const {
    // vf5 0x619040 [H]: a planet not held by the slicer's player or an ally, a playable owner faction, >= 1 candidate.
    if (!valid_planet(planet) || !valid_player(player)) return false;
    const int32_t owner = planets_[planet].owner;
    return valid_player(owner) && !allied(player, owner) && faction_of(owner).is_playable && !slice_candidates(player).empty();
}

std::vector<SliceEntry> GalacticSim::slice_entries(int32_t player, PlanetIndex planet, uint32_t ability) const {
    std::vector<SliceEntry> out;
    if (!valid_player(player) || !valid_planet(planet) || ability >= special().abilities.size()) return out;
    const SpecialAbilityDef& a = special().abilities[ability];
    const PlanetState& d = planets_[planet];
    const TypeSpecial& x = special().type(d.type);
    const float m = std::max(0.0001f, players_[static_cast<size_t>(player)].tech_cost_mult);  // 0x281960
    const int32_t ground_level = static_cast<int32_t>(d.structures.size());  // D +0x130 [port: structure count]
    for (const uint32_t type : slice_candidates(player)) {  // 0x619680 per candidate
        const TypeInfo& t = rules_->types[type];
        const bool affinity = std::find(x.slice_affinity.begin(), x.slice_affinity.end(), type) != x.slice_affinity.end();
        const float ca = affinity ? a.chance_affinity : 0.0f;
        const float ka = affinity ? a.cost_affinity : 0.0f;
        SliceEntry e;
        e.type = type;
        e.price = std::max(0.0f, (a.cost_by_tech_availability.eval(x.tech_availability) + ka) * special().type(type).slice_cost * m);
        float b = 0.0f;
        if (t.build_cost > 0) {
            if (t.required_star_base > 0 || (t.dummy == kDummyStarBase && t.base_level == 1))
                b = a.chance_by_base_level.eval(static_cast<float>(d.starbase_level));
            else if (t.required_ground_base > 0 || t.dummy == kDummyGroundStructure)
                b = a.chance_by_base_level.eval(static_cast<float>(ground_level));
        }
        e.chance = std::clamp(1.0f + b + a.chance_by_difficulty.eval(x.slice_difficulty) + ca, 0.0f, 1.0f);
        out.push_back(e);
    }
    return out;
}

bool GalacticSim::apply_slicer(const SpecialAbilityDef& a, ObjectHandle slicer, int32_t player, PlanetIndex planet) {
    // vf30 0x6187a0 [H]: accept re-check, the faction pairing, then (no candidates) raise the tech and apply again.
    if (!slice_accepts(player, planet)) return false;
    if (!faction_pairing(player, planets_[planet].owner)) {
        emit_special(GalacticEventKind::SpecialError, player, planet, slicer, kNoIndex, 0, -1);
        return false;
    }
    const uint32_t ability = static_cast<uint32_t>(&a - special().abilities.data());
    std::vector<SliceEntry> entries = slice_entries(player, planet, ability);
    while (entries.empty()) {  // the vf30 recursion
        if (!raise_tech_level(player)) return false;  // at max tech: message only
        if (!slice_accepts(player, planet)) return false;
        entries = slice_entries(player, planet, ability);
    }
    // 4. R, drawn now: Min/Max[t] with t = the tech level (P +0x84) when the lists exist and t <= 4; else 0 (default time).
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    float r = 0.0f;
    const int32_t t = ps.tech_level;
    if (!a.slice_min_respawn.empty() && t >= 0 && t <= 4 && static_cast<size_t>(t) < a.slice_min_respawn.size())
        r = rng_->inline_range_float(a.slice_min_respawn[static_cast<size_t>(t)], a.slice_max_respawn[static_cast<size_t>(t)]);
    if (ps.human) {  // 5. the slice dialog (rows = slice_entries); a pick is command kind 2, Cancel sends nothing
        emit_special(GalacticEventKind::SpecialDialog, player, planet, slicer, kNoIndex,
                     static_cast<int32_t>(commands::quantize(kQuantDuration, r)), static_cast<int32_t>(kSpecialSlice));
        return false;
    }
    if (!ps.ai) return false;
    // 6. AI: affordable entries, weight 1 each, one Get_Float(0, count), first cumulative >= r.
    std::vector<size_t> cand;
    for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].price <= ps.account.credits) cand.push_back(i);
    if (cand.empty()) return false;
    const float x = rng_->inline_range_float(0.0f, static_cast<float>(cand.size()));
    size_t pick = cand.size() - 1;
    for (size_t k = 0; k < cand.size(); ++k)
        if (static_cast<float>(k + 1) >= x) {
            pick = k;
            break;
        }
    return slice_execute(player, planet, slicer, entries[cand[pick]], r, entries.size() == 1);
}

bool GalacticSim::slice_execute(int32_t player, PlanetIndex planet, ObjectHandle slicer, const SliceEntry& e,
                                float respawn_seconds, bool only_one) {
    // 0x619160 [H].
    if (!valid_player(player) || !valid_planet(planet) || !store_->alive(slicer)) return false;  // 1.
    if (e.price > players_[static_cast<size_t>(player)].account.credits) return false;          // 2. no draw, no despawn
    const int32_t owner = planets_[planet].owner;
    if (special().type(planets_[planet].type).planet_vigilance && special_type(slicer).generic_hero) {  // 3.
        emit_special(GalacticEventKind::Slice, player, planet, slicer, e.type, 4, owner);
        hero_depart(slicer, planet, 0.0f);
        return false;
    }
    const float s = rng_->inline_range_float(0.0f, 0.999f);  // 4. (0x1ffbb0)
    float r = respawn_seconds;
    const bool success = s < e.chance;
    if (success) {  // 5.
        add_credits(player, -e.price, false);  // notify off (A2K_T10_CREDIT_NOTIFY_RE Q3)
        unlock_type(player, e.type, 2);
        if (only_one) raise_tech_level(player);
        emit_special(GalacticEventKind::Slice, player, planet, slicer, e.type, 0, owner);
    } else {  // 6. k: 1 captured (R x 2), 2 lost effort, 3 cheated (charged)
        const int32_t k = rng_->range_int(1, 3);
        if (k == 1) r *= 2.0f;
        if (k == 3) add_credits(player, -e.price, false);  // notify off (A2K_T10_CREDIT_NOTIFY_RE Q3)
        emit_special(GalacticEventKind::Slice, player, planet, slicer, e.type, k, owner);
    }
    hero_depart(slicer, planet, r);  // 7.
    return success;
}

}  // namespace alamo::galactic
