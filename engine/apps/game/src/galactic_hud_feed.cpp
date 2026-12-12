#include "alamo/game/galactic_hud_feed.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace alamo::game {

// g_planet_fleet faction-emblem index of `player` (game::galactic_faction_emblem, #1243: 0x3d18f0 by the GameConstants
// side names); -1 = no player.
int32_t galactic_faction_icon(const galactic::GalacticSim& g, int32_t player) {
    if (player < 0 || static_cast<size_t>(player) >= g.players().size()) return -1;
    const uint32_t fi = g.players()[static_cast<size_t>(player)].faction;
    if (fi >= g.rules().factions.size()) return -1;
    return galactic_faction_emblem(g.rules().factions[fi].name, g.rules().constants);
}

bool benefits_from_corruption(const galactic::GalacticSim& g, int32_t me) {
    if (me < 0 || static_cast<size_t>(me) >= g.players().size()) return false;
    const uint32_t fx = g.players()[static_cast<size_t>(me)].faction;
    return fx < g.rules().factions.size() && g.rules().factions[fx].benefits_from_corruption;
}

int32_t GalacticHudFeed::type_ranking(uint32_t type) const {
    return type < data_.types.size() ? data_.types.get_int(static_cast<objects::TypeIndex>(type), "Ranking_In_Category") : 0;
}

// Planet overlay icons (ui pass 2): the strongest garrison unit (AI combat power, then type index), the heroes at the
// planet (surface and orbit), and one stack per fleet (count = members, 1..5) plus one land-force stack per owner.
// GALAXY_MAP_PRESENTATION §1.4 (0x3d15b0): the representative unit of a fleet / land force - every unit competes on max
// tactical health (Tactical_Health; a hero needs >=, a non-hero >); with the hero filter (b_filters3) on, the hero with the
// lowest Ranking_In_Category wins (GalacticHud::filter_bits fed back as view_.hero_filter); transports'
// cargo is already in the fleet contents.
std::string GalacticHudFeed::representative_icon(std::span<const objects::ObjectHandle> units, bool hero_filter) const {
    const galactic::GalacticSim* g = galaxy_;
    if (!g) return {};
    const objects::ObjectStore& st = g->store();
    objects::TypeIndex best = objects::kNone, hero = objects::kNone;
    float best_hp = -1.0f;
    int32_t hero_rank = 0;
    for (const objects::ObjectHandle h : units) {
        if (!st.alive(h)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t >= types_.size() || types_[t].icon_name.empty()) continue;
        const bool is_hero = is_named_hero(*g, static_cast<uint32_t>(t)) || types_[t].is_hero;
        const float hp = t < data_.types.size() ? data_.types.get_float(t, "Tactical_Health") : 0.0f;
        if (best == objects::kNone || (is_hero ? hp >= best_hp : hp > best_hp)) {
            best = t;
            best_hp = hp;
        }
        if (is_hero) {
            const int32_t r = type_ranking(t);
            if (hero == objects::kNone || r < hero_rank) {
                hero = t;
                hero_rank = r;
            }
        }
    }
    const objects::TypeIndex pick = hero_filter && hero != objects::kNone ? hero : best;
    return pick == objects::kNone ? std::string() : types_[pick].icon_name;
}

