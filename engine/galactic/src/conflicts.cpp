#include "alamo/galactic/conflicts.hpp"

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
        i.combatant = types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::StarshipCombatant);
        i.respawn_whole_team = types.get(t, objects::tags::Respawn_Whole_Team_When_Killed);  // mcx4 t05 (§9 / §13)
        i.company = !types.get(t, objects::tags::Company_Units).empty();
        if (const auto u = types.resolve_name(trimmed(types.get(t, objects::tags::Unique_Space_Unit))); u != objects::kNone)
            i.unique_space_unit = static_cast<uint32_t>(u);
        if (const auto transports = types.get_type_refs(t, objects::tags::Company_Transport_Unit); i.company && !transports.empty())
            if (const objects::TypeIndex x = transports.front(); x != objects::kNone && types.get(x, objects::tags::Can_Participate_In_Space_Battle))
                i.space_transport = static_cast<uint32_t>(x);
        i.toughness = types.columns().tactical_health[t] + types.columns().shield_points[t];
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

void ConflictManager::pause_galaxy(bool raise) {
    if (pause) pause(raise);
    else if (raise) sim_->push_pause();
    else sim_->pop_pause();
}

void ConflictManager::raise_pause() {
    if (pause_held_ > 0) return;  // 0x28bb80: only if not raised yet
    pause_held_ = 1;
    pause_galaxy(true);
}

void ConflictManager::release_pause() {
    if (pause_held_ == 0) return;
    pause_held_ = 0;
    pause_galaxy(false);
}

// ---- participants ----

// #754 (legacy MCX4_T11_T12_RE_ANSWERS B2 note [H]: 0x2a00b0 queues a flagged unit of an arriving fleet entry and creates
// it inside the flagship). The flagship is the toughest ship that starts, squadrons, transports and super weapons aside
// (#2147). [port] A fleet lead that starts (#515's pathfinder mark) goes before it for its own fleet: the player chose it.
// Each content that is not a space unit and whose type, or a company member's type, has
// Attach_To_Flagship_During_Space_Battle rides in it (FoC: the hero teams); [port] a company rides whole. Without a ship
// to ride in, a company flies in its own transport.
void ConflictManager::add_flagship_contents(PlanetIndex planet, BattleForces& f) const {
    if (planet >= sim_->planets().size()) return;
    const auto& store = sim_->store();
    const auto& types = sim_->rules().types;
    ObjectHandle toughest;
    float most = -1.0f;
    for (ObjectHandle h : f.start) {
        const ConflictTypeInfo& ti = rules_->type(static_cast<uint32_t>(store.type(h)));
        if (!ti.members.empty() || ti.super_weapon || ti.toughness <= most) continue;
        toughest = h;
        most = ti.toughness;
    }
    for (uint32_t fi : sim_->planets()[planet].orbit) {
        const FleetState& fl = sim_->fleets()[fi];
        if (!fl.alive || fl.moving || fl.owner != f.player) continue;
        ObjectHandle lead = toughest;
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
            if (!flagged) continue;
            f.flagship_contents.push_back({m, lead});
            std::erase(f.start, m);  // its transport stays empty and does not fly
            std::erase(f.reserve, m);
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

std::vector<ObjectHandle> ConflictManager::space_battle_units(PlanetIndex planet, int32_t player) const {
    std::vector<ObjectHandle> out = orbit_units(planet, player);
    for (ObjectHandle h : orbit_cargo(planet, player))
        if (flies_as_transport(h)) out.push_back(h);
    return out;
}

bool ConflictManager::flies_as_transport(ObjectHandle h) const {
    return rules_->type(static_cast<uint32_t>(sim_->store().type(h))).space_transport != kNoIndex;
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
            if (!sim_->is_live_ground_structure(st)) continue;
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
            if (sim_->is_live_ground_structure(s)) {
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
    retreat_ground(player, planet, surface_units(planet, player));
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
    for (ObjectHandle s : p.structures) def = def || (sim_->is_live_ground_structure(s) && sim_->store().owner(s) == c.defender);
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
                auto_setup(head, false);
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

}  // namespace alamo::galactic
