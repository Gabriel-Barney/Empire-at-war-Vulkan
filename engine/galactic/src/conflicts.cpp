#include "alamo/galactic/conflicts.hpp"
#include "galactic_records.hpp"
#include "alamo/core/sim_crc.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

#include "alamo/data/game_database.hpp"
#include "alamo/galactic/bounty.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"

namespace alamo::galactic {

namespace {

std::string trimmed(std::string_view s) { return std::string(ascii_trim(s)); }

void note(std::vector<std::string>* d, std::string m) {
    if (d) d->push_back(std::move(m));
}

bool space_kind(UnitKind k) { return k == UnitKind::SpaceUnit || k == UnitKind::Squadron; }

int32_t terrain_index(std::string_view s) {
    static const char* const kNames[] = {"TEMPERATE", "ARCTIC", "DESERT", "FOREST", "SWAMP", "VOLCANIC", "URBAN", "SPACE"};
    for (int32_t i = 0; i < 8; ++i)
        if (ascii_iequals(s, kNames[i])) return i;
    return -1;
}

// [name-ok-begin: retail faction-name table 0x140b30568 (Rebel 0, Empire 1, Pirates 2, Underworld 4, Hutts 5),
// legacy docs/re/L1_S4_REMAINING.md, legacy docs/re/BATTLE_TRANSITIONS.md "defender faction index"]
int32_t map_faction_index(std::string_view name) {
    if (ascii_iequals(name, "Rebel")) return 0;
    if (ascii_iequals(name, "Empire")) return 1;
    if (ascii_iequals(name, "Pirates")) return 2;
    if (ascii_iequals(name, "Underworld")) return 4;
    if (ascii_iequals(name, "Hutts")) return 5;
    return 0;
}
// [name-ok-end]

}  // namespace

// ---- rules ----------------------------------------------------------------------------------------------------

const ConflictTypeInfo& ConflictRules::type(uint32_t t) const {
    static const ConflictTypeInfo kDefault{};
    return t < types.size() ? types[t] : kDefault;
}

const ConflictFactionInfo& ConflictRules::faction(uint32_t f) const {
    static const ConflictFactionInfo kDefault{};
    return f < factions.size() ? factions[f] : kDefault;
}

float ConflictFactionInfo::unit_cap_for_players(float players) const {
    // skai (SKIRMISH_SETUP §6): the interpolator sorts its points by x on first use, is piecewise linear between them and gives
    // 0 below the first / above the last point or with fewer than two points; the cap is its integer part (FoC: 2 players 9).
    if (land_skirmish_unit_cap.empty()) return -1.0f;
    std::vector<std::pair<float, float>> c = land_skirmish_unit_cap;
    std::stable_sort(c.begin(), c.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (c.size() < 2 || players < c.front().first || players > c.back().first) return 0.0f;
    for (size_t i = 1; i < c.size(); ++i) {
        if (players > c[i].first) continue;
        const float span = c[i].first - c[i - 1].first;
        const float v = span > 0.0f ? c[i - 1].second + (c[i].second - c[i - 1].second) * ((players - c[i - 1].first) / span) : c[i].second;
        return std::floor(v);
    }
    return std::floor(c.back().second);
}

bool load_conflict_rules(const FileProvider& provider, const data::GameDatabase& db, const objects::GameObjectTypes& types,
                         const GalacticRules& galactic, ConflictRules& out, std::vector<std::string>* diag) {
    const data::GameConstants& g = db.constants();
    AutoResolveConstants& a = out.auto_resolve;
    a.attrition_allowance = g.get_float("AutoResolveAttritionAllowanceFactor", a.attrition_allowance);
    a.transport_losses = g.get_float("AutoResolveTransportLosses", a.transport_losses);
    a.loser_attrition = g.get_float("AutoResolveLoserAttrition", a.loser_attrition);
    a.winner_attrition = g.get_float("AutoResolveWinnerAttrition", a.winner_attrition);
    a.retreat_loser_attrition = g.get_float("RetreatAutoResolveLoserAttrition", a.retreat_loser_attrition);
    a.retreat_winner_attrition = g.get_float("RetreatAutoResolveWinnerAttrition", a.retreat_winner_attrition);
    a.tactical_multiplier = g.get_float("Auto_Resolve_Tactical_Multiplier", a.tactical_multiplier);
    a.display_time = g.get_float("AutoResolveDisplayTime", a.display_time);
    out.overrun_multiple = g.get_float("Overrun_Auto_Resolve_Multiple", 0.0f);
    out.queue_tactical_battles = g.get_bool("Strategic_Queue_Tactical_Battles", true);
    out.always_bypass_autoresolve = g.get_bool("AlwaysBypassAutoResolve", false);
    out.space_auto_resolve_delay = g.get_float("Space_Auto_Resolve_Delay_Seconds", out.space_auto_resolve_delay);
    out.land_auto_resolve_delay = g.get_float("Land_Auto_Resolve_Delay_Seconds", out.land_auto_resolve_delay);
    out.space_retreat_allowed = g.get_float("Space_Retreat_Allowed_Countdown_Seconds", out.space_retreat_allowed);
    out.land_retreat_allowed = g.get_float("Land_Retreat_Allowed_Countdown_Seconds", out.land_retreat_allowed);
    out.land_base_destruction_forces_retreat = g.get_bool("Land_Base_Destruction_Forces_Retreat", false);
    out.space_station_destruction_forces_retreat = g.get_bool("Space_Station_Destruction_Forces_Retreat", false);

    const objects::EnumConverter& cat = types.enums().get(objects::EnumId::GameObjectCategory);
    auto category_mask = [&cat](std::string_view name) -> uint64_t {
        const auto v = cat.lookup(name);
        return v ? static_cast<uint64_t>(*v) : 0u;
    };
    out.super_category = category_mask("Super");
    for (const char* n : {"NalHutta", "NalHutta_Story"})  // a2m r2 (A2M_R2_RE_B §2.3 case B)
        if (const objects::TypeIndex t = types.resolve_name(n); t != objects::kNone) out.nalhutta_types.push_back(static_cast<uint32_t>(t));
    // OI galactic (TACTICAL_GAPS 4.2): land split constants (same reading as the battle host's BattleCatalog).
    {
        auto words = [](std::string_view s, bool bars) {
            std::vector<std::string> w;
            std::string cur;
            for (const char c : s) {
                const bool sep = c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n' || (bars && c == '|');
                if (!sep) cur.push_back(c);
                else if (!cur.empty()) w.push_back(std::exchange(cur, {}));
            }
            if (!cur.empty()) w.push_back(cur);
            return w;
        };
        if (const auto v = g.get("Preferred_Pathfinder_Types")) out.preferred_pathfinder_types = words(*v, false);
        if (const auto v = g.get("Raid_Force_Required_Faction")) out.raid_required_faction = trimmed(*v);
        auto mask = [&](std::string_view tag) {
            uint64_t m = 0;
            if (const auto v = g.get(tag))
                for (const std::string& w : words(*v, true)) m |= category_mask(w);
            return m;
        };
        out.raid_free_mask = mask("Raid_Force_Free_Object_Category_Mask");
        out.raid_limited_mask = mask("Raid_Force_Limited_Object_Category_Mask");
        out.raid_max_limited = g.shared.raid_force_max_limited_objects.value_or(0);  // GameConstants::shared
        out.raid_max_heroes = g.shared.raid_force_max_heros.value_or(0);
    }

    // Per type.
    out.types.assign(types.size(), ConflictTypeInfo{});
    const BountyTable bounty_table = load_bounty_table(g, types);  // a2m r2
    for (objects::TypeIndex t = 0; t < types.size(); ++t) {
        ConflictTypeInfo& i = out.types[t];
        i.categories = types.get(t, objects::tags::CategoryMask);
        i.bounty = static_cast<int32_t>(type_bounty(bounty_table, types, t));
        i.population = types.columns().population_value[t];
        if (!types.get_string(t, objects::tags::Space_Override_Population_Value).empty())
            i.space_population_override = types.get(t, objects::tags::Space_Override_Population_Value);
        if (!types.get_string(t, objects::tags::Land_Override_Population_Value).empty())
            i.land_population_override = types.get(t, objects::tags::Land_Override_Population_Value);
        i.hero = types.get(t, objects::tags::Is_Named_Hero);
        i.super_killer = types.get(t, objects::tags::Is_Super_Weapon_Killer);
        i.super_weapon = types.has_behavior(t, objects::BehaviorSet::Space, objects::beh::TacticalSuperWeapon);  // trl2 t07
        i.prevents_story_autoresolve = types.get(t, objects::tags::Prevents_Story_Campaign_Autoresolve);
        i.respawn_whole_team = types.get(t, objects::tags::Respawn_Whole_Team_When_Killed);  // mcx4 t05 (§9 / §13)
        i.company = !types.get(t, objects::tags::Company_Units).empty();
        // MCX4_T09_RE_ANSWERS Q9 (0x374010 over the type's <Abilities>): an ability with a non-zero
        // Unit_Strength_Category mask and a non-zero Unit_Strength_Factor gives one (bit, factor) pair per set low bit.
        // Shipped data sets no factor, so every pair list is empty in base FoC.
        for (const objects::FieldIndex f : types.sub_objects(t, objects::tags::Abilities)) {
            const objects::ObjectTypeDatabase& raw = types.raw();
            const objects::FieldColumns& fc = raw.fields();
            uint64_t m = 0;
            float factor = 0.0f;
            for (objects::FieldIndex c = f + 1; c < fc.size() && fc.depth[c] > fc.depth[f]; ++c) {
                if (fc.parent[c] != f) continue;
                const std::string_view tag = raw.tag_name(c);
                if (ascii_iequals(tag, "Unit_Strength_Category")) {
                    m = 0;  // "Capital | Corvette | ...": names split at '|', ',' and blanks (mask code 0x56)
                    const std::string_view v = fc.text[c];
                    size_t at = 0;
                    while (at < v.size()) {
                        size_t end = at;
                        while (end < v.size() && v[end] != '|' && v[end] != ',' && v[end] != ' ' && v[end] != '\t' &&
                               v[end] != '\r' && v[end] != '\n')
                            ++end;
                        if (end > at) m |= category_mask(v.substr(at, end - at));
                        at = end + 1;
                    }
                } else if (ascii_iequals(tag, "Unit_Strength_Factor")) {
                    factor = static_cast<float>(objects::c_atof(trimmed(fc.text[c])));
                }
            }
            if (m == 0 || factor == 0.0f) continue;
            for (uint8_t k = 0; k < 32; ++k)
                if ((m >> k) & 1u) i.strength_bonus.emplace_back(k, factor);
        }
        for (const objects::ListTag* k : {&objects::tags::Squadron_Units, &objects::tags::Company_Units})
            for (std::string_view m : types.get(t, *k)) {
                const objects::TypeIndex mt = types.resolve_name(trimmed(m));
                if (mt == objects::kNone) continue;
                bool found = false;
                for (auto& [ty, n] : i.members)
                    if (ty == mt) {
                        ++n;
                        found = true;
                    }
                if (!found) i.members.emplace_back(static_cast<uint32_t>(mt), 1);
            }
        // #193: Starting_Spawned_Units_Tech_0..5, read as the AI's spawn lists (galactic_ai.cpp type_count_list): "Type, N"
        // or "Type N" in one token, else "Type" "N" as two tokens (the count token consumed only when it parses).
        static constexpr const objects::ListTag* kSpawnedTech[] = {
            &objects::tags::Starting_Spawned_Units_Tech_0, &objects::tags::Starting_Spawned_Units_Tech_1,
            &objects::tags::Starting_Spawned_Units_Tech_2, &objects::tags::Starting_Spawned_Units_Tech_3,
            &objects::tags::Starting_Spawned_Units_Tech_4, &objects::tags::Starting_Spawned_Units_Tech_5};
        static_assert(std::size(kSpawnedTech) == std::tuple_size_v<decltype(i.spawned)>);
        for (size_t k = 0; k < std::size(kSpawnedTech); ++k) {
            const auto toks = types.get(t, *kSpawnedTech[k]);
            const auto parse_count = [](std::string_view s, int32_t& out) {  // a whole decimal integer, no overflow
                s = ascii_trim(s);
                if (s.empty() || s.size() > 9) return false;
                int32_t n = 0;
                for (const char ch : s) {
                    if (ch < '0' || ch > '9') return false;
                    n = n * 10 + (ch - '0');
                }
                out = n;
                return true;
            };
            for (size_t q = 0; q < toks.size(); ++q) {
                std::string_view name = ascii_trim(toks[q]);
                int32_t n = 0;
                bool ok = false;
                const size_t cut = name.find(',') != std::string_view::npos ? name.find(',') : name.find_last_of(" \t");
                if (cut != std::string_view::npos) {
                    ok = parse_count(name.substr(cut + 1), n);
                    name = ascii_trim(name.substr(0, cut));
                } else if (q + 1 < toks.size()) {
                    ok = parse_count(toks[q + 1], n);
                    if (ok) ++q;
                }
                const objects::TypeIndex mt = ok && !name.empty() ? types.resolve_name(name) : objects::kNone;
                // [port] a zero count adds no piece (none in the shipped data; tier 1, the auto-resolve parity refs)
                if (mt != objects::kNone && n > 0) i.spawned[k].emplace_back(static_cast<uint32_t>(mt), n);
            }
        }
        i.space_map = trimmed(types.get(t, objects::tags::Space_Tactical_Map));
        i.land_map = trimmed(types.get(t, objects::tags::Land_Tactical_Map));
        const std::string terrain = trimmed(types.get(t, objects::tags::Terrain));
        i.terrain = terrain.empty() ? -1 : terrain_index(terrain);
        if (t < galactic.types.size() && galactic.types[t].kind == UnitKind::StarBase) {
            std::string name = galactic.types[t].name;
            if (!name.empty() && name.back() > '1' && name.back() <= '9') {
                name.back() = static_cast<char>(name.back() - 1);
                const uint32_t lower = galactic.find_type(name);
                if (lower < galactic.types.size() && galactic.types[lower].kind == UnitKind::StarBase) i.lower_starbase = lower;
            }
        }
    }

    // Factions (FactionFiles.xml list order; matched to GalacticRules by name).
    out.factions.assign(galactic.factions.size(), ConflictFactionInfo{});
    for (size_t f = 0; f < galactic.factions.size(); ++f) out.factions[f].map_faction = map_faction_index(galactic.factions[f].name);
    // every <Faction> definition in list order (duplicates included) from the one FactionFiles.xml parse
    // (galactic_rules.cpp load_factions); a later definition's fields override, as when the XML was read here.
    for (const FactionRules& fr : galactic.factions) {
        const uint32_t fi = galactic.find_faction(fr.name);
        if (fi >= out.factions.size()) continue;
        ConflictFactionInfo& ci = out.factions[fi];
        auto num = [&fr](const char* tag, float fallback) {
            const std::string_view v = fr.xml_text(tag);
            return v.empty() ? fallback : static_cast<float>(objects::c_atof(v));
        };
        ci.space_unit_cap = num("Space_Tactical_Unit_Cap", ci.space_unit_cap);
        ci.space_retreat_countdown = num("Space_Retreat_Countdown_Seconds", ci.space_retreat_countdown);
        ci.land_retreat_countdown = num("Land_Retreat_Countdown_Seconds", ci.land_retreat_countdown);
        ci.space_retreat_damage_mod = num("Space_Retreat_Units_Damaged_Mod_Factor", ci.space_retreat_damage_mod);
        ci.land_retreat_damage_mod = num("Land_Retreat_Units_Damaged_Mod_Factor", ci.land_retreat_damage_mod);
        ci.space_retreat_pursue = num("Space_Retreat_Pursue_Max_Speed_Mod_Factor", ci.space_retreat_pursue);  // trn1 t06
        ci.land_retreat_pursue = num("Land_Retreat_Pursue_Max_Speed_Mod_Factor", ci.land_retreat_pursue);
        if (const std::string_view sc = fr.xml_text("Scatters_From_Crushers"); !sc.empty())  // s78n t14 part B
            ci.scatters_from_crushers = data::parse_type_bool(data::trim(sc));  // bool code 0x0: "1" or Y / y / T / t
        {  // t50: "players, cap, players, cap, ..." (numbers separated by commas / blanks)
            const std::string_view curve = fr.xml_text("Land_Skirmish_Unit_Cap_By_Player_Count");
            std::vector<float> v;
            size_t at = 0;
            const auto sep = [](char ch) { return ch == ',' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; };
            while (at < curve.size()) {
                while (at < curve.size() && sep(curve[at])) ++at;
                size_t end = at;
                while (end < curve.size() && !sep(curve[end])) ++end;
                if (end > at) v.push_back(static_cast<float>(objects::c_atof(curve.substr(at, end - at))));
                at = end;
            }
            ci.land_skirmish_unit_cap.clear();
            for (size_t k = 0; k + 1 < v.size(); k += 2) ci.land_skirmish_unit_cap.emplace_back(v[k], v[k + 1]);
        }
    }
    if (galactic.factions.empty()) note(diag, "conflicts: no factions in the galactic rules (default unit caps)");

    // AI contrast table.
    bool ok = true;
    std::vector<uint8_t> bytes;
    if (provider.read("Data\\Scripts\\Library\\PGAICommands.lua", bytes)) {
        const std::string_view src(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!out.contrast.parse_lua(src, category_mask, diag)) ok = false;
    } else {
        note(diag, "conflicts: Data\\Scripts\\Library\\PGAICommands.lua not found (no contrast table)");
        ok = false;
    }
    return ok;
}

// ---- log ---------------------------------------------------------------------------------------------------------

std::string ConflictLogEntry::text(const GalacticSim& sim) const {
    auto planet_name = [&sim](PlanetIndex p) {
        return p < sim.map().planets.name.size() ? std::string(sim.map().planets.name[p]) : std::string("?");
    };
    auto faction = [&sim](int32_t p) -> std::string {
        if (p < 0 || static_cast<size_t>(p) >= sim.players().size()) return "-";
        const uint32_t f = sim.players()[static_cast<size_t>(p)].faction;
        return f < sim.rules().factions.size() ? sim.rules().factions[f].name : "?";
    };
    std::string s = "tick " + std::to_string(tick) + " gframe " + std::to_string(galactic_frame) +
                    (kind == ConflictKind::Space ? " space " : " land ") + planet_name(planet) + " " + faction(attacker) +
                    " vs " + faction(defender) + ": ";
    if (how == 0) return s + "dropped";
    s += how == 1 ? "auto-resolved" : "tactical " + map;
    s += ", winner " + faction(winner) + ", loser " + faction(loser) + ", retreat " + faction(retreating) +
         ", losses att " + std::to_string(attacker_losses) + " def " + std::to_string(defender_losses);
    if (how == 1) s += ", draws " + std::to_string(rng_draws);
    return s;
}

// ---- manager -----------------------------------------------------------------------------------------------------

ConflictManager::ConflictManager(GalacticSim& sim, const ConflictRules& rules, SimRng& rng, ConflictConfig cfg)
    : sim_(&sim), rules_(&rules), rng_(&rng), cfg_(cfg) {
    planet_map_.assign(sim.planets().size(), std::string());
}

ConflictManager::~ConflictManager() { detach(); }

void ConflictManager::detach() {
    if (sim_->conflict_hooks() == this) sim_->set_conflict_hooks(nullptr);
}

bool ConflictManager::human(int32_t player) const {
    return player >= 0 && static_cast<size_t>(player) < sim_->players().size() && sim_->players()[static_cast<size_t>(player)].human;
}

void ConflictManager::raise_pause() {
    if (pause_held_ > 0) return;  // 0x28bb80: only if not raised yet
    pause_held_ = 1;
    if (pause) pause(true);
    else sim_->push_pause();
}

void ConflictManager::release_pause() {
    if (pause_held_ == 0) return;
    pause_held_ = 0;
    if (pause) pause(false);
    else sim_->pop_pause();
}

// ---- participants ----

// #754 (legacy MCX4_T11_T12_RE_ANSWERS B2 note [H]: 0x2a00b0 queues a flagged unit of an arriving fleet entry and creates
// it inside the fleet's flagship). Per fleet in orbit of the side's player: the flagship is the fleet lead (#515's
// pathfinder mark, BATTLE_TRANSITIONS §2.3 rule 3 [M: that this lead is 0x2a00b0's flagship id was not read]); each
// content that is not a space unit and whose type, or a company member's type, has Attach_To_Flagship_During_Space_Battle
// rides in it (FoC: the hero teams). [M] a fleet without a flagship in the start forces: none (retail creates the unit
// normally for the "no flagship id" value 0x3fffff and not at all without the 0x390740 container; not modelled). A lead
// that split_space_forces put in the reserve is not a flagship here either, so its fleet's contents stay out [M: whether
// retail creates them with the lead when it arrives; #759 decides with the goldens].
void ConflictManager::add_flagship_contents(PlanetIndex planet, BattleForces& f) const {
    if (planet >= sim_->planets().size()) return;
    const auto& store = sim_->store();
    const auto& types = sim_->rules().types;
    for (uint32_t fi : sim_->planets()[planet].orbit) {
        const FleetState& fl = sim_->fleets()[fi];
        if (!fl.alive || fl.moving || fl.owner != f.player) continue;
        ObjectHandle lead;
        for (ObjectHandle m : fl.contents)
            if (store.alive(m) && sim_->pathfinder(m) && std::find(f.start.begin(), f.start.end(), m) != f.start.end()) {
                lead = m;
                break;
            }
        if (!store.alive(lead)) continue;
        for (ObjectHandle m : fl.contents) {
            if (!store.alive(m)) continue;
            const auto t = static_cast<uint32_t>(store.type(m));
            if (t >= types.size() || space_kind(types[t].kind)) continue;
            // the flag is read per created unit: the content's own type, or a member of a company (a hero team)
            bool flagged = types[t].attach_to_flagship;
            for (const auto& [mt, n] : rules_->type(t).members) flagged = flagged || (mt < types.size() && types[mt].attach_to_flagship);
            if (flagged) f.flagship_contents.push_back({m, lead});
        }
    }
}

std::vector<ObjectHandle> ConflictManager::orbit_contents(PlanetIndex planet, int32_t player, bool (*keep)(UnitKind)) const {
    std::vector<ObjectHandle> out;
    if (planet >= sim_->planets().size()) return out;
    const auto& store = sim_->store();
    for (uint32_t fi : sim_->planets()[planet].orbit) {
        const FleetState& f = sim_->fleets()[fi];
        if (!f.alive || f.moving || f.owner != player) continue;
        for (ObjectHandle m : f.contents) {
            if (!store.alive(m)) continue;
            const uint32_t t = static_cast<uint32_t>(store.type(m));
            if (t < sim_->rules().types.size() && keep(sim_->rules().types[t].kind)) out.push_back(m);
        }
    }
    return out;
}

std::vector<ObjectHandle> ConflictManager::orbit_units(PlanetIndex planet, int32_t player) const {
    return orbit_contents(planet, player, space_kind);
}

std::vector<ObjectHandle> ConflictManager::orbit_cargo(PlanetIndex planet, int32_t player) const {
    return orbit_contents(planet, player, [](UnitKind k) { return k == UnitKind::GroundUnit; });
}

std::vector<ObjectHandle> ConflictManager::surface_units(PlanetIndex planet, int32_t player) const {
    std::vector<ObjectHandle> out;
    if (planet >= sim_->planets().size()) return out;
    for (ObjectHandle u : sim_->planets()[planet].surface)
        if (sim_->store().alive(u) && sim_->store().owner(u) == player) out.push_back(u);
    return out;
}

float ConflictManager::unit_power(ObjectHandle h) const {
    const uint32_t t = static_cast<uint32_t>(sim_->store().type(h));
    const auto& ti = sim_->rules().types;
    float p = t < ti.size() ? ti[t].ai_combat_power : 0.0f;
    if (sim_->company_survivors(h)) {  // a company that lost members
        for (const uint32_t mt : *sim_->company_survivors(h))
            if (mt < ti.size()) p += ti[mt].ai_combat_power;
        return p;
    }
    for (const auto& [mt, n] : rules_->type(t).members)
        if (mt < ti.size()) p += static_cast<float>(n) * ti[mt].ai_combat_power;
    return p;
}

bool ConflictManager::can_fight_space(ObjectHandle h) const { return unit_power(h) > 0.0f; }

std::vector<ObjectHandle> ConflictManager::overrun_units(const ConflictInfo& rec, bool defender, bool space) const {
    const int32_t player = defender ? rec.defender : rec.attacker;
    if (space) return orbit_units(rec.planet, player);
    std::vector<ObjectHandle> out = surface_units(rec.planet, player);
    if (!defender)  // the ground power the attacker's orbit fleets carry
        for (ObjectHandle h : orbit_cargo(rec.planet, player)) out.push_back(h);
    return out;
}

float ConflictManager::overrun_strength(const ConflictInfo& rec, bool defender, bool space) const {
    // 0x2ab880 (AI_GALACTIC_TOKENS §9.12) [H]: planet by id, none -> 0.
    if (rec.planet >= sim_->planets().size()) return 0.0f;
    float s = 0.0f;
    for (ObjectHandle h : overrun_units(rec, defender, space)) s += unit_power(h);
    if (!defender) return s;
    const PlanetState& p = sim_->planets()[rec.planet];
    const auto& types = sim_->rules().types;
    if (!space) {
        // + every D+0x158 structure's power, then + 0x4b8000(D, all bits), both in list order and float.
        for (ObjectHandle st : p.structures) {
            if (!sim_->store().alive(st)) continue;
            const auto t = static_cast<uint32_t>(sim_->store().type(st));
            if (t < types.size()) s += types[t].ai_combat_power;
        }
        float records = 0.0f;
        for (const PersistedBuiltObject& b : p.built_objects)
            if (b.type < types.size() && rules_->type(b.type).categories != 0) records += types[b.type].ai_combat_power;
        return s + records;
    }
    // + the starbase type for level D+0x148 and the defender's faction (0x407b60(type table, level, faction, 0x5C)).
    if (p.starbase_level != 0 && rec.defender >= 0 && static_cast<size_t>(rec.defender) < sim_->players().size()) {
        const uint32_t faction = sim_->players()[static_cast<size_t>(rec.defender)].faction;
        for (const TypeInfo& t : types) {
            if (!is_star_base_type(t) || t.base_level != p.starbase_level) continue;
            if (!t.affiliation.empty() && std::find(t.affiliation.begin(), t.affiliation.end(), faction) == t.affiliation.end()) continue;
            s += t.ai_combat_power;
            break;
        }
    }
    return s;
}

bool ConflictManager::has_hero(const std::vector<ObjectHandle>& units) const {
    for (ObjectHandle h : units) {
        const uint32_t t = static_cast<uint32_t>(sim_->store().type(h));
        if (rules_->type(t).hero) return true;
        if (const std::vector<uint32_t>* s = sim_->company_survivors(h)) {  // mcx4 t22
            for (const uint32_t mt : *s)
                if (rules_->type(mt).hero) return true;
            continue;
        }
        for (const auto& [mt, n] : rules_->type(t).members)
            if (rules_->type(mt).hero) return true;
    }
    return false;
}

// ---- queueing ----

bool ConflictManager::initiate_space_conflict(PlanetIndex planet, int32_t attacker, int32_t defender, std::string map,
                                              bool at_front) {
    if (planet >= sim_->planets().size() || !sim_->planets()[planet].is_planet) return false;
    const PlanetState& p = sim_->planets()[planet];
    if (defender == kNoPlayer) {
        for (uint32_t fi : p.orbit) {
            const FleetState& f = sim_->fleets()[fi];
            if (f.alive && !f.moving && f.owner != attacker && sim_->is_hostile(f.owner, attacker)) {
                defender = f.owner;
                break;
            }
        }
        if (defender == kNoPlayer && p.starbase_level > 0 && !sim_->allied(p.starbase_owner, attacker) && p.starbase_owner != attacker)
            defender = p.starbase_owner;
    }
    if (defender == kNoPlayer || defender == attacker) return false;
    for (const ConflictInfo& c : space_q_)
        if (c.planet == planet && c.attacker == attacker) return false;  // [port] already queued
    ConflictInfo c;
    c.kind = ConflictKind::Space;
    c.planet = planet;
    c.attacker = attacker;
    c.defender = defender;
    c.map = std::move(map);
    if (at_front) space_q_.insert(space_q_.begin(), std::move(c));
    else space_q_.push_back(std::move(c));
    sim_->set_in_battle(planet, true);
    return true;
}

bool ConflictManager::land_invade(PlanetIndex planet, std::vector<ObjectHandle> units, int32_t attacker, int32_t defender,
                                  std::string map, bool at_front) {
    if (planet >= sim_->planets().size() || !sim_->planets()[planet].is_planet) return false;
    const PlanetState& p = sim_->planets()[planet];
    const auto& store = sim_->store();
    if (defender == kNoPlayer) {
        for (ObjectHandle s : p.structures)  // ground-base owner when the base level > 0
            if (store.alive(s)) {
                defender = store.owner(s);
                break;
            }
        if (defender == kNoPlayer && p.owner != kNoPlayer && p.owner != sim_->neutral_player() &&
            (p.owner == attacker || !sim_->allied(p.owner, attacker)))  // own planet: no conflict below; ally: not a defender
            defender = p.owner;
        if (defender == kNoPlayer)
            for (ObjectHandle u : p.surface)
                if (store.alive(u)) {
                    defender = store.owner(u);
                    break;
                }
    }
    if (defender == kNoPlayer || defender == attacker) return false;
    ConflictInfo c;
    c.kind = ConflictKind::Land;
    c.planet = planet;
    c.attacker = attacker;
    c.defender = defender;
    c.units = std::move(units);
    c.map = std::move(map);
    if (at_front) land_q_.insert(land_q_.begin(), std::move(c));
    else land_q_.push_back(std::move(c));
    sim_->set_in_battle(planet, true);
    return true;
}

void ConflictManager::on_space_conflict(PlanetIndex planet, int32_t attacker) { initiate_space_conflict(planet, attacker); }

bool ConflictManager::on_invade(int32_t attacker, PlanetIndex planet, std::span<const ObjectHandle> units) {
    return land_invade(planet, std::vector<ObjectHandle>(units.begin(), units.end()), attacker);
}

bool ConflictManager::in_queued_conflict(int32_t player) const {
    if (player == kNoPlayer) return false;
    for (const std::vector<ConflictInfo>* q : {&space_q_, &land_q_})
        for (const ConflictInfo& c : *q)
            if (c.attacker == player || c.defender == player) return true;
    return false;
}

void ConflictManager::evacuate_owner_change(PlanetIndex planet, int32_t player) {
    // #189 (docs/re/CHANGE_OWNER_EVACUATION.md) [H]: 0x3f7280 calls 0x2ba6c0(planet, old owner), then 0x2ba850(planet, old
    // owner, 0): the battle retreat's two steps, in that order.
    if (player == kNoPlayer || planet >= sim_->planets().size()) return;
    retreat_fleets(player, planet);
    retreat_ground(player, planet);
}

void ConflictManager::refresh_in_battle(PlanetIndex planet) {
    bool on = false;
    for (const ConflictInfo& c : space_q_) on = on || c.planet == planet;
    for (const ConflictInfo& c : land_q_) on = on || c.planet == planet;
    sim_->set_in_battle(planet, on);
}

// ---- state machine ----

bool ConflictManager::validate(const ConflictInfo& c) const {
    if (c.attacker == c.defender) return false;
    const PlanetState& p = sim_->planets()[c.planet];
    if (c.kind == ConflictKind::Space) {
        bool att = false, def = false;
        for (ObjectHandle h : orbit_units(c.planet, c.attacker)) att = att || can_fight_space(h);
        for (ObjectHandle h : orbit_units(c.planet, c.defender)) def = def || can_fight_space(h);
        const bool starbase = p.starbase_level > 0 && p.starbase_owner == c.defender && sim_->store().alive(p.starbase);
        return att && (def || starbase);
    }
    bool att = false, def = false;
    const std::vector<ObjectHandle> cargo = orbit_cargo(c.planet, c.attacker);
    for (ObjectHandle u : c.units) att = att || std::find(cargo.begin(), cargo.end(), u) != cargo.end();
    def = !surface_units(c.planet, c.defender).empty();
    for (ObjectHandle s : p.structures) def = def || (sim_->store().alive(s) && sim_->store().owner(s) == c.defender);
    return att && def;
}

void ConflictManager::pop_head(ConflictKind kind) {
    std::vector<ConflictInfo>& q = queue(kind);
    if (!q.empty()) {
        const PlanetIndex planet = q.front().planet;
        q.erase(q.begin());
        refresh_in_battle(planet);
    }
    reset_machine();
}

void ConflictManager::reset_machine() {
    state_ = ConflictState::Idle;
    force_ = false;
    retreating_ = kNoPlayer;
    has_choice_ = false;
    choice_ = BattleChoice::Pending;
    ar_in_ = AutoResolveInput{};
    ar_objects_.clear();
    ar_cargo_.clear();
}

ConflictLogEntry ConflictManager::log_entry(const ConflictInfo& c, uint8_t how) const {
    ConflictLogEntry e;
    e.tick = tick_;
    e.galactic_frame = sim_->frame();
    e.kind = c.kind;
    e.planet = c.planet;
    e.attacker = c.attacker;
    e.defender = c.defender;
    e.how = how;
    return e;
}

bool ConflictManager::yield_to_linked() {
    if (state_ == ConflictState::Idle || state_ == ConflictState::InBattle) return false;
    release_pause();
    reset_machine();
    return true;
}

void ConflictManager::drop_head(ConflictKind kind, bool log_it) {
    const std::vector<ConflictInfo>& q = queue(kind);
    if (q.empty()) return;
    if (log_it) log_.push_back(log_entry(q.front(), 0));
    release_pause();
    pop_head(kind);
}

void ConflictManager::choose(BattleChoice c) {
    if (state_ != ConflictState::Vote || c == BattleChoice::Pending) return;
    has_choice_ = true;
    choice_ = c;
}

void ConflictManager::apply_choice(BattleChoice c, const ConflictInfo& head) {
    switch (c) {
        case BattleChoice::Fight: state_ = ConflictState::StartBattle; break;
        case BattleChoice::Retreat:
            retreating_ = human(head.attacker) ? head.attacker : head.defender;
            force_ = false;
            state_ = ConflictState::AutoSetup;
            break;
        default:  // Auto-Resolve (0x347850): state 6 with the force flag (GOM+0x634), resolves this tick
            force_ = true;  // (GALACTIC_DIALOGS §1.5 / §3.1)
            state_ = ConflictState::AutoSetup;
            break;
    }
}

void ConflictManager::on_service_tail() {
    ++tick_;
    // S10-int (L1/S4 ask): GalacticSim::change_owner on a planet (Lua / story forced transfer, GE 4.2) clears the
    // planet's in_battle flag. Every queued conflict sets it (refresh_in_battle), so a queued conflict on a planet
    // whose flag is clear was cancelled by the transfer: drop it (logged as dropped), except the active head.
    std::vector<PlanetIndex> dropped;
    for (ConflictKind kind : {ConflictKind::Space, ConflictKind::Land}) {
        std::vector<ConflictInfo>& q = queue(kind);
        const size_t keep = (state_ != ConflictState::Idle && active_ == kind) ? 1u : 0u;
        for (size_t i = keep; i < q.size();) {
            const PlanetIndex planet = q[i].planet;
            if (planet >= sim_->planets().size() || sim_->planets()[planet].in_battle) {
                ++i;
                continue;
            }
            log_.push_back(log_entry(q[i], 0));
            q.erase(q.begin() + static_cast<std::ptrdiff_t>(i));
            dropped.push_back(planet);
        }
    }
    for (PlanetIndex planet : dropped) refresh_in_battle(planet);  // the active head (if any) keeps its flag
    // Space head first, then the land head; one conflict is active at a time (shared state).
    if (!space_q_.empty() && (state_ == ConflictState::Idle || active_ == ConflictKind::Space)) run(ConflictKind::Space);
    if (!land_q_.empty() && (state_ == ConflictState::Idle || active_ == ConflictKind::Land)) run(ConflictKind::Land);
}

void ConflictManager::run(ConflictKind kind) {
    std::vector<ConflictInfo>& q = queue(kind);
    if (q.empty()) return;
    if (state_ != ConflictState::AutoRunning && state_ != ConflictState::InBattle && !validate(q.front())) {
        // AI_GALACTIC_TOKENS §9.4, 0x2b76a0 site A (invasion without a battle): a land head that fails validation while one
        // of its invading units still exists and attacker != defender keeps only the attacker's persisted built objects
        // [port: the rest of site A, the units' landing and the InvasionResult, is the port's existing path].
        const ConflictInfo& h = q.front();
        if (kind == ConflictKind::Land && h.attacker != h.defender &&
            std::any_of(h.units.begin(), h.units.end(), [this](ObjectHandle u) { return sim_->store().alive(u); }))
            sim_->keep_built_objects(h.planet, h.attacker);
        drop_head(kind, true);
        return;
    }
    for (int guard = 0; guard < 16; ++guard) {
        const ConflictInfo& head = q.front();
        switch (state_) {
            case ConflictState::Idle:
                active_ = kind;
                state_ = ConflictState::Decide;
                continue;
            case ConflictState::Decide: {
                if (kind == ConflictKind::Space && on_space_decide) {  // the story manager's orbit record
                    const int32_t local = sim_->local_player();
                    if (local != kNoPlayer && (head.attacker == local || head.defender == local)) on_space_decide(head);
                }
                const bool hum = human(head.attacker) || human(head.defender);
                int32_t overrun_loser = kNoPlayer;
                // mcx4 t07 (Q7.6): the story / campaign auto-resolve lock suppresses the overrun check (not the exclusion list).
                if (rules_->overrun_multiple != 0.0f && cfg_.overrun_check && !story_locked(head)) {
                    // the side strengths of 0x2ab880 (overrun_strength, AI_GALACTIC_TOKENS §9.12).
                    const bool space = kind == ConflictKind::Space;
                    const float ap = overrun_strength(head, false, space), dp = overrun_strength(head, true, space);
                    const float mx = std::max(ap, dp), mn = std::min(ap, dp);
                    if (mx > mn * rules_->overrun_multiple) {
                        const bool att_weaker = ap < dp;
                        if (!has_hero(overrun_units(head, !att_weaker, space)))
                            overrun_loser = att_weaker ? head.attacker : head.defender;
                    }
                }
                const int32_t local = sim_->local_player();
                const bool local_in = local != kNoPlayer && (head.attacker == local || head.defender == local);
                const bool always = cfg_.always_auto_resolve && local_in && !story_locked(head);  // #467
                if ((!hum && !cfg_.fight_ai_battles) || overrun_loser != kNoPlayer || always) {
                    force_ = true;
                    retreating_ = overrun_loser;
                    state_ = ConflictState::AutoSetup;
                    continue;
                }
                if (!hum) {
                    state_ = ConflictState::StartBattle;
                    continue;
                }
                raise_pause();  // the pending-battle vote / dialog (state 0)
                const BattleChoice c = decide ? decide(head) : cfg_.human_choice;
                if (c == BattleChoice::Pending) {
                    has_choice_ = false;
                    state_ = ConflictState::Vote;
                    return;
                }
                apply_choice(c, head);
                continue;
            }
            case ConflictState::Vote:
                if (!has_choice_) return;
                apply_choice(choice_, head);
                continue;
            case ConflictState::Dialog: return;
            case ConflictState::AutoSetup:
                raise_pause();
                auto_setup(head);
                if (ar_in_.combatants.empty()) {
                    drop_head(kind, true);
                    return;
                }
                timer_start_ = tick_;
                state_ = ConflictState::AutoRunning;
                continue;
            case ConflictState::AutoRunning: {
                const double elapsed = static_cast<double>(tick_ - timer_start_) / 30.0;
                if (!force_ && retreating_ == kNoPlayer && elapsed < static_cast<double>(rules_->auto_resolve.display_time)) return;
                ar_in_.retreating = retreating_;
                last_ar_ = auto_resolve(ar_in_, rules_->contrast, rules_->auto_resolve, *rng_);
                auto_finish(ConflictInfo(head));
                return;
            }
            case ConflictState::StartBattle:
                release_pause();
                if (begin_battle(head)) {
                    state_ = ConflictState::InBattle;
                    return;
                }
                force_ = true;  // no tactical host (or refused): auto-resolve instead [port]
                state_ = ConflictState::AutoSetup;
                continue;
            case ConflictState::InBattle: return;
        }
    }
}

// ---- auto-resolve ----

bool company_team_lost(const ConflictRules& rules, uint32_t company_type, std::span<const uint32_t> dead_member_types) {
    if (!rules.type(company_type).company) return false;
    // §13: the kill branch is reached through "hero defeated" 0x3a01f0, so only a hero member's death counts [port:
    // Is_Named_Hero; FoC's flagged members are all named heroes].
    for (const uint32_t t : dead_member_types)
        if (rules.type(t).respawn_whole_team && rules.type(t).hero) return true;
    return false;
}

// `space`: [port] the space-only rule that a TRANSPORT combatant fires no own shot (0x60d2a0) is not modelled (the port has
// no transport objects; tier 1: no combatant it would apply to exists), so the battle kind no longer changes the
// combatant.
ArCombatant make_ar_combatant(const GalacticRules& galactic, const ConflictRules& rules, uint32_t t, int32_t owner,
                              [[maybe_unused]] bool space, int32_t tech, const std::vector<uint32_t>* survivors) {
    const auto& ti = galactic.types;
    const ConflictTypeInfo& ct = rules.type(t);
    ArCombatant c;
    c.owner = owner;
    c.own_power = t < ti.size() ? ti[t].ai_combat_power : 0.0f;
    c.hero = ct.hero;
    c.super_killer = ct.super_killer;
    c.strength_bonus = ct.strength_bonus;  // Q9: the representative type's pairs (0x60c710)
    uint64_t first_cats = ct.categories;
    bool first = true;
    // a company that lost members fights with its survivors (one piece per surviving member type, in order).
    std::vector<std::pair<uint32_t, int32_t>> members = ct.members;
    if (survivors) {
        members.clear();
        for (const uint32_t m : *survivors) {
            if (!members.empty() && members.back().first == m) ++members.back().second;
            else members.emplace_back(m, 1);
        }
    }
    // #193 (0x60b0d0 / 0x60a140 [H]): a combatant counts its type's P once, in the vector and in the survival cost. A type
    // with Squadron_Units / Company_Units members has the members' summed P (the post-load pass 0x377500 [H]) and, as one
    // piece, their combined categories [M]; a company that lost members, its survivors'.
    ArPiece own;
    own.type = t;
    own.name = t < ti.size() ? std::string_view(ti[t].name) : std::string_view();
    if (members.empty()) {
        own.categories = ct.categories;
        own.power = c.own_power;
    }
    for (const auto& [mt, n] : members) {
        const ConflictTypeInfo& mi = rules.type(mt);
        own.categories |= mi.categories;
        own.power += static_cast<float>(n) * (mt < ti.size() ? ti[mt].ai_combat_power : 0.0f);
        c.hero = c.hero || mi.hero;
        c.super_killer = c.super_killer || mi.super_killer;
        if (first) first_cats = mi.categories;
        first = false;
    }
    c.pieces.push_back(own);
    c.super = rules.super_category != 0 && (first_cats & rules.super_category) != 0;
    // #193 (docs/re/AUTORESOLVE_FIRE_AND_HANGARS.md): P(x) and CategoryMask of a type as one firing piece. A type with
    // Squadron_Units / Company_Units members has its members' summed P (the post-load pass 0x377500 writes it into the
    // type [H], so it equals the type's own P on real data) and their categories [M]; any other type its own.
    const auto piece_of = [&](uint32_t x) {
        ArPiece p;
        p.type = x;
        p.name = x < ti.size() ? std::string_view(ti[x].name) : std::string_view();
        const ConflictTypeInfo& xi = rules.type(x);
        if (xi.members.empty()) {
            p.categories = xi.categories;
            p.power = x < ti.size() ? ti[x].ai_combat_power : 0.0f;
        } else {
            for (const auto& [mt, n] : xi.members) {
                p.categories |= rules.type(mt).categories;
                p.power += static_cast<float>(n) * (mt < ti.size() ? ti[mt].ai_combat_power : 0.0f);
            }
        }
        return p;
    };
    // Starting_Spawned_Units at the owner's tech level, falling back to lower levels; none above level 5 (0x60b0d0 [H]).
    int32_t slot = -1;
    if (tech >= 0 && static_cast<size_t>(tech) < ct.spawned.size())
        for (int32_t k = tech; k >= 0 && slot < 0; --k)
            if (!ct.spawned[static_cast<size_t>(k)].empty()) slot = k;
    if (slot >= 0)
        for (const auto& [st, n] : ct.spawned[static_cast<size_t>(slot)]) {
            ArPiece p = piece_of(st);
            p.power *= static_cast<float>(n);
            c.spawned.push_back(p);
        }
    // The one shot (0x60d2a0 [H], land and space): the first spawned entry at the P of one member, else the combatant's own
    // piece.
    c.shot = slot >= 0 ? piece_of(ct.spawned[static_cast<size_t>(slot)].front().first) : own;
    return c;
}

ArCombatant make_ar_planet(const GalacticRules& galactic, const ConflictRules& rules, int32_t owner,
                           const std::vector<uint32_t>& built) {
    const auto& ti = galactic.types;
    ArCombatant c;
    c.owner = owner;
    c.planet = true;
    for (const uint32_t t : built) {
        if (t >= ti.size()) continue;  // 0x4b8090 returns null for an unknown type: skipped
        ArPiece p;
        p.type = t;
        p.name = ti[t].name;
        p.categories = rules.type(t).categories;
        p.power = ti[t].ai_combat_power;
        c.pieces.push_back(p);
    }
    if (!c.pieces.empty()) c.shot = c.pieces.front();
    return c;
}

ArCombatant ConflictManager::combatant_of(ObjectHandle h, bool space) const {
    const auto& store = sim_->store();
    const int32_t owner = store.owner(h);
    const int32_t tech = owner >= 0 && static_cast<size_t>(owner) < sim_->players().size()
                             ? sim_->players()[static_cast<size_t>(owner)].tech_level
                             : -1;
    return make_ar_combatant(sim_->rules(), *rules_, static_cast<uint32_t>(store.type(h)), owner, space, tech,
                             sim_->company_survivors(h));
}

void ConflictManager::auto_setup(const ConflictInfo& head) {
    ar_in_ = AutoResolveInput{};
    ar_objects_.clear();
    ar_cargo_.clear();
    const bool space = head.kind == ConflictKind::Space;
    ar_in_.space = space;
    ar_in_.attacker = head.attacker;
    for (int32_t p : {head.defender, head.attacker}) {
        ArSideInfo s;
        s.player = p;
        s.ai = !human(p);
        const uint32_t f = p >= 0 && static_cast<size_t>(p) < sim_->players().size() ? sim_->players()[static_cast<size_t>(p)].faction : kNoIndex;
        s.playable = f < sim_->rules().factions.size() && sim_->rules().factions[f].is_playable;
        ar_in_.players.push_back(s);
    }
    const PlanetState& planet = sim_->planets()[head.planet];
    auto add = [this, space](ObjectHandle h) {
        ar_in_.combatants.push_back(combatant_of(h, space));
        ar_objects_.push_back(h);
    };
    if (space) {
        for (int32_t p : {head.defender, head.attacker})
            for (ObjectHandle h : orbit_units(head.planet, p)) add(h);
        if (sim_->store().alive(planet.starbase) && planet.starbase_level > 0 &&
            (planet.starbase_owner == head.defender || planet.starbase_owner == head.attacker)) {
            ArCombatant c = combatant_of(planet.starbase, true);
            uint32_t t = static_cast<uint32_t>(sim_->store().type(planet.starbase));
            for (int guard = 0; guard < 16 && t < sim_->rules().types.size(); ++guard) {
                c.starbase.push_back({t, sim_->rules().types[t].ai_combat_power});
                t = rules_->type(t).lower_starbase;
            }
            ar_in_.combatants.push_back(std::move(c));
            ar_objects_.push_back(planet.starbase);
        }
        for (int32_t p : {head.defender, head.attacker})
            for (ObjectHandle h : orbit_cargo(head.planet, p)) {
                AutoResolveInput::Cargo cg;
                cg.owner = p;
                cg.hero = rules_->type(static_cast<uint32_t>(sim_->store().type(h))).hero;
                ar_in_.cargo.push_back(cg);
                ar_cargo_.push_back(h);
            }
    } else {
        // #558 (Add_Object 0x608080 [H]): the planet's BaseCombatantClass, then its surface list; the ground structures are
        // not combatants (no TRANSPORT) and fall with the planet. The planet fights with its persisted built objects.
        // [port] the planet fights for the defender even when another player owns it (retail adds it on its owner's
        // side): the defender's structures then still fall with a lost battle and the landing is not blocked (tier 2,
        // parity_autoresolve; the shipped campaigns' land defender is the planet owner). The pick's hero test 0x38fa20 is
        // recursive over the planet's contents [M]; the port's planet holds no hero (tier 2, parity_autoresolve).
        std::vector<uint32_t> built;  // every record, whatever its owner: 0x60b0d0 reads the types only [H]
        for (const PersistedBuiltObject& b : planet.built_objects) built.push_back(b.type);
        ar_in_.combatants.push_back(make_ar_planet(sim_->rules(), *rules_, head.defender, built));
        ar_objects_.push_back(ObjectHandle{});  // the planet is not an object of the store
        for (ObjectHandle h : surface_units(head.planet, head.defender)) add(h);
        const std::vector<ObjectHandle> cargo = orbit_cargo(head.planet, head.attacker);
        for (ObjectHandle h : head.units)
            if (std::find(cargo.begin(), cargo.end(), h) != cargo.end()) add(h);
    }
}

void ConflictManager::battle_loss(ObjectHandle h, PlanetIndex planet, bool tactical_mode) {
    sim_->hero_defeated(h, planet);
    if (tactical_mode) sim_->destroy_object(h);
    else sim_->destroy_object_auto_resolve(h);
}

void ConflictManager::auto_finish(const ConflictInfo& head, const ReportLoss& report_loss) {
    const AutoResolveResult& r = last_ar_;
    const bool space = head.kind == ConflictKind::Space;
    const PlanetIndex planet = head.planet;
    ConflictLogEntry e = log_entry(head, 1);
    // Record the type before destruction or starbase replacement invalidates the handle.
    const auto record_loss = [&](int32_t owner, ObjectHandle h) {
        (owner == head.attacker ? e.attacker_losses : e.defender_losses)++;
        if (report_loss) report_loss(owner, static_cast<uint32_t>(sim_->store().type(h)));
    };
    e.winner = r.winner;
    e.loser = r.loser;
    e.retreating = r.retreating;
    e.rng_draws = r.draws;
    // OI galactic: survival roll listener (STRATEGIC_GAPS 1.1), before the objects are removed.
    if (on_survival_roll)
        for (size_t i = 0; i < ar_objects_.size() && i < r.survives.size(); ++i)
            if (sim_->store().exists(ar_objects_[i]))
                on_survival_roll(ar_in_.combatants[i].owner, static_cast<uint32_t>(sim_->store().type(ar_objects_[i])), r.survives[i] != 0);
    pay_auto_resolve_bounty(head, e);  // a2m r2, before the objects are removed
    // Destroyed combatants, starbase level.
    for (size_t i = 0; i < ar_objects_.size(); ++i) {
        const ObjectHandle h = ar_objects_[i];
        const bool is_starbase = !ar_in_.combatants[i].starbase.empty();
        if (ar_in_.combatants[i].planet) {
            // #558 (0x60a140 -> 0x3f7430 -> 0x4b7350 [H]): a killed land planet clears its owner's ground structures
            // (not the death handler: no bounty, no hero respawn), removed as the battle's other losses are (battle_loss).
            // [port] each counts as a defender loss in the log, as the retail result screen lists them
            // (tools/parity/autoresolve_refs.json; tier 1).
            if (!r.survives[i]) {
                std::vector<ObjectHandle> cut;
                for (ObjectHandle s : sim_->planets()[planet].structures)
                    if (sim_->store().alive(s) && sim_->store().owner(s) == ar_in_.combatants[i].owner) cut.push_back(s);
                for (ObjectHandle s : cut) {
                    record_loss(head.defender, s);
                    if (ar_in_.from_tactical) sim_->destroy_object(s);
                    else sim_->destroy_object_auto_resolve(s);
                }
            }
            continue;
        }
        if (!r.survives[i]) {
            record_loss(ar_in_.combatants[i].owner, h);
            if (is_starbase) {
                sim_->replace_starbase(planet, kNoIndex);
            } else {
                // mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §13): an auto-resolve kill runs Die 0x39bdb0 in galactic mode, whose
                // step 6 schedules the hero's respawn (0x48eb10, default time, the hero's planet). Q4: the tactical
                // Auto-resolve button kills in tactical mode, so its losses notify the story as a fought battle's do.
                battle_loss(h, planet, ar_in_.from_tactical);
            }
        } else if (is_starbase && sim_->store().alive(h) && r.starbase_type[i] != static_cast<uint32_t>(sim_->store().type(h))) {
            sim_->replace_starbase(planet, r.starbase_type[i]);
        }
    }
    // Loss records (BT §4.4 "Loss records for carried units", 0x60da50): a destroyed transport records one entry
    // per carried unit and none for its hull. The port has no transport objects (auto_resolve.hpp: each carried
    // ground unit is its own one-unit transport, ar_cargo_), and no space combatant carries cargo, so the
    // survival-roll kills above count 1 each and every cargo unit killed by the transport roll counts 1 here.
    for (size_t i = 0; i < ar_cargo_.size(); ++i)
        if (!r.cargo_survives[i]) {
            record_loss(ar_in_.cargo[i].owner, ar_cargo_[i]);
            battle_loss(ar_cargo_[i], planet, ar_in_.from_tactical);  // mcx4 t05
        }
    // AI_GALACTIC_TOKENS §9.4: a land auto-resolve keeps only the winner's persisted built objects (0x60b930; on an attacker
    // win 0x2b76a0 site B filters again by the attacker, the same result). [port] no winner: the records stay.
    if (!space && r.valid && r.winner != kNoPlayer) sim_->keep_built_objects(planet, r.winner);
    if (r.valid && r.winner != kNoPlayer && r.loser != kNoPlayer) {
        if (r.retreating != kNoPlayer) {
            if (!space && r.retreating == head.defender) retreat_ground(r.retreating, planet);
            else retreat_fleets(r.retreating, planet);
        }
        if (r.winner == head.attacker) {
            sim_->clear_queue(planet, space ? kSpaceQueue : kGroundQueue);
            if (!space) land_survivors(head.attacker, planet, head.units);
        }
        post_results(head, r.winner, r.loser, r.retreating, kVictoryAllDestroyed);
        rewrite_defenders(r.loser, r.winner);
    }
    log_.push_back(std::move(e));
    release_pause();
    pop_head(head.kind);
}

// a2m r2: the galactic auto-resolve bounty (legacy docs/re/A2M_R2_RE_B.md §2 [H]; amounts traced in legacy docs/re/A2M_R2_UW_BOUNTY_TRACE.md §1).
// Every object the auto-resolve kills runs the death handler 0x39bdb0 -> 0x392600 with the other battle side as the killer
// K (0x60b930: the first combatant of the other side's list). Galactic branch, per dying object of owner O and type T:
// - gates: O != K and O not allied with K (an ownerless object passes); B = T's bounty (bounty.hpp) > 0;
// - case A, K's faction has Benefits_From_Corruption: paid when the planet the object dies at (its parent chain ends at
//   the battle planet) is corrupted with Racketeering (D +0x2f4 == 3);
// - case B, else when O's faction has Benefits_From_Corruption: paid when K owns a NalHutta / NalHutta_Story planet;
// - paid as Add_Credits(K, round(B), notify 0), one call per object (Credit_Multiplier applies inside add_credits).
// No Bounty_On_Faction ability, percentage or stacking in galactic. Objects: each dying combatant pays its own type's
// bounty, except a squadron / company holder [port: the traced battles pay 0 for every holder, while the port's typed
// view gives holders a CategoryMask], then each member of a holder (the linked objects die with it), then a carried company's
// Company_Transport_Unit (orbit cargo, or a land attacker coming down from orbit). The galactic starbase (a planet level,
// not an object) and the planet's ground structures (cleared through 0x4bb4a0 -> 0x391310, not the death handler) pay
// nothing. Order: combatant order, then cargo order [port: draw-free, tier 3].
void ConflictManager::pay_auto_resolve_bounty(const ConflictInfo& head, ConflictLogEntry& e) {
    const GalacticRules& gr = sim_->rules();
    const auto& players = sim_->players();
    if (head.attacker == head.defender) return;
    if (!sim_->story_gates().bounty_collection) return;  // DISABLE_BOUNTY_COLLECTION (STY1, STORY_REWARDS_GALACTIC §3.5)
    const auto valid = [&](int32_t p) { return p >= 0 && static_cast<size_t>(p) < players.size(); };
    const auto benefits = [&](int32_t p) {
        if (!valid(p)) return false;
        const uint32_t f = players[static_cast<size_t>(p)].faction;
        return f < gr.factions.size() && gr.factions[f].benefits_from_corruption;
    };
    const bool racketeering = sim_->planets()[head.planet].corruption == kCorruptionRacketeering;
    const auto owns_nalhutta = [&](int32_t k) {
        for (const PlanetState& p : sim_->planets())
            if (p.is_planet && p.owner == k &&
                std::find(rules_->nalhutta_types.begin(), rules_->nalhutta_types.end(), p.type) != rules_->nalhutta_types.end())
                return true;
        return false;
    };
    const auto pay = [&](uint32_t t, int32_t owner, int32_t killer) {
        if (!valid(killer) || owner == killer || (owner != kNoPlayer && sim_->allied(owner, killer))) return;
        const int32_t n = rules_->type(t).bounty;  // already rounded (type_bounty)
        if (n <= 0) return;
        if (benefits(killer)) {
            if (!racketeering) return;
        } else if (!benefits(owner) || !owns_nalhutta(killer)) {
            return;
        }
        sim_->add_credits(killer, static_cast<float>(n), false);
        (killer == head.attacker ? e.attacker_bounty : e.defender_bounty) += n;  // #1150: the dialog's salvage
    };
    const auto object_dies = [&](ObjectHandle h, int32_t owner, bool carried) {
        if (!sim_->store().exists(h)) return;
        const int32_t killer = owner == head.attacker ? head.defender : head.attacker;
        const uint32_t t = static_cast<uint32_t>(sim_->store().type(h));
        const ConflictTypeInfo& ct = rules_->type(t);
        if (ct.members.empty()) pay(t, owner, killer);  // [port] a holder pays nothing itself (the traces: 0)
        for (const auto& [mt, n] : ct.members)
            for (int32_t k = 0; k < n; ++k) pay(mt, owner, killer);
        if (carried && t < gr.types.size() && gr.types[t].company_transport != kNoIndex)
            pay(gr.types[t].company_transport, owner, killer);
    };
    const AutoResolveResult& r = last_ar_;
    const bool space = head.kind == ConflictKind::Space;
    const std::vector<ObjectHandle>& structures = sim_->planets()[head.planet].structures;
    for (size_t i = 0; i < ar_objects_.size() && i < r.survives.size(); ++i) {
        if (r.survives[i]) continue;
        const ArCombatant& c = ar_in_.combatants[i];
        if (!c.starbase.empty() || c.planet) continue;  // the starbase level / the land planet (#558): no object dies
        // a structure combatant of a conflict save v5 resumed in flight (#558: none since) pays nothing either
        if (!space && std::find(structures.begin(), structures.end(), ar_objects_[i]) != structures.end()) continue;
        // Land: the attacker's units are the companies coming down from orbit (auto_setup).
        object_dies(ar_objects_[i], c.owner, !space && c.owner == head.attacker);
    }
    for (size_t i = 0; i < ar_cargo_.size() && i < r.cargo_survives.size(); ++i)
        if (!r.cargo_survives[i]) object_dies(ar_cargo_[i], ar_in_.cargo[i].owner, true);
}

// ---- tactical battle ----

void ConflictManager::split_space_forces(int32_t player, const std::vector<ObjectHandle>& units, BattleForces& out) const {
    out.player = player;
    out.start.clear();
    out.reserve.clear();
    const auto& store = sim_->store();
    const uint32_t f = player >= 0 && static_cast<size_t>(player) < sim_->players().size() ? sim_->players()[static_cast<size_t>(player)].faction : kNoIndex;
    float cap = rules_->faction(f).space_unit_cap;
    std::vector<uint8_t> start(units.size(), 0);
    // Containers (squadron / company holders) take one cap slot each, list order [M: slot = 1].
    std::vector<uint32_t> plain;
    for (uint32_t i = 0; i < units.size(); ++i) {
        const uint32_t t = static_cast<uint32_t>(store.type(units[i]));
        if (rules_->type(t).super_weapon) {  // rule 1 [port: outside the cap split, no cap used]
            start[i] = 1;
            continue;
        }
        if (!rules_->type(t).members.empty()) {
            if (cap >= 1.0f) {
                start[i] = 1;
                cap -= 1.0f;
            }
        } else {
            plain.push_back(i);
        }
    }
    struct Group {
        uint32_t type;
        int32_t pop;
        std::vector<uint32_t> idx;
        size_t left;  // untaken = idx[0, left)
    };
    std::vector<Group> groups;
    for (uint32_t i : plain) {
        const uint32_t t = static_cast<uint32_t>(store.type(units[i]));
        Group* g = nullptr;
        for (Group& x : groups)
            if (x.type == t) g = &x;
        if (!g) {
            const ConflictTypeInfo& ti = rules_->type(t);
            groups.push_back({t, ti.space_population_override >= 0 ? ti.space_population_override : ti.population, {}, 0});
            g = &groups.back();
        }
        g->idx.push_back(i);
        g->left = g->idx.size();
    }
    auto take = [&start](Group& g) {
        --g.left;
        start[g.idx[g.left]] = 1;
    };
    // Pass A.
    for (Group& g : groups) {
        if (g.pop < 1) {
            while (g.left > 0) take(g);
        } else if (static_cast<float>(g.pop) <= cap) {
            take(g);
            cap -= static_cast<float>(g.pop);
        }
    }
    // Pass B.
    size_t n = 0;
    for (const Group& g : groups) n += g.left;
    if (n > 0) {
        int32_t used = 0;
        for (Group& g : groups) {
            if (g.left == 0) continue;
            const float share = static_cast<float>(g.left) / static_cast<float>(n) * cap + 0.5f;
            int32_t k = static_cast<int32_t>(std::floor(share)) / g.pop;
            k = std::min(k, static_cast<int32_t>(g.left));
            for (int32_t j = 0; j < k; ++j) take(g);
            used += k * g.pop;
        }
        cap -= static_cast<float>(used);
    }
    // Pass C.
    for (Group& g : groups)
        while (g.left > 0 && static_cast<float>(g.pop) <= cap) {
            take(g);
            cap -= static_cast<float>(g.pop);
        }
    for (uint32_t i = 0; i < units.size(); ++i) (start[i] ? out.start : out.reserve).push_back(units[i]);
}

// 0x2bd500 rules 2 / 3 (BT §2.3). [port] a forced type / flagship with no matching unit falls through to the next
// rule. Rule 1 holds in every branch: a TACTICAL_SUPER_WEAPON unit always goes to the start force.
void ConflictManager::split_space_forces(int32_t player, const std::vector<ObjectHandle>& units, BattleForces& out, uint32_t forced_type,
                                         bool flagship, const std::vector<ObjectHandle>& leads) const {
    size_t pick = units.size();
    if (forced_type != kNoIndex)
        for (size_t i = 0; i < units.size() && pick == units.size(); ++i)
            if (static_cast<uint32_t>(sim_->store().type(units[i])) == forced_type) pick = i;
    if (pick == units.size() && flagship)
        for (size_t i = 0; i < units.size() && pick == units.size(); ++i)
            if (std::find(leads.begin(), leads.end(), units[i]) != leads.end()) pick = i;
    if (pick == units.size()) {
        split_space_forces(player, units, out);
        return;
    }
    out.player = player;
    out.start.clear();
    out.reserve.clear();
    for (size_t i = 0; i < units.size(); ++i)
        (i == pick || rules_->type(static_cast<uint32_t>(sim_->store().type(units[i]))).super_weapon ? out.start : out.reserve)
            .push_back(units[i]);
}

// OI galactic: Raid_Force_* test 0x432e20 (TACTICAL_GAPS 4.2), the battle host's reading: required faction, every
// member free or limited (free mask tested first [M]), 1 <= limited <= max, heroes <= max.
bool ConflictManager::raid_force(int32_t player, const std::vector<ObjectHandle>& units) const {
    if (rules_->raid_limited_mask == 0 && rules_->raid_free_mask == 0) return false;  // TR: never a raid
    if (!rules_->raid_required_faction.empty()) {
        if (player < 0 || static_cast<size_t>(player) >= sim_->players().size()) return false;
        const uint32_t f = sim_->players()[static_cast<size_t>(player)].faction;
        if (f >= sim_->rules().factions.size() || !ascii_iequals(sim_->rules().factions[f].name, rules_->raid_required_faction)) return false;
    }
    int32_t limited = 0, heroes = 0;
    for (ObjectHandle h : units) {
        const ConflictTypeInfo& ti = rules_->type(static_cast<uint32_t>(sim_->store().type(h)));
        if (ti.hero) ++heroes;
        if ((ti.categories & rules_->raid_free_mask) != 0) continue;
        if ((ti.categories & rules_->raid_limited_mask) != 0) ++limited;
        else return false;
    }
    return limited >= 1 && limited <= rules_->raid_max_limited && heroes <= rules_->raid_max_heroes;
}

void ConflictManager::split_land_forces(const ConflictInfo& head, BattleForces& d, BattleForces& a) const {
    split_land_impl(head, d, a, kNoIndex, false);
}

void ConflictManager::split_land_forces(const ConflictInfo& head, BattleForces& d, BattleForces& a, uint32_t forced_type) const {
    split_land_impl(head, d, a, forced_type, true);
}

// linked (a sandbox LINK_TACTICAL record): [port] record units the attacker already landed (a link fired by
// STORY_LAND_ON / DEPLOY: the original's last-invade vector holds the just-landed units) count like record units in orbit.
void ConflictManager::split_land_impl(const ConflictInfo& head, BattleForces& d, BattleForces& a, uint32_t forced_type, bool linked) const {
    d.player = head.defender;
    d.start = surface_units(head.planet, head.defender);  // every surface object starts, no cap
    d.reserve.clear();
    a.player = head.attacker;
    a.start.clear();
    a.reserve.clear();
    const std::vector<ObjectHandle> cargo = orbit_cargo(head.planet, head.attacker);
    std::vector<ObjectHandle> rec;  // the record's units that are still in orbit, record order
    const std::vector<ObjectHandle> landed = linked ? surface_units(head.planet, head.attacker) : std::vector<ObjectHandle>{};
    for (ObjectHandle h : head.units)
        if (std::find(cargo.begin(), cargo.end(), h) != cargo.end() || std::find(landed.begin(), landed.end(), h) != landed.end())
            rec.push_back(h);
    if (rec.empty()) return;
    if (raid_force(head.attacker, rec)) {
        a.start = rec;
        return;
    }
    const auto& gt = sim_->rules().types;
    const auto hero = [&](ObjectHandle h) { return rules_->type(static_cast<uint32_t>(sim_->store().type(h))).hero; };
    const auto name = [&](ObjectHandle h) {
        const uint32_t t = static_cast<uint32_t>(sim_->store().type(h));
        return t < gt.size() ? std::string_view(gt[t].name) : std::string_view();
    };
    ObjectHandle lead;
    // rule (a) (0x29c0c0): the first record unit that is a fleet lead (UI record +0x32, #515) or of the forced type.
    for (ObjectHandle h : rec)
        if (sim_->pathfinder(h) || (forced_type != kNoIndex && static_cast<uint32_t>(sim_->store().type(h)) == forced_type)) {
            lead = h;
            break;
        }
    for (const std::string& want : rules_->preferred_pathfinder_types) {
        if (lead) break;
        for (int pass = 0; pass < 2 && !lead; ++pass)
            for (ObjectHandle h : rec)
                if (hero(h) == (pass == 1) && ascii_iequals(name(h), want)) {
                    lead = h;
                    break;
                }
        if (lead) break;
    }
    for (int pass = 0; pass < 2 && !lead; ++pass)
        for (ObjectHandle h : rec)
            if (hero(h) == (pass == 1)) {
                lead = h;
                break;
            }
    a.start.push_back(lead);
    for (ObjectHandle h : rec)  // the other record units first (record order), then the other transports in orbit
        if (h != lead) a.reserve.push_back(h);
    for (ObjectHandle h : cargo)
        if (std::find(rec.begin(), rec.end(), h) == rec.end()) a.reserve.push_back(h);
}

std::string ConflictManager::choose_map(const ConflictInfo& head, int32_t base_level, bool* ok) {
    *ok = true;
    const bool space = head.kind == ConflictKind::Space;
    const PlanetState& p = sim_->planets()[head.planet];
    std::string name;
    const ConflictTypeInfo& pt = rules_->type(p.type);
    const std::string& field = space ? pt.space_map : pt.land_map;
    if (!field.empty()) {
        name = field;
    } else {
        // BT §2.1 step 1.2 (CU8F_T03_T05_RE §1.3 / §1.4): the picker runs every time the planet type names no
        // map; the stored pick (planet data +0x1e0) is only its preferred name (the scan stops after it), and the answer is
        // stored back every time, an empty one included (a miss clears the earlier pick).
        if (pt.terrain < 0) {
            *ok = false;  // unknown Terrain: the start fails
            return {};
        }
        const uint32_t f = head.defender >= 0 && static_cast<size_t>(head.defender) < sim_->players().size()
                               ? sim_->players()[static_cast<size_t>(head.defender)].faction
                               : kNoIndex;
        const int32_t faction = head.defender == -1 ? -1 : rules_->faction(f).map_faction;  // -1 only for defender id -1
        const std::string preferred = head.planet < planet_map_.size() ? planet_map_[head.planet] : std::string();
        if (pick_map) name = pick_map(space, pt.terrain, faction, base_level, preferred);
        if (head.planet < planet_map_.size()) planet_map_[head.planet] = name;
    }
    if (!head.map.empty()) name = head.map;
    if (name.empty()) name = space ? "_Space_Temperate1.ted" : "_Desert_L5_01.ted";
    return name;
}

bool ConflictManager::start_linked(LinkedBattle b) {
    if (state_ != ConflictState::Idle) return false;
    const bool space = b.kind == ConflictKind::Space;
    const bool queued = space ? initiate_space_conflict(b.planet, b.attacker, b.defender, std::move(b.map), true)
                              : land_invade(b.planet, std::move(b.units), b.attacker, b.defender, std::move(b.map), true);
    if (!queued) return false;
    active_ = b.kind;
    if (begin_battle(queue(b.kind).front(), b.sandbox ? Linked::Sandbox : Linked::Plain, b.forced_type, b.flagship_split)) {
        state_ = ConflictState::InBattle;
        return true;
    }
    drop_head(b.kind, true);
    return false;
}

bool ConflictManager::begin_battle(const ConflictInfo& head, Linked linked, uint32_t forced_type, bool flagship) {
    BattleRequest req;
    req.info = head;
    req.linked = linked != Linked::No;
    req.sandbox = linked == Linked::Sandbox;  // q6: the GOM+0x618 == 9 battle (§9.4 gate)
    const bool space = head.kind == ConflictKind::Space;
    const PlanetState& p = sim_->planets()[head.planet];
    const auto& store = sim_->store();
    if (space) {
        req.base_level = p.starbase_level;
        if (store.alive(p.starbase) && (p.starbase_owner == head.defender || p.starbase_owner == head.attacker))
            req.starbase = p.starbase;
    } else {
        req.base_level = sim_->ground_base_level(head.planet);
        for (ObjectHandle s : p.structures)
            if (store.alive(s) && store.owner(s) == head.defender) req.structures.push_back(s);
    }
    bool ok = true;
    req.map = choose_map(head, req.base_level, &ok);
    if (!ok) return false;
    if (linked == Linked::Plain) {
        // storyb t15 (BT §2.9.3 step 5-6 / §2.9.5 [H]): a non-sandbox linked battle clears the planet snapshot (+0x518, the
        // base fields) with both force maps, so no galactic structure or starbase enters and the base level is 0: every
        // map object comes from the .ted (objects above base level 0 are dropped) and the mission's plots.
        req.structures.clear();
        req.starbase = ObjectHandle{};
        req.base_level = 0;
    }
    if (linked == Linked::Plain) {  // BT §2.9.5: both force maps cleared, no galactic unit enters the battle
        for (int32_t pl : {head.defender, head.attacker}) {
            BattleForces f;
            f.player = pl;
            req.forces.push_back(std::move(f));
        }
    } else if (space) {
        for (int32_t pl : {head.defender, head.attacker}) {
            BattleForces f;
            if (linked == Linked::Sandbox && !human(pl)) {
                f.player = pl;  // §2.9.5 sandbox: AI sides get nothing
            } else if (linked == Linked::Sandbox) {  // 0x2bce30 with Param6 / Param14
                const std::vector<ObjectHandle> units = orbit_units(head.planet, pl);
                std::vector<ObjectHandle> leads;  // rule 3: the fleet-lead units (UI record +0x32, #515; legacy docs/re/UI.md §7.4)
                for (ObjectHandle m : units)
                    if (sim_->pathfinder(m)) leads.push_back(m);
                split_space_forces(pl, units, f, forced_type, flagship, leads);
            } else if (pl == head.attacker && human(pl)) {
                // [port: Gabriel 2026-11-30] a human attacker's fleet lead (#515) jumps in alone and the rest of its forces wait
                // in the reserve for the player to bring in, as rule 3 (flagship split) does for a sandbox battle; with no
                // lead set, the cap split. The defender's orbit forces are already there and an AI side places no
                // reinforcements, so they keep the cap split.
                const std::vector<ObjectHandle> units = orbit_units(head.planet, pl);
                std::vector<ObjectHandle> leads;
                for (ObjectHandle m : units)
                    if (sim_->pathfinder(m)) leads.push_back(m);
                split_space_forces(pl, units, f, kNoIndex, true, leads);
            } else {
                split_space_forces(pl, orbit_units(head.planet, pl), f);
            }
            if (cfg_.attach_to_flagship) add_flagship_contents(head.planet, f);  // #754
            req.forces.push_back(std::move(f));
        }
    } else {  // OI galactic: TACTICAL_GAPS 4.2 land split (sandbox, BT §2.9.5: humanOnly = 1)
        BattleForces d, a;
        if (linked == Linked::Sandbox) split_land_forces(head, d, a, forced_type);  // Param6 lead rule (a)
        else split_land_forces(head, d, a);
        for (BattleForces* f : {&d, &a})
            if (linked == Linked::Sandbox && !human(f->player)) {
                f->start.clear();
                f->reserve.clear();
            }
        req.forces.push_back(std::move(d));
        req.forces.push_back(std::move(a));
    }
    req.land_base_destruction_forces_retreat = rules_->land_base_destruction_forces_retreat;
    req.space_station_destruction_forces_retreat = rules_->space_station_destruction_forces_retreat;
    request_ = std::move(req);
    return start_battle && start_battle(request_);
}

bool ConflictManager::story_locked(const ConflictInfo& c) const {
    return story_lock ? story_lock(c) : sim_->campaign_autoresolve_disabled();
}

bool ConflictManager::autoresolve_locked(const ConflictInfo& c) const {
    if (rules_->always_bypass_autoresolve || story_locked(c)) return true;
    if (sim_->autoresolve_excluded(c.planet, c.kind == ConflictKind::Land)) return true;
    return sim_->story_campaign() && c.kind == ConflictKind::Space && story_autoresolve_unit(c);
}

bool ConflictManager::story_autoresolve_unit(const ConflictInfo& c) const {
    if (c.planet >= sim_->planets().size()) return false;
    const auto& store = sim_->store();
    const auto flagged = [this](uint32_t t) {
        if (rules_->type(t).prevents_story_autoresolve) return true;
        for (const auto& [mt, n] : rules_->type(t).members)
            if (rules_->type(mt).prevents_story_autoresolve) return true;
        return false;
    };
    for (uint32_t fi : sim_->planets()[c.planet].orbit) {
        const FleetState& f = sim_->fleets()[fi];
        if (!f.alive || f.moving || (f.owner != c.attacker && f.owner != c.defender)) continue;
        if (f.story_autoresolve_lock) return true;  // a fleet that once held such a unit (+0x95)
        for (ObjectHandle m : f.contents)
            if (store.alive(m) && flagged(static_cast<uint32_t>(store.type(m)))) return true;
    }
    return false;
}

void ConflictManager::finish_battle(const BattleResult& result, LinkedResolution resolution) {
    if (state_ != ConflictState::InBattle || queue(active_).empty()) return;
    const ConflictInfo head = queue(active_).front();
    const bool space = head.kind == ConflictKind::Space;
    const PlanetIndex planet = head.planet;
    const int32_t A = head.attacker, D = head.defender;
    const int32_t W = result.winner;
    // mcx4 t07 (Q7.4, 0x448cb0 from the won-battle story events 0x32f4d0 / 0x32f570): the local player won this fought
    // battle, so its Autoresolve_Exclusion_Locations pair is done.
    if (W != kNoPlayer && W == sim_->local_player()) sim_->autoresolve_exclusion_won(planet, !space);
    const int32_t L = W == D ? A : D;
    const auto& store = sim_->store();
    ConflictLogEntry e = log_entry(head, 2);
    e.winner = W;
    e.loser = L;
    e.map = request_.map;
    auto player_of = [this](int32_t p) -> const FactionRules* {
        if (p < 0 || static_cast<size_t>(p) >= sim_->players().size()) return nullptr;
        const uint32_t f = sim_->players()[static_cast<size_t>(p)].faction;
        return f < sim_->rules().factions.size() ? &sim_->rules().factions[f] : nullptr;
    };
    // Objects killed in the battle. mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §13): each hero lost in the battle goes through
    // "hero defeated" (respawn at the conflict planet, default time) before it is removed.
    for (ObjectHandle h : result.destroyed) {
        if (!store.alive(h)) continue;
        (store.owner(h) == A ? e.attacker_losses : e.defender_losses)++;
        if (h == sim_->planets()[planet].starbase) {
            sim_->replace_starbase(planet, kNoIndex);
        } else {
            battle_loss(h, planet, true);
        }
    }
    // mcx4 t22 (MCX4_RE_ANSWERS_TACTICAL §13): a surviving company loses its dead members (GalacticSim::lose_company_members).
    for (const auto& [h, members] : result.survivors) sim_->lose_company_members(h, members, planet);
    if (result.starbase_destroyed && store.alive(sim_->planets()[planet].starbase)) {
        (sim_->planets()[planet].starbase_owner == A ? e.attacker_losses : e.defender_losses)++;
        sim_->replace_starbase(planet, kNoIndex);
    }
    // §3.1 step 2: a non-playable loser is wiped from the galaxy.
    const FactionRules* lf = player_of(L);
    if (lf && !lf->is_playable) wipe_player(L);
    // Step 3: retreat player.
    int32_t R = result.retreated;
    if (result.victory == kVictoryEnemyBaseDestroyed) {
        R = D;
    } else if (result.victory == kVictoryStory) {
        R = L;
    } else if (result.victory == kVictoryStarbaseDestroyed) {
        const FactionRules* df = player_of(D);
        if (df && !df->is_playable && !df->is_neutral) {
            wipe_player(D);
            R = kNoPlayer;
        } else {
            R = D;
        }
    }
    // OI galactic (TACTICAL_GAPS 4.8 step 4): a super weapon the winner cannot kill makes the winner retreat.
    if (sim_->super_weapon_forces_retreat(planet, W)) R = W;
    e.retreating = R;
    // story t07 (BT §2.9.6): a linked battle with a resolution won by a human skips the retreat of R (space: only the
    // defender side's fleet retreat) and applies the resolution after the landing.
    const bool resolve = resolution != LinkedResolution::None && human(W);
    // §3.2 planet write-back.
    const PlanetState& p = sim_->planets()[planet];
    if (!space && W == A) {
        if (p.starbase_level > 0 && p.starbase_owner != W && store.alive(p.starbase)) sim_->replace_starbase(planet, kNoIndex);
        sim_->reevaluate_queue(planet, kGroundQueue, sim_->ground_base_level(planet));
        sim_->reevaluate_queue(planet, kSpaceQueue, sim_->planets()[planet].starbase_level);
    }
    if (!space) sim_->keep_built_objects(planet, W);  // always (land): only the winner's persisted built objects stay (§9.4)
    if (W == A) sim_->clear_queue(planet, space ? kSpaceQueue : kGroundQueue);
    // §3.3 fleets / ground.
    if (!space) {
        if (R != kNoPlayer && !resolve) {
            if (R == D) retreat_ground(R, planet);
            else retreat_fleets(R, planet);
        }
        if (W == A) land_survivors(A, planet, head.units);
    } else {
        for (int32_t side : {D, A}) {
            if ((R == kNoPlayer && side != W) || (R != kNoPlayer && side == R)) {
                if (resolve && side == D) continue;
                retreat_fleets(side, planet);
                const PlanetState& pp = sim_->planets()[planet];
                if (pp.starbase_owner == side && store.alive(pp.starbase)) sim_->replace_starbase(planet, kNoIndex);
            }
        }
    }
    if (resolve) apply_resolution(head, resolution);
    post_results(head, W, L, R, result.victory);
    rewrite_defenders(L, W);
    log_.push_back(std::move(e));
    pop_head(head.kind);
}

// the post-battle resolution of a linked battle (0x2a7580 -> land 0x2aa510 / space 0x2aa8e0, BT §2.9.6).
// [M] for the base steps: "cut to level 0" = the owner's ground structures destroyed (the port's ground base level is
// the structure count) / the starbase removed; 0x27f370's per-type player call is not modelled [port].
void ConflictManager::apply_resolution(const ConflictInfo& head, LinkedResolution resolution) {
    const bool space = head.kind == ConflictKind::Space;
    const PlanetIndex planet = head.planet;
    const auto& store = sim_->store();
    const bool want_human = resolution == LinkedResolution::RetreatPlayer;
    if (resolution == LinkedResolution::DestroyAi) {
        if (space) {
            std::vector<ObjectHandle> fleets;  // AI fleets in orbit (orbit order), members released with the fleet
            for (uint32_t fi : sim_->planets()[planet].orbit) {
                const FleetState& f = sim_->fleets()[fi];
                if (f.alive && !f.moving && f.owner != kNoPlayer && !human(f.owner)) fleets.push_back(f.object);
            }
            for (ObjectHandle f : fleets) {
                // mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §13: 0x2aa8e0 -> fleet / transport destroy -> 0x3a01f0 per hero)
                const uint32_t fi = sim_->fleet_of(f);
                if (fi != kNoFleet)
                    for (ObjectHandle m : std::vector<ObjectHandle>(sim_->fleets()[fi].contents)) sim_->hero_defeated(m, planet);
                sim_->destroy_object(f);
            }
        } else {
            std::vector<ObjectHandle> kill;  // every AI-owned surface unit (surface order)
            for (ObjectHandle u : sim_->planets()[planet].surface)
                if (store.alive(u) && store.owner(u) != kNoPlayer && !human(store.owner(u))) kill.push_back(u);
            for (ObjectHandle u : kill) battle_loss(u, planet, true);  // mcx4 t05 (§13: 0x2aa510 -> 0x3a01f0 per hero)
        }
    } else {
        for (int32_t side : {head.attacker, head.defender}) {
            if (side == kNoPlayer || human(side) != want_human) continue;
            if (space) retreat_fleets(side, planet);
            else retreat_ground(side, planet);
        }
    }
    // The base step: RetreatPlayer cuts a human-owned base, RetreatAi / DestroyAi an AI-owned one.
    const PlanetState& p = sim_->planets()[planet];
    if (space) {
        if (p.starbase_level > 0 && store.alive(p.starbase) && p.starbase_owner != kNoPlayer && human(p.starbase_owner) == want_human)
            sim_->replace_starbase(planet, kNoIndex);
    } else {
        std::vector<ObjectHandle> cut;
        for (ObjectHandle st : p.structures)
            if (store.alive(st) && store.owner(st) != kNoPlayer && human(store.owner(st)) == want_human) cut.push_back(st);
        for (ObjectHandle st : cut) sim_->destroy_object(st);
    }
}

// OI galactic: corruption-mission battle end (TACTICAL_GAPS 4.8, 0x28bf10).
void ConflictManager::finish_corruption_mission(const BattleResult& result) {
    if (state_ != ConflictState::InBattle || queue(active_).empty()) return;
    const ConflictInfo head = queue(active_).front();
    const auto& store = sim_->store();
    ConflictLogEntry e = log_entry(head, 2);
    e.winner = result.winner;
    e.loser = result.winner == head.defender ? head.attacker : head.defender;
    e.map = request_.map;
    for (ObjectHandle h : result.destroyed) {  // [M] the battle's deaths still reach the galaxy
        if (!store.alive(h)) continue;
        (store.owner(h) == head.attacker ? e.attacker_losses : e.defender_losses)++;
        if (h == sim_->planets()[head.planet].starbase) {
            sim_->replace_starbase(head.planet, kNoIndex);
        } else {
            battle_loss(h, head.planet, true);  // mcx4 t05
        }
    }
    for (const auto& [h, members] : result.survivors) sim_->lose_company_members(h, members, head.planet);  // mcx4 t22
    log_.push_back(std::move(e));
    pop_head(head.kind);
}

// --- P4 sim (owner: galactic agent): Set_Retreating and the tactical auto-resolve (conflicts.hpp) ---
bool ConflictManager::set_retreating(int32_t player) {
    if (queue(active_).empty() || player == kNoPlayer) return false;
    const ConflictInfo& head = queue(active_).front();
    // [port] a player outside the two sides is refused (vf9's early withdrawal only acts for a side, BT §4.6 [M]).
    if (player != head.attacker && player != head.defender) return false;
    // 0x80670003 before Begin, 0x8067000A when a retreat is already set (P4_SIM_SYSTEMS §9.2) [H].
    if (state_ != ConflictState::AutoRunning || retreating_ != kNoPlayer) return false;
    retreating_ = player;
    return true;
}

int32_t ConflictManager::resolve_battle(const BattleResult& so_far, const ReportLoss& report_loss) {
    if (state_ != ConflictState::InBattle || queue(active_).empty()) return kNoPlayer;
    const ConflictInfo head = queue(active_).front();
    const auto& store = sim_->store();
    for (ObjectHandle h : so_far.destroyed) {  // the battle's deaths so far
        if (!store.alive(h)) continue;
        if (h == sim_->planets()[head.planet].starbase) {
            sim_->replace_starbase(head.planet, kNoIndex);
        } else {
            battle_loss(h, head.planet, true);  // mcx4 t05
        }
    }
    if (so_far.starbase_destroyed && store.alive(sim_->planets()[head.planet].starbase)) sim_->replace_starbase(head.planet, kNoIndex);
    for (const auto& [h, members] : so_far.survivors) sim_->lose_company_members(h, members, head.planet);  // mcx4 t22
    auto_setup(head);
    ar_in_.from_tactical = true;  // +0x3e
    force_ = true;
    ar_in_.retreating = retreating_;
    last_ar_ = auto_resolve(ar_in_, rules_->contrast, rules_->auto_resolve, *rng_);
    const int32_t winner = last_ar_.valid ? last_ar_.winner : head.defender;  // [port] no two sides: the defender holds
    auto_finish(head, report_loss);
    return winner;
}
// --- end P4 sim ---

// ---- write-back helpers ----

// OI galactic: TACTICAL_GAPS 4.5 finders. filter 0 = 0x2a9dd0 orbit controller, 1 = 0x2aa400 ground-base / starbase owner,
// 2 = 0x2a9ee0 neutral owner [M], 3 = 0x2a8dd0 any planet.
PlanetIndex ConflictManager::nearest_planet(PlanetIndex from, PlanetIndex exclude, int32_t filter, int32_t player) const {
    const auto& planets = sim_->planets();
    const auto& store = sim_->store();
    if (from >= planets.size()) return kInvalidPlanet;
    const Vec3 o = planets[from].position;
    const auto controller = [&](const PlanetState& p) {  // 0x3f9270
        if (p.starbase_level > 0) return p.starbase_owner;
        for (uint32_t f : p.orbit) {
            const FleetState& fl = sim_->fleets()[f];
            if (!fl.alive || fl.moving) continue;
            for (ObjectHandle m : fl.contents)
                if (store.alive(m) && unit_power(m) > 0.0f) return fl.owner;
        }
        return kNoPlayer;  // fleets in transit are not in an orbit list in the port
    };
    const auto ground_owner = [&](const PlanetState& p) {
        for (ObjectHandle s : p.structures)
            if (store.alive(s)) return store.owner(s);
        return kNoPlayer;
    };
    PlanetIndex best = kInvalidPlanet;
    double best_d = 0.0;
    for (size_t k = planets.size(); k-- > 0;) {  // the all-objects list, newest first = reverse creation (row) order
        const PlanetIndex i = static_cast<PlanetIndex>(k);
        const PlanetState& p = planets[i];
        if (!p.is_planet || i == exclude || p.owner == kNoPlayer) continue;
        bool pass = true;
        switch (filter) {
        case 0: pass = controller(p) == player; break;
        case 1: pass = ground_owner(p) == player || p.starbase_owner == player; break;
        case 2: {
            const uint32_t f = sim_->players()[static_cast<size_t>(p.owner)].faction;
            pass = f < sim_->rules().factions.size() && sim_->rules().factions[f].is_neutral;
            break;
        }
        default: break;
        }
        if (!pass) continue;
        const double dx = static_cast<double>(p.position.x) - static_cast<double>(o.x);
        const double dy = static_cast<double>(p.position.y) - static_cast<double>(o.y);
        const double dz = static_cast<double>(p.position.z) - static_cast<double>(o.z);
        const double d = dx * dx + dy * dy + dz * dz;
        if (best == kInvalidPlanet || d < best_d) {
            best = i;
            best_d = d;
        }
    }
    return best;
}

PlanetIndex ConflictManager::retreat_destination(int32_t player, PlanetIndex from) const {
    for (int32_t f = 0; f < 4; ++f) {  // 0x2ba6c0: dd0 -> 400 -> ee0 -> 8dd0, excluding the battle planet
        const PlanetIndex p = nearest_planet(from, from, f, player);
        if (p != kInvalidPlanet) return p;
    }
    return kInvalidPlanet;
}

PlanetIndex ConflictManager::retreat_destination_ground(int32_t player, PlanetIndex from, bool flag) const {
    const int32_t order[4] = {flag ? 1 : 0, flag ? 0 : 1, 2, 3};
    for (int32_t k = 0; k < 4; ++k) {
        const PlanetIndex p = nearest_planet(from, k < 2 ? kInvalidPlanet : from, order[k], player);
        if (p != kInvalidPlanet) return p;
    }
    return kInvalidPlanet;
}

void ConflictManager::retreat_fleets(int32_t player, PlanetIndex planet) {
    // 0x2ba6c0, BATTLE_TRANSITIONS §3.3a [H]: destination = first finder hit (no hit -> P itself: nobody moves). Every
    // fleet of the player in P's orbit (walked last to first, not only the first fleet) gets the two-planet path
    // [P, dest]: one direct hop that ignores trade routes (GalacticSim::move_fleet_direct). A fleet in transit, with
    // base speed 0, or whose destination is its planet is refused and stays in orbit (never destroyed).
    const PlanetIndex dest = retreat_destination(player, planet);
    if (dest == kInvalidPlanet || dest == planet) return;
    const std::vector<uint32_t> fleets = sim_->fleets_at(planet, player);  // snapshot: split-off fleets are not walked
    for (size_t k = fleets.size(); k-- > 0;) {
        const uint32_t f = fleets[k];
        if (f >= sim_->fleets().size() || !sim_->fleets()[f].alive || sim_->fleets()[f].moving) continue;
        if (sim_->move_fleet_direct(player, f, dest) == RejectReason::None) sim_->notify_retreat(sim_->fleets()[f].object);  // signal 0x1b
    }
}

void ConflictManager::retreat_ground(int32_t player, PlanetIndex planet) {
    const std::vector<ObjectHandle> units = surface_units(planet, player);
    if (units.empty()) return;
    sim_->launch_units(player, planet, units);  // up into orbit (transports)
    const PlanetIndex dest = retreat_destination_ground(player, planet);
    if (dest == kInvalidPlanet || dest == planet) return;  // the player controls the orbit: the units stay up there
    const uint32_t f = sim_->fleet_containing(units.front());
    if (f != kNoFleet && !sim_->fleets()[f].moving && sim_->move_fleet(player, f, dest) == RejectReason::None)
        for (const ObjectHandle u : units) sim_->notify_retreat(u);  // 0x2ba850: signal 0x1b on each unit
}

void ConflictManager::wipe_player(int32_t player) {
    const auto& store = sim_->store();
    for (uint32_t f = 0; f < sim_->fleets().size(); ++f)
        if (sim_->fleets()[f].alive && sim_->fleets()[f].owner == player) sim_->destroy_object(sim_->fleets()[f].object);
    for (PlanetIndex pi = 0; pi < sim_->planets().size(); ++pi) {
        const PlanetState& p = sim_->planets()[pi];
        if (!p.is_planet) continue;
        if (store.alive(p.starbase) && p.starbase_owner == player) sim_->replace_starbase(pi, kNoIndex);
        std::vector<ObjectHandle> kill;
        for (ObjectHandle s : p.structures)
            if (store.alive(s) && store.owner(s) == player) kill.push_back(s);
        for (ObjectHandle s : p.surface)
            if (store.alive(s) && store.owner(s) == player) kill.push_back(s);
        for (ObjectHandle s : kill) sim_->destroy_object(s);
    }
}

void ConflictManager::land_survivors(int32_t attacker, PlanetIndex planet, const std::vector<ObjectHandle>& units) {
    const auto& store = sim_->store();
    const PlanetState& p = sim_->planets()[planet];
    for (ObjectHandle s : p.structures)
        if (store.alive(s) && sim_->is_hostile(store.owner(s), attacker)) return;
    for (ObjectHandle s : p.surface)
        if (store.alive(s) && sim_->is_hostile(store.owner(s), attacker)) return;
    std::vector<ObjectHandle> alive;
    for (ObjectHandle u : units)
        if (store.alive(u)) alive.push_back(u);
    if (!alive.empty()) sim_->invade(attacker, planet, alive);
}

void ConflictManager::post_results(const ConflictInfo& head, int32_t winner, int32_t loser, int32_t retreat, uint8_t victory) {
    const int32_t kind = head.kind == ConflictKind::Space ? 2 : 1;
    GalacticEvent w;
    w.kind = GalacticEventKind::BattleWon;
    w.planet = head.planet;
    w.player = winner;
    w.other_player = loser;
    w.value = kind;
    w.type = victory;
    sim_->post_event(w);
    GalacticEvent l;
    l.kind = GalacticEventKind::BattleLost;
    l.planet = head.planet;
    l.player = loser;
    l.other_player = winner;
    l.value = kind;
    sim_->post_event(l);
    if (retreat != kNoPlayer) {
        GalacticEvent r;
        r.kind = GalacticEventKind::BattleRetreat;
        r.planet = head.planet;
        r.player = retreat;
        r.value = kind;
        sim_->post_event(r);
    }
    // OI galactic (STRATEGIC_GAPS 1.4): the battle result reaches the mode tick's super-weapon test (victory 3 / 6).
    if (winner != kNoPlayer) sim_->resolve_battle_super_weapon(head.planet, winner);
}

void ConflictManager::rewrite_defenders(int32_t loser, int32_t winner) {
    for (std::vector<ConflictInfo>* q : {&space_q_, &land_q_})
        for (size_t i = 1; i < q->size(); ++i)  // [0] is the conflict being finished
            if ((*q)[i].defender == loser) (*q)[i].defender = winner;
    // The other queue's head is not the active one.
    std::vector<ConflictInfo>& other = active_ == ConflictKind::Space ? land_q_ : space_q_;
    if (!other.empty() && other.front().defender == loser) other.front().defender = winner;
}

// ---- CRC ----

void ConflictManager::hash(StateHasher& h) const {
    records::Hasher rec(h, sim_->store());  // the save's field lists (galactic_records.hpp)
    for (const std::vector<ConflictInfo>* q : {&space_q_, &land_q_}) {
        h.u32(static_cast<uint32_t>(q->size()));
        for (const ConflictInfo& c : *q) records::visit(rec, c);
    }
    h.value(static_cast<int8_t>(state_));
    h.u8(static_cast<uint8_t>(active_));
    h.u64(tick_);
    h.u64(timer_start_);
    h.boolean(force_);
    h.i32(retreating_);
    h.i32(pause_held_);
    h.boolean(has_choice_);
    h.u8(static_cast<uint8_t>(choice_));
    h.u32(static_cast<uint32_t>(planet_map_.size()));
    for (const std::string& m : planet_map_) h.str(m);
    h.u32(static_cast<uint32_t>(log_.size()));
    for (const ConflictLogEntry& e : log_) records::visit(rec, e);
    last_ar_.hash(h);
}

void ConflictManager::register_crc(CrcRegistry& registry, const std::string& name) const {
    registry.add(name, [this](StateHasher& h) { hash(h); });
}

}  // namespace alamo::galactic