void GalacticHudFeed::planet_icons(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out, uint32_t vis_mask,
                       std::span<const uint32_t> orbit_fleets) const {
    const objects::ObjectStore& st = g.store();
    const galactic::PlanetState& ps = g.planets()[row];
    auto icon = [this](objects::TypeIndex t) { return t < types_.size() ? types_[t].icon_name : std::string(); };
    auto is_hero = [this](objects::TypeIndex t) { return t < types_.size() && types_[t].is_hero; };
    // GRC 2 / REMAINING_GAPS §6.3 (can_see_planet_info for the local player): other players' forces show only as far as
    // the planet's visibility allows - fleet stacks with FleetPresence (one stack per owner unless NumFleets), their
    // size and heroes with FleetContents, the stack's representative icon with FleetContents or MostPowerfulShip, land
    // stacks with NumGroundCompanies, the garrison icon and land heroes with GroundCompanyContents. Own and allied
    // objects are always shown [port]. [port: Minor/MajorStealthHeroes not applied - which heroes are minor or major
    // stealth heroes is not traced (STRATEGIC_GAPS); an all-stealthed enemy fleet stays hidden as before.]
    using PI = galactic::GalacticSim::PlanetInfo;
    const int32_t me = view_.local_player;
    auto see = [&](PI what) { return g.can_see_planet_info_masked(me, row, what, vis_mask); };
    const bool fleet_contents = see(PI::FleetContents);
    const bool ground_count = see(PI::NumGroundCompanies), ground_contents = see(PI::GroundCompanyContents);
    const bool num_fleets = see(PI::NumFleets), most_powerful = see(PI::MostPowerfulShip);
    auto friendly = [&](int32_t owner) { return me >= 0 && owner >= 0 && g.allied(me, owner); };
    float best = -1.0f;
    objects::TypeIndex best_t = objects::kNone;
    std::map<int32_t, uint32_t> land;  // owner -> surface units (owner order)
    for (const objects::ObjectHandle h : ps.surface) {
        if (!st.alive(h)) continue;
        const objects::TypeIndex t = st.type(h);
        if (!friendly(st.owner(h)) && !ground_contents) {
            if (ground_count && !is_hero(t)) ++land[st.owner(h)];
            continue;
        }
        if (is_hero(t)) {
            // GALAXY_MAP_PRESENTATION §1.5: the medal of the hero's faction (faction-icon order: 0 rebel, 1 empire, 3 underworld).
            const int32_t fx = st.owner(h) >= 0 ? galactic_faction_icon(g, st.owner(h)) : -1;
            out.hero_rebel = out.hero_rebel || fx == 0;
            out.hero_empire = out.hero_empire || fx == 1;
            out.hero_underworld = out.hero_underworld || fx == 3;
            out.hero_you = out.hero_you || friendly(st.owner(h));  // #468: g_hero "you" (0x39a230 [H])
            if (!friendly(st.owner(h)) && out.enemy_hero < 0) out.enemy_hero = fx == 1 ? 1 : 0;  // ui4 t03 g_enemy_hero
            continue;
        }
        ++land[st.owner(h)];
        const float power = t < g.rules().types.size() ? g.rules().types[t].ai_combat_power : 0.0f;
        if (power > best || (power == best && t < best_t)) {
            best = power;
            best_t = t;
        }
    }
    if (best_t != objects::kNone) out.garrison_icon = icon(best_t);
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q2): the name label's class from the live ground structures, when the local player
    // sees the ground base info (0x50b840); else class 0.
    if (see(PI::GroundBaseLevel)) {
        size_t n = 0;
        for (const objects::ObjectHandle h : ps.structures) n += st.alive(h) ? 1u : 0u;
        out.label_class = ui::planet_label_class(n, hud_consts_.medium_planet_structures, hud_consts_.large_planet_structures);
    }
    // GALAXY_MAP_PRESENTATION §1.3 / §1.4: one button per orbiting fleet - unit count, the representative unit's icon,
    // stealth (every unit galactic-stealthed) / raid (ConflictManager::raid_force) badges, enemy flag; the fleet's own
    // orbit slot comes from the sim (FleetState::slot, playtest 3 t07; -1 = first free; the ui moves enemy fleets to
    // slot 0 when the orbit is not the local player's). A stealthed enemy fleet is not shown.
    // #1151 (0x3e85e5..0x3e86e8 [H]): the own-orbit layout only when no visible non-empty fleet in orbit is another player's
    // (allies too) and the orbit controller (0x3f9270) is the local player.
    bool foreign_visible = false;
    const auto fleets = g.fleets();
    for (const uint32_t fi : orbit_fleets) {
        const galactic::FleetState& fl = fleets[fi];
        if (fl.owner == me || foreign_visible) continue;
        for (const objects::ObjectHandle m : fl.contents)
            if (st.alive(m) && !g.hidden(m)) {
                foreign_visible = true;
                break;
            }
    }
    out.orbit_local = ui::galactic_orbit_local(me, g.orbit_controller(row), foreign_visible);
    const galactic::ConflictManager* cm = view_.conflicts;
    struct Merged { std::vector<objects::ObjectHandle> live; bool all_stealth = true; uint32_t fleet = 0; };
    auto push_stack = [&](int32_t owner, bool own, const std::vector<objects::ObjectHandle>& live, bool all_stealth, uint32_t fleet,
                          int32_t orbit_slot, std::string_view name = {}) {
        const bool contents = own || fleet_contents;
        ui::GalacticPlanetStack s;
        s.faction = std::max(0, galactic_faction_icon(g, owner));
        s.owner_color = color(owner);  // §1.4 secondary colour (white when the table has none)
        s.units = contents ? static_cast<uint32_t>(live.size()) : 1u;
        s.count = std::clamp<uint32_t>(s.units, 1, 5);
        if (contents || most_powerful) s.icon = representative_icon(live, view_.hero_filter);  // b_filters3
        // ui4 t03 g_enemy_hero: a seen enemy hero in orbit too [port] (Icon_Alternate 1 = i_icon_empire_hero).
        if (contents && !friendly(owner) && out.enemy_hero < 0)
            for (const objects::ObjectHandle m : live)
                if (is_hero(st.type(m))) {
                    out.enemy_hero = galactic_faction_icon(g, owner) == 1 ? 1 : 0;
                    break;
                }
        // #468: g_hero "you" follows g_enemy_hero's rule, so a friendly hero in orbit counts too, as an enemy one does.
        if (friendly(owner) && !out.hero_you)
            for (const objects::ObjectHandle m : live)
                if (is_hero(st.type(m))) {
                    out.hero_you = true;
                    break;
                }
        s.enemy = owner != me;
        s.stealth = all_stealth;
        s.raid = !s.stealth && cm && cm->raid_force(owner, live);
        s.selected = fleet != 0 && view_.selected_fleet == fleet;
        // The button's fleet: a click selects it (GalacticSelect), an own fleet's button (enemy = false) drags it.
        s.fleet = fleet;
        s.slot = orbit_slot;
        s.name = ui::utf8_to_utf32(name);  // [port] #157 the player's own fleet name ("" none)
        // Orbiting heroes show only in their fleet's slot, as in the original (Gabriel, playtest 3, 2026-10-29).
        out.stacks.push_back(std::move(s));
    };
    // #1477 / #1478 (0x2efb40 / 0x3f9370 [H]): retail's slot 0 is one slot however many fleets hold it, so the local
    // player's idle slot-0 fleets here are one button (the first fleet's, units summed) instead of spilling into the
    // free slots 1 and 2 until the zoom consolidation (#1022) merges them. Its click and drag carry every fleet.
    Merged slot0;
    std::vector<uint32_t> slot0_others;
    std::string_view slot0_name;
    for (const uint32_t fi : orbit_fleets) {
        const galactic::FleetState& fl = fleets[fi];
        if (fl.contents.empty()) continue;
        const bool own = friendly(fl.owner);
        if (fl.owner == me && fl.slot == 0 && !fl.moving) {
            std::vector<objects::ObjectHandle> live;
            for (const objects::ObjectHandle m : fl.contents)
                if (st.alive(m)) {
                    live.push_back(m);
                    slot0.all_stealth = slot0.all_stealth && g.hidden(m);
                }
            if (live.empty()) continue;
            const uint32_t fleet = st.alive(fl.object) ? static_cast<uint32_t>(st.id(fl.object)) : 0u;
            slot0.live.insert(slot0.live.end(), live.begin(), live.end());
            if (slot0.fleet == 0) {
                slot0.fleet = fleet;
                slot0_name = displayed_object_name(g, fl.object);
            } else if (fleet != 0) {
                slot0_others.push_back(fleet);
            }
            continue;
        }
        // GALAXY_MAP_PRESENTATION 1.3 (0x3eb680): another player's fleet shows only where the planet passes NumFleets
        // (0x50b5a0), not Fleet_Presence: the Rebel default 0x11 alone shows none (retail TR: no Imperial stacks).
        if (!own && !num_fleets) continue;
        std::vector<objects::ObjectHandle> live;
        bool all_stealth = true;
        for (const objects::ObjectHandle m : fl.contents)
            if (st.alive(m)) {
                live.push_back(m);
                all_stealth = all_stealth && g.hidden(m);
            }
        if (live.empty() || (!own && all_stealth)) continue;
        const uint32_t fleet = st.alive(fl.object) ? static_cast<uint32_t>(st.id(fl.object)) : 0u;
        // [port] #157: an own fleet's name (names are the player's own; other players' fleets show none)
        push_stack(fl.owner, own, live, all_stealth, fleet, fl.slot, fl.owner == me ? displayed_object_name(g, fl.object) : std::string_view{});
    }
    if (!slot0.live.empty()) {
        push_stack(me, true, slot0.live, slot0.all_stealth, slot0.fleet, 0, slot0_name);
        out.stacks.back().merged_fleets = std::move(slot0_others);
        // selected when any of its fleets leads the selection
        for (const uint32_t f : out.stacks.back().merged_fleets)
            out.stacks.back().selected = out.stacks.back().selected || (view_.selected_fleet == f);
    }
    for (const auto& [owner, n] : land) {
        ui::GalacticPlanetStack s;
        s.faction = std::max(0, galactic_faction_icon(g, owner));
        s.owner_color = color(owner);
        s.units = n;
        s.count = std::clamp<uint32_t>(n, 1, 5);
        s.enemy = owner != me;
        s.land = true;
        // Land forces: a click selects the planet (its land organiser) for the local player's own forces [port: the
        // original's land-forces click target is not specified]; other players' land forces are not clickable. Right
        // presses pass through to the planet (RouteHooks::hud_takes).
        if (owner == me && st.alive(ps.object)) s.fleet = static_cast<uint32_t>(st.id(ps.object));
        if (friendly(owner) || ground_contents) {
            std::vector<objects::ObjectHandle> units;
            for (const objects::ObjectHandle h : ps.surface)
                if (st.alive(h) && st.owner(h) == owner) units.push_back(h);
            s.icon = representative_icon(units, view_.hero_filter);
        }
        out.stacks.push_back(std::move(s));
    }
}

// ui4 t03 / t10 (GALAXY_MAP_PRESENTATION §1.7, 0x3ec380): the status icons and the corruption line of planet `row` for the
// local player. g_build: the local player owns the planet and one of its production queues has an entry. g_smuggler /
// g_smuggled: an income siphon runs there, by the local player / by another player (every viewer sees it).
// g_corruption_icon: a corrupted planet shows GameConstants Corruption_Planet_Icon[type] (with b_filters2); an
// uncorrupted one shows entry 8 (i_icon_corruption_info) when the local faction has Benefits_From_Corruption.
// g_corruption_text: while a corruption transition runs, (int)(fraction x 100) in TEXT_CORRUPTION_PERCENT /
// TEXT_CORRUPTION_REMOVE_PERCENT (GALACTIC_REVEAL_CORRUPTION §4.6), shown to every viewer.
void GalacticHudFeed::planet_status(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out) const {
    const galactic::PlanetState& ps = g.planets()[row];
    const int32_t me = view_.local_player;
    if (ps.owner == me)
        for (uint32_t q = 0; q < 2 && !out.building; ++q) out.building = !g.queue_of(row, q).empty();
    const bool siphon = ps.siphon_player != galactic::kNoPlayer && g.frame() < ps.siphon_until;
    out.smuggler = siphon && ps.siphon_player == me;
    out.smuggled = siphon && ps.siphon_player != me;
    out.corrupted = g.corrupted(row);
    {
        if (!corruption_icons_loaded_) {  // GameConstants Corruption_Planet_Icon (8 types, then the info icon)
            corruption_icons_loaded_ = true;
            if (const data::XmlNode& gc = data_.db.constants().element) {
                std::string word;
                for (const char c : std::string(gc.child_text("Corruption_Planet_Icon")) + " ") {
                    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',') {
                        if (!word.empty()) corruption_planet_icons_.push_back(std::move(word));
                        word.clear();
                    } else {
                        word.push_back(c);
                    }
                }
            }
        }
        const int32_t idx = out.corrupted ? static_cast<int32_t>(ps.corruption) : (benefits_from_corruption(g, me) ? 8 : -1);
        if (idx >= 0 && static_cast<size_t>(idx) < corruption_planet_icons_.size()) out.corruption_icon = corruption_planet_icons_[static_cast<size_t>(idx)];
    }
    if (g.corruption_transition_active(row)) {
        const auto pct = static_cast<int32_t>(g.corruption_transition_fraction(row) * 100.0f);
        const char* key = ps.corruption_removing ? "TEXT_CORRUPTION_REMOVE_PERCENT" : "TEXT_CORRUPTION_PERCENT";
        const std::u16string* t = text_.find(key);
        std::u32string line = t ? ui::utf16_to_utf32(*t) : std::u32string();
        std::u32string num;
        for (const char c : std::to_string(pct)) num.push_back(static_cast<char32_t>(c));
        // The text carries a printf field (%d / %s) [M]; without one the number and '%' are appended.
        size_t at = std::u32string::npos;
        for (const std::u32string_view f : {std::u32string_view(U"%d"), std::u32string_view(U"%s"), std::u32string_view(U"%i")})
            if (at == std::u32string::npos) at = line.find(f);
        if (at != std::u32string::npos) line.replace(at, 2, num);
        else line += (line.empty() ? U"" : U" ") + num + U"%";
        out.corruption_text = std::move(line);
    }
}

void GalacticHudFeed::fill(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown, GalacticHudView view,
                           std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f) {
    galaxy_ = g;
    view_ = std::move(view);
    const bool simp_colors = view_.simplified_colors;
    const uint32_t sel_fleet = view_.selected_fleet;
    const uint64_t gframe = g ? g->frame() : UINT64_MAX;
    const int32_t me = view_.local_player;
    const size_t snap_n = shown.size();
    const bool cache_hit = g && gal_hud_cache_.sim == g && gal_hud_cache_.frame == gframe && gal_hud_cache_.local_player == me &&
                           gal_hud_cache_.selected_fleet == sel_fleet && gal_hud_cache_.snap_planets == snap_n &&
                           gal_hud_cache_.hero_filter == view_.hero_filter && gal_hud_cache_.simplified_colors == simp_colors;
    if (cache_hit) {
        planets = gal_hud_cache_.planets;
    } else {
        planets.clear();
        planets.reserve(snap_n);
        std::vector<uint32_t> vis_masks;
        std::vector<std::vector<uint32_t>> fleets_by_planet;
        if (g) {
            g->all_visibility_masks(me, vis_masks);
            fleets_by_planet.resize(g->planets().size());
            const auto fleets = g->fleets();
            for (size_t fi = 0; fi < fleets.size(); ++fi) {
                const galactic::FleetState& fl = fleets[fi];
                if (fl.alive && fl.planet < fleets_by_planet.size()) fleets_by_planet[fl.planet].push_back(static_cast<uint32_t>(fi));
            }
        }
        for (const GalacticHudPlanet& p : shown) {
            ui::GalacticPlanetInfo i;
            i.planet = static_cast<uint32_t>(p.id);
            i.position = {p.position.x, p.position.y, p.position.z};
            i.radius = p.radius;
            std::string row = g && p.row < g->map().planets.name.size() ? g->map().planets.name[p.row] : std::string();
            // Display name: the planet type's Text_ID in MasterTextFile, else the row name.
            const std::u16string* txt = nullptr;
            if (p.type != objects::kNone && p.type < data_.types.size())
                if (const std::string_view id = data_.types.get_string(p.type, "Text_ID"); !id.empty()) txt = text_.find(id);
            i.name = txt ? ui::utf16_to_utf32(*txt) : ui::utf8_to_utf32(row);
            i.owner_color = p.color;
            const uint32_t vm = g && p.row < vis_masks.size() ? vis_masks[p.row] : 0u;
            // #1025 (0x3ea1b0 / 0x3e8a80 [H]): the map colour (name, value, ring, pips, radar blip) and the selected planet's
            // readout = the faction colour lookup 0x33e340 (<Color>, or the #468 simplified colours) of the owner the local
            // player sees (GalacticSim::map_owner), else the Neutral faction's. The palette colour stays the fallback when
            // the table has no such faction.
            if (g && p.row < g->planets().size()) {
                const int32_t own = g->planets()[p.row].owner;
                const int32_t fx = own >= 0 ? galactic_faction_icon(*g, own) : -1;
                i.owner_color = color(g->map_owner_masked(me, p.row, vm), i.owner_color);
                // GALACTIC_DIALOGS §5.3: the allegiance emblem index (0 rebel, 1 empire, 2 underworld, 3 pirate, 4 hutt; the
                // faction-icon order above swaps pirate / underworld); neutral or unowned -> none.
                static constexpr int32_t kAllegiance[] = {0, 1, 3, 2, 4};
                if (fx >= 0 && g->players()[static_cast<size_t>(own)].faction != g->rules().neutral_faction())
                    i.allegiance = kAllegiance[fx];
            }
            // Fog (render apply_galactic_fog: kGalFogged), garrison / hero icons and the fleet / land-force stacks.
            i.fogged = p.fogged;
            if (g && p.row < g->planets().size()) planet_icons(*g, p.row, i, vm, fleets_by_planet[p.row]);
            i.political_control = p.control;
            i.space_level = p.starbase_level > 0 ? p.starbase_level : -1;
            i.ground_level = p.ground_level > 0 ? p.ground_level : -1;
            // ui4 t10 (GALAXY_MAP_PRESENTATION §1.7): the pip rows' lengths - the planet type's Max_Space_Base (0x372780) and
            // Special_Structures_Land (0x372740) [port: the per-planet overrides of planet data +0x230 / +0x238 are not kept].
            if (g && p.row < g->planets().size() && g->planets()[p.row].type < g->rules().types.size()) {
                const galactic::TypeInfo& pt = g->rules().types[g->planets()[p.row].type];
                i.space_max = std::min(pt.max_space_base, 5);
                i.ground_max = std::min(pt.ground_structure_slots, 9);
            }
            i.conflict = p.conflict;
            // ui4 t03 [port]: weather / ability icons from the planet type (b_filters2), the status icons and the corruption line.
            if (p.type != objects::kNone && p.type < data_.types.size()) {
                i.weather_icon = std::string(data_.types.get_string(p.type, "Encyclopedia_Weather_Icon"));
                i.ability_icon = std::string(data_.types.get_string(p.type, "Planet_Ability_Icon"));
            }
            if (g && p.row < g->planets().size()) planet_status(*g, p.row, i);
            if (g && p.row < g->planets().size()) {  // OI host: REMAINING_GAPS §6.3 display gates for the local player
                using PI = galactic::GalacticSim::PlanetInfo;
                i.starbase_info = g->can_see_planet_info_masked(me, p.row, PI::StarbaseLevel, vm);
                i.groundbase_info = g->can_see_planet_info_masked(me, p.row, PI::GroundBaseLevel, vm);
                // GRC 2: the ui gets only what the local player can see.
                if (!i.starbase_info) i.space_level = -1;
                if (!i.groundbase_info) i.ground_level = -1;
                if (!g->can_see_planet_info_masked(me, p.row, PI::PoliticalControl, vm))
                    i.political_control = -1.0f;
                // Text_Planetary_Income (GALACTIC_DIALOGS §5.3), behind the same gate as the planet tooltips: #1031 (0x3e8a80 /
                // 0x3f9610 [H]) "$ %d" of Planet_Income(P, gross 0) now, read-only (planet_income_net_preview), else the base value.
                {
                    const galactic::PlanetState& ps0 = g->planets()[p.row];
                    // §1.7 g_planet_value without the income visibility: the planet base value.
                    if (ps0.type < g->rules().types.size()) i.credits = ps0.destroyed ? g->rules().types[ps0.type].destroyed_credit_value : ps0.base_value;
                }
                if (!i.fogged && g->can_see_planet_info_masked(me, p.row, PI::CreditIncome, vm)) {
                    i.income = static_cast<int64_t>(std::lround(g->planet_income_net_preview(p.row)));
                    // §1.7 g_planet_value with the income visibility (0x50b2a0): the same Planet_Income.
                    i.credits = static_cast<int32_t>(std::max<int64_t>(0, i.income));
                }
            }
            planets.push_back(std::move(i));
        }
        if (g) {
            gal_hud_cache_.sim = g;
            gal_hud_cache_.frame = gframe;
            gal_hud_cache_.local_player = me;
            gal_hud_cache_.selected_fleet = sel_fleet;
            gal_hud_cache_.snap_planets = snap_n;
            gal_hud_cache_.hero_filter = view_.hero_filter;
            gal_hud_cache_.simplified_colors = simp_colors;
            gal_hud_cache_.planets = planets;
            gal_hud_cache_.pop = g->population_used(me);
            gal_hud_cache_.pop_cap = g->population_capacity(me);
            gal_hud_cache_.income = static_cast<int64_t>(std::lround(g->player_income_preview(me)));
        }
    }
    f.planets = planets;
    if (g) {
        f.pop = gal_hud_cache_.pop;
        f.pop_cap = gal_hud_cache_.pop_cap;
        f.income = gal_hud_cache_.income;
    }
}

}  // namespace alamo::game
