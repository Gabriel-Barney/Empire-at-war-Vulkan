#include "alamo/game/galactic_hud_feed.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include "alamo/core/ascii.hpp"
#include "alamo/ui/gui_screens.hpp"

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

bool GalacticHudFeed::unit_selected(uint32_t object) const {
    return std::find(view_.selection.begin(), view_.selection.end(), object) != view_.selection.end();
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
std::string GalacticHudFeed::representative_icon(std::span<const objects::ObjectHandle> units) const {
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
    const objects::TypeIndex pick = view_.hero_filter && hero != objects::kNone ? hero : best;
    return pick == objects::kNone ? std::string() : types_[pick].icon_name;
}

void GalacticHudFeed::planet_icons(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out, uint32_t vis_mask,
                       std::span<const uint32_t> orbit_fleets) const {
    const objects::ObjectStore& st = g.store();
    const galactic::PlanetState& ps = g.planets()[row];
    auto icon = [this](objects::TypeIndex t) { return t < types_.size() ? types_[t].icon_name : std::string(); };
    auto is_hero = [this](objects::TypeIndex t) { return t < types_.size() && types_[t].is_hero; };
    // GRC 2 / REMAINING_GAPS §6.3 (can_see_planet_info for the local player): other players' forces show only as far as
    // the planet's visibility allows - enemy fleet stacks with NumFleets, their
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
        if (contents || most_powerful) s.icon = representative_icon(live);  // b_filters3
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
            s.icon = representative_icon(units);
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

// ---- the planet map (GALACTIC_PLANET_MAP) -------------------------------------------------------------------
// §1.1: a selected planet in galactic mode with an accessible surface; for a planet the local player does not own, ground
// the local player may see.
bool planet_map_allowed(const galactic::GalacticSim* g, uint32_t planet, int32_t me) {
    if (!g || !planet) return false;
    const PlanetIndex row = planet_index(*g, planet);
    if (row == kInvalidPlanet || !g->surface_accessible(row)) return false;
    return g->planets()[row].owner == me ||
           g->can_see_planet_info(me, row, galactic::GalacticSim::PlanetInfo::GroundCompanyContents);
}

const game::PlanetMapMarkers& GalacticHudFeed::planet_map_markers(objects::TypeIndex planet_type) {
    auto [it, fresh] = planet_map_markers_.try_emplace(planet_type);
    if (fresh) it->second = game::load_planet_map_markers(data_, planet_type);
    return it->second;
}

void GalacticHudFeed::planet_map_feed(ui::GalacticPlanetMap& m) {
    const galactic::GalacticSim* g = galaxy_;
    if (!g) return;
    const PlanetIndex row = planet_index(*g, view_.selected_planet);
    if (row == kInvalidPlanet) return;
    const galactic::PlanetState& ps = g->planets()[row];
    const objects::ObjectStore& st = g->store();
    const int32_t me = view_.local_player;
    m.foreign = ps.owner != me;
    m.planet = view_.selected_planet;
    const auto pt = static_cast<objects::TypeIndex>(ps.type);
    auto icon = [&](uint32_t t) { return t < types_.size() ? types_[t].icon_name : std::string(); };
    if (pt != objects::kNone && pt < data_.types.size()) {  // §3.1 picture, §1.2 step 6 icons
        m.picture = ui::planet_info_map_icon(ascii_trim(data_.types.get_string(pt, "Land_Tactical_Map")));
        m.weather_icon = std::string(data_.types.get_string(pt, "Encyclopedia_Weather_Icon"));
        m.ability_icon = std::string(data_.types.get_string(pt, "Planet_Ability_Icon"));
    }
    // §4: pads from the markers, the structures (§4.4) and the owner's landed units (§4.5).
    const game::PlanetMapMarkers& mk = planet_map_markers(pt);
    std::vector<game::PlanetMapPad> pads = game::planet_map_pads(mk.markers);
    std::vector<game::PlanetMapStructure> structures;
    int32_t live_structures = 0;
    for (const objects::ObjectHandle h : ps.structures) {
        if (!st.alive(h)) continue;
        ++live_structures;
        const objects::TypeIndex t = st.type(h);
        game::PlanetMapStructure s;
        s.object = static_cast<uint32_t>(st.id(h));
        s.type = t;
        const std::string_view base = ascii_trim(data_.types.get_string(t, "Base_Position"));
        s.base = ascii_iequals(base, "In_Base") ? uint8_t{1} : ascii_iequals(base, "Out_Base") ? uint8_t{2} : uint8_t{0};
        if (const galactic::GalacticSim::StructureSlot* sl = g->structure_slot(st.id(h))) s.marker = sl->marker;
        const objects::TypeIndex other =
            data_.types.resolve_name(ascii_trim(data_.types.get_string(t, "Place_Other_Type_At_Every_Specific_Marker_Position")));
        s.place_other = other != objects::kNone ? other : game::kNoMapType;
        for (const std::string_view tok : data_.types.get_list(t, "Tactical_Additional_Structure_Type"))
            if (const objects::TypeIndex x = data_.types.resolve_name(ascii_trim(tok)); x != objects::kNone) s.additional.push_back(x);
        structures.push_back(std::move(s));
    }
    std::vector<game::MapMarkerSend> sends;  // the SetMarkerID commands of this rebuild (§4.4 step 3, §4.5)
    game::place_map_structures(
        pads, structures,
        [this](uint32_t t) {
            return t < data_.types.size() ? data_.types.get_float(static_cast<objects::TypeIndex>(t), "Base_Shield_Radius") : 0.0f;
        },
        &sends);
    std::vector<uint32_t> units, unit_types;
    std::vector<int32_t> unit_markers;
    for (const objects::ObjectHandle h : ps.surface)
        if (st.alive(h) && st.owner(h) == ps.owner) {
            units.push_back(static_cast<uint32_t>(st.id(h)));
            unit_types.push_back(st.type(h));
            const galactic::GalacticSim::StructureSlot* sl = g->structure_slot(st.id(h));
            unit_markers.push_back(sl ? sl->marker : -1);
        }
    game::place_map_units(pads, units, unit_types, unit_markers, &sends);
    // [port] each change once: the feed runs every frame and the command lands a tick later (retail sends on each rebuild).
    // An entry is dropped as soon as the object's marker in the sim changes at all (this send applied, or another one such as
    // a pad drop), so a later change back is sent again.
    auto sim_marker = [g](uint32_t object) {
        const galactic::GalacticSim::StructureSlot* sl = g->structure_slot(static_cast<objects::ObjectId>(object));
        return sl ? sl->marker : -1;
    };
    for (auto it = map_marker_sent_.begin(); it != map_marker_sent_.end();) {
        if (sim_marker(it->first) != it->second.before) it = map_marker_sent_.erase(it);
        else ++it;
    }
    for (const game::MapMarkerSend& e : sends) {
        if (!view_.send_marker) break;
        const auto it = map_marker_sent_.find(e.object);
        if (it != map_marker_sent_.end() && it->second.sent == e.marker) continue;
        map_marker_sent_[e.object] = {e.marker, sim_marker(e.object)};
        view_.send_marker(e);
    }
    for (const game::PlanetMapPad& p : pads) {
        ui::GalacticMapPad q;
        q.unit_pad = p.group == game::MapPadGroup::Unit;
        q.index = p.index;
        q.uv = {p.x, p.y};
        q.icon = p.type != game::kNoMapType ? icon(p.type) : std::string();
        q.object = p.holds_type ? 0u : p.object;
        q.tag = p.tag;
        q.blank = game::map_pad_draws_blank(p);
        q.marker = p.marker;
        q.alt = p.cls == game::MapMarkerClass::Bunker ? 0 : p.cls == game::MapMarkerClass::BuildPad ? 1 : -1;  // §4.2
        q.dimmed = p.dimmed;
        q.shield = mk.world_width > 0.0f ? 2.0f * p.shield_radius / mk.world_width : 0.0f;
        m.pads.push_back(std::move(q));
    }
    // §5: the local player's ground units in orbit (their fleets in orbit-slot order), stacked by type.
    std::vector<const galactic::FleetState*> fleets;
    for (const galactic::FleetState& fl : g->fleets())
        if (fl.alive && fl.planet == row && fl.owner == me) fleets.push_back(&fl);
    std::stable_sort(fleets.begin(), fleets.end(), [](const galactic::FleetState* a, const galactic::FleetState* b) {
        return static_cast<uint32_t>(a->slot) < static_cast<uint32_t>(b->slot);  // slot -1 last
    });
    std::vector<game::MapOrbitUnit> orbit;
    for (const galactic::FleetState* fl : fleets) {
        if (!st.alive(fl->object)) continue;
        for (const objects::ObjectHandle h : fl->contents) {
            if (!st.alive(h)) continue;
            const objects::TypeIndex t = st.type(h);
            if (t >= g->rules().types.size() || g->rules().types[t].kind != galactic::UnitKind::GroundUnit) continue;
            orbit.push_back({static_cast<uint32_t>(st.id(h)), static_cast<uint32_t>(st.id(fl->object)), t});
        }
    }
    for (const game::MapOrbitStack& o : game::map_orbit_stacks(orbit)) m.orbit.push_back({o.unit, o.fleet, o.count, icon(o.type)});
    // §7 caps; §5 surface full (0x3f9530 >= Max_Ground_Forces_On_Planet; [port] the land refusal's own rule, so a planet in
    // battle takes more).
    m.units = g->surface_forces(row);
    m.surface_full = !ps.in_battle && m.units >= g->rules().constants.max_ground_forces_on_planet;
    m.unit_cap = game::kMapUnitPads;  // §7 [M]: the organiser's garrison pad count
    m.structures = g->ground_base_level(row) < 1 ? 0 : live_structures;
    m.structure_cap = ps.type < g->rules().types.size() ? g->rules().types[ps.type].ground_structure_slots : -1;
}
GalacticHudFeed::LandArt GalacticHudFeed::fill(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown, GalacticHudView view,
                                              std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f) {
    // Presentation reads only: the visibility / production holder scans run once per player for the whole HUD build.
    std::optional<galactic::GalacticSim::QueryScan> scan;
    if (g) scan.emplace(*g);
    if (galaxy_ != g || view_.local_player != view.local_player) reset();
    galaxy_ = g;
    view_ = std::move(view);
    fill_planets(g, shown, planets, f);
    // #1125: the production orders given while paused apply at the first tick after unpause (no tick runs while paused);
    // the HUD shows their outcome at once, as retail runs them at once (game::paused_production).
    std::shared_ptr<const PausedProduction> paused;
    if (g && !view_.paused_orders.empty())
        if (PausedProduction pp = paused_production(*g, view_.local_player, view_.paused_orders); !pp.planets.empty())
            paused = std::make_shared<const PausedProduction>(std::move(pp));
    if (g && view_.local_player >= 0 && static_cast<size_t>(view_.local_player) < g->players().size()) {
        f.credits = static_cast<int64_t>(paused ? paused->credits : g->credits(view_.local_player));
        f.day = g->galactic_day();
        f.tech = g->players()[static_cast<size_t>(view_.local_player)].tech_level;
        // ui ask 7: population used / capacity. #1031 (0x3e8a80 [H]): Text_Day_Credits = "$ %d" of round(Player_Income(local,
        // consume 0)), the next cycle's income (already non-zero on day 1), not the last payment.
        if (paused) f.pop += paused->population;
        // HUD_GAPS §4: the day pips = the fiscal-cycle timer (mode frame - cycle start) / round(30 x Fiscal_Cycle_Time).
        f.cycle_fraction = galactic_cycle_fraction(*g);
        f.day_pip_flash = true;
    }
    // Playtest 2 (base 24 / 26.jpg): the fleet organiser (Fleet 1..3 boxes) belongs to the zoomed planet view only - never
    // over the galaxy view, even with a fleet selected (ui ask 9's fleet-selection trigger opened it there).
    f.organize_open = view_.zoomed && view_.selected_planet != 0;
    // The destination provider filters the free slots for the current selection or drag.
    f.show_fleet_slots = view_.selected_fleet != 0;
    if (g) f.empty_slot_color = color(view_.local_player);
    f.simplified_colors = view_.simplified_colors;  // #468
    f.paused = view_.pause_requested;
    for (ui::GalacticPlanetInfo& p : planets) p.selected = p.planet == view_.selected_planet;
    f.advanced_map_open = view_.map_open;
    f.planet_map = {};
    if (f.advanced_map_open) planet_map_feed(f.planet_map);
    providers(f, std::move(paused));
    return selected_panel(g, f);
}

GalacticHudFeed::LandArt GalacticHudFeed::selected_panel(const galactic::GalacticSim* g, ui::GalacticHudFrame& f) {
    // #1070 (0x3e3a20 [H]): the land picture (land_art_ALT*) dims to alpha 0.25 while the planet's ground forces are unseen.
    float land_alpha = 1.0f;
    if (g && view_.selected_planet != 0)
        if (const PlanetIndex lpi = planet_index(*g, view_.selected_planet); lpi != kInvalidPlanet) {
            using PI = galactic::GalacticSim::PlanetInfo;
            land_alpha = game::organiser_land_alpha(g->can_see_planet_info(view_.local_player, lpi, PI::GroundCompanyContents),
                                                    g->can_see_planet_info(view_.local_player, lpi, PI::NumGroundCompanies));
        }
    // #1029 (0x3e83a0 [H]): the organiser's land picture is its shell alternate (land_art_ALT<n>), not the faction's.
    int32_t land_art = -1;
    if (g && view_.selected_planet != 0)
        if (const PlanetIndex spi = planet_index(*g, view_.selected_planet); spi != kInvalidPlanet) {
            const galactic::PlanetState& ps = g->planets()[spi];
            const auto pt = static_cast<objects::TypeIndex>(ps.type);
            const int32_t zoomed = pt < data_.types.size() ? data_.types.get(pt, objects::tags::Zoomed_Terrain_Index) : 0;
            land_art = game::organiser_land_art(zoomed, ps.destroyed);
            // #1068 (0x3e8a80 -> 0x3e1280 [H]): the structure row. Special_Structures_Land (0x372740); the special structures
            // (0x3f8b60, none without a ground base: 0x3f8af0) with their icons, only while the local player sees them
            // (0x50c300).
            f.structure_slots = ps.type < g->rules().types.size() ? g->rules().types[ps.type].ground_structure_slots : -1;
            f.structures_seen = g->can_see_planet_info(view_.local_player, spi, galactic::GalacticSim::PlanetInfo::SpecialStructures);
            hud_structure_icons_.clear();
            if (f.structures_seen && g->ground_base_level(spi) > 0) {
                const objects::ObjectStore& st = g->store();
                for (const objects::ObjectHandle sh : ps.structures) {
                    if (!st.alive(sh)) continue;
                    const objects::TypeIndex t = st.type(sh);
                    hud_structure_icons_.push_back(t < types_.size() ? types_[t].icon_name : std::string());
                }
            }
            f.structure_icons = hud_structure_icons_;
            // #1083 (0x3e3a20 [H]): the garrison on the board. Pads only on an accessible surface (0x375220) and while the
            // ground company contents (0x50b970) or count (0x50ba40) are seen; the units of the surface list that 0x39a2c0
            // accepts for the planet's owner ([M] read as allied with it), not flagged +0x3a0 & 2 ([port] not modelled).
            using PI = galactic::GalacticSim::PlanetInfo;
            f.garrison_known = g->can_see_planet_info(view_.local_player, spi, PI::GroundCompanyContents);
            f.garrison_shown = g->surface_accessible(spi) && (f.garrison_known || g->can_see_planet_info(view_.local_player, spi, PI::NumGroundCompanies));
            hud_garrison_.clear();
            if (f.garrison_shown) {
                const objects::ObjectStore& st = g->store();
                for (const objects::ObjectHandle uh : ps.surface) {
                    if (!st.alive(uh) || !g->allied(st.owner(uh), ps.owner) || hud_garrison_.size() >= 10) continue;
                    ui::GalacticFleetSlot gs;
                    gs.object = static_cast<uint32_t>(st.id(uh));
                    gs.foreign = st.owner(uh) != view_.local_player;  // 0x3e3a20: only own units drag from the board
                    gs.selected = f.garrison_known && !gs.foreign && unit_selected(gs.object);
                    const objects::TypeIndex t = st.type(uh);
                    gs.icon = t < types_.size() ? types_[t].icon_name : std::string();
                    hud_garrison_.push_back(std::move(gs));
                }
            }
            f.garrison = hud_garrison_;
        }
    // §5.1.1 (0x3e8a80): an inaccessible (or destroyed) surface forces the space tab.
    if (g && view_.selected_planet != 0)
        if (const PlanetIndex spi = planet_index(*g, view_.selected_planet); spi != kInvalidPlanet) {
            f.land_tab_allowed = g->surface_accessible(spi);
            // ui4 t10 (§1.7): Text_Land_Fleet's gates - no ground picture (a destroyed or space-only planet, #1029), the
            // ground forces' visibility (0x50ba40).
            f.planet_destroyed = land_art == game::kOrganiserNoGround;
            f.ground_forces_unknown = g->planets()[spi].owner != view_.local_player &&
                                      !g->can_see_planet_info(view_.local_player, spi, galactic::GalacticSim::PlanetInfo::GroundCompanyContents);
        }
    return {land_art, land_alpha};
}

namespace {

// The same source drives a move click and its destination preview. A selected object can be
// a whole fleet, a member of one, or a surface unit which must launch before it can travel.
std::optional<ui::GalacticOrganiserDrag> slot_source(const galactic::GalacticSim& g, int32_t me, uint32_t id) {
    const auto& store = g.store();
    const auto h = store.find(static_cast<objects::ObjectId>(id));
    if (!store.alive(h) || store.owner(h) != me) return std::nullopt;
    const uint32_t whole = g.fleet_of(h);
    const uint32_t fleet = whole != galactic::kNoFleet ? whole : g.fleet_containing(h);
    if (fleet != galactic::kNoFleet) {
        const auto& fl = g.fleets()[fleet];
        if (fl.moving || fl.planet == kInvalidPlanet || fl.owner != me) return std::nullopt;
        return ui::GalacticOrganiserDrag{true, static_cast<uint32_t>(store.id(fl.object)), whole == galactic::kNoFleet ? id : 0,
                                         static_cast<uint32_t>(store.id(g.planets()[fl.planet].object)), {}, fl.slot == 0 && whole != galactic::kNoFleet};
    }
    for (const auto& p : g.planets())
        if (std::find(p.surface.begin(), p.surface.end(), h) != p.surface.end())
            return ui::GalacticOrganiserDrag{false, 0, id, static_cast<uint32_t>(store.id(p.object)), {}};
    return std::nullopt;
}

// Cache source lookups and reuse the pathfinding buffers across visible planets in one frame.
struct SlotRoutes {
    struct Origin {
        galactic::PathRequest path;
        std::vector<objects::ObjectHandle> units;
        bool mobile = false, merge = false;
    };
    std::vector<uint32_t> sources;
    std::vector<Origin> origins;
    std::optional<galactic::PlayerView> view;
    galactic::PathScratch scratch;
    std::vector<PlanetIndex> path;

    // Match the orders: slot-zero fleets at one planet merge before travelling. A carrier in
    // that group can take a squadron that would have no route on its own.
    void prepare(const galactic::GalacticSim& g, int32_t me, std::span<const uint32_t> ids) {
        sources.assign(ids.begin(), ids.end());
        origins.clear();
        std::map<PlanetIndex, size_t> shared;
        for (uint32_t id : ids) {
            const auto source = slot_source(g, me, id);
            if (!source) {
                origins.clear();
                return;
            }
            const auto planet = planet_index(g, source->planet);
            size_t i = origins.size();
            if (source->shared_slot) i = shared.try_emplace(planet, i).first->second;
            const auto h = g.store().find(static_cast<objects::ObjectId>(id));
            if (i == origins.size()) origins.emplace_back().path.source = planet;
            else origins[i].merge = true;
            auto& units = origins[i].units;
            if (source->unit) units.push_back(h);
            else {
                const auto& contents = g.fleets()[g.fleet_of(h)].contents;
                units.insert(units.end(), contents.begin(), contents.end());
            }
        }
        for (auto& origin : origins) {
            origin.mobile = g.can_jump(origin.units);
            const bool hidden = std::ranges::all_of(origin.units, [&](auto h) { return g.hidden(h); });
            auto& request = origin.path;
            request.allow_unknown_or_neutral = request.allow_enemy_owned = request.skip_danger_check = hidden;
        }
    }

    bool reachable(const galactic::GalacticSim& g, int32_t me, std::span<const uint32_t> ids, PlanetIndex target) {
        if (!std::ranges::equal(sources, ids)) prepare(g, me, ids);
        if (origins.empty()) return false;
        for (auto& origin : origins) {
            auto& request = origin.path;
            if (request.source == kInvalidPlanet) return false;
            if (origin.merge && g.players()[static_cast<size_t>(me)].human && !g.story_gates().fleet_combine) return false;
            if (request.source == target) continue;
            if (!origin.mobile || g.story_gates().has(target, galactic::StoryGates::kRestricted)) return false;
            if (!view) view = g.player_view(me, true);
            request.destination = target;
            if (!galactic::find_fleet_path(g.graph(), *view, request, scratch, path)) return false;
        }
        return true;
    }
};

}  // namespace

void GalacticHudFeed::providers(ui::GalacticHudFrame& f, std::shared_ptr<const PausedProduction> paused) {
    f.slot_sources.clear();
    if (view_.selection.empty() && view_.selected_fleet) view_.selection.push_back(view_.selected_fleet);
    if (galaxy_) {
        for (uint32_t id : view_.selection) {
            auto source = slot_source(*galaxy_, view_.local_player, id);
            if (!source) {
                f.slot_sources.clear();
                break;
            }
            f.slot_sources.push_back(*source);
        }
    }
    f.providers.fleet_destination = [this, routes = SlotRoutes{}](std::span<const uint32_t> drag, uint32_t planet) mutable {
        if (!galaxy_) return false;
        const int32_t me = view_.local_player;
        const PlanetIndex target = galaxy_->planet_of(galaxy_->store().find(static_cast<objects::ObjectId>(planet)));
        if (target == kInvalidPlanet || me < 0 || static_cast<size_t>(me) >= galaxy_->players().size()) return false;
        if (drag.empty()) drag = view_.selection;
        return routes.reachable(*galaxy_, me, drag, target);
    };
    const std::vector<ui::HudTypeInfo>* types = &types_;
    // legacy docs/re/UI.md §7.5: every fleet in orbit that the local player may see, with its slot and enemy flag; the ui places them in the
    // three panes. The visibility is the map stacks' rule (planet_icons): own and allied fleets always, others with
    // FleetPresence and not all-stealthed, their units only with FleetContents (else one blank unit, as the map's single stack).
    // #515: each unit's fleet-lead flag (GalacticSim::pathfinder) and whether its type may lead (not TACTICAL_SUPER_WEAPON).
    f.providers.fleets = [this, types, otypes = &data_.types](uint32_t planet, std::vector<ui::GalacticFleet>& out) {
        const galactic::GalacticSim* gs = galaxy_;
        if (!gs) return;
        const PlanetIndex row = planet_index(*gs, planet);
        if (row == kInvalidPlanet) return;
        using PI = galactic::GalacticSim::PlanetInfo;
        const int32_t me = view_.local_player;
        const bool presence = gs->can_see_planet_info(me, row, PI::FleetPresence);
        const bool contents = gs->can_see_planet_info(me, row, PI::FleetContents);
        const objects::ObjectStore& st = gs->store();
        for (const galactic::FleetState& fl : gs->fleets()) {
            if (!fl.alive || fl.planet != row || fl.contents.empty()) continue;
            const bool own = me >= 0 && fl.owner >= 0 && gs->allied(me, fl.owner);
            if (!own && !presence) continue;
            ui::GalacticFleet gf;
            gf.fleet = st.alive(fl.object) ? static_cast<uint32_t>(st.id(fl.object)) : 0u;
            gf.slot = fl.slot;
            gf.enemy = fl.owner != me;
            gf.name = ui::utf8_to_utf32(displayed_object_name(*gs, fl.object));
            {  // #1243: a member type's Galactic_Fleet_Override_Icon_Index (FoC: the Death Star) wins over the faction's
                std::vector<objects::TypeIndex> member_types;
                for (const objects::ObjectHandle m : fl.contents)
                    if (st.alive(m)) member_types.push_back(st.type(m));
                gf.emblem = galactic_fleet_emblem(*otypes, member_types, galactic_faction_icon(*gs, fl.owner));
            }
            bool all_stealth = true;
            for (const objects::ObjectHandle m : fl.contents) {
                if (!st.alive(m)) continue;
                all_stealth = all_stealth && gs->hidden(m);
                if (!own && !contents) {
                    if (gf.units.empty()) gf.units.push_back({0u, std::string(), 1, false});
                    continue;
                }
                const objects::TypeIndex t = st.type(m);
                const auto id = static_cast<uint32_t>(st.id(m));
                gf.units.push_back({id, t < types->size() ? (*types)[t].icon_name : std::string(), 1, !gf.enemy && unit_selected(id), t,
                                    ui::utf8_to_utf32(displayed_object_name(*gs, m)), gs->pathfinder(m),
                                    t < otypes->size() && otypes->has_behavior(t, objects::BehaviorSet::Space, objects::beh::TacticalSuperWeapon)});
            }
            if (gf.units.empty() || gf.fleet == 0 || (!own && all_stealth)) continue;
            // The map stack's badges (planet_icons): stealth when every unit is hidden, else raid by the conflict rule.
            gf.stealth = all_stealth;
            if (!gf.stealth && view_.conflicts) {
                std::vector<objects::ObjectHandle> live;
                for (const objects::ObjectHandle m : fl.contents)
                    if (st.alive(m)) live.push_back(m);
                gf.raid = view_.conflicts->raid_force(fl.owner, live);
            }
            out.push_back(std::move(gf));
        }
    };
    // OI host: build bar = GalacticSim::buildable (type-index order) at the planet for the local player; cost =
    // GalacticSim::build_cost_for at the planet (A2K_T01 §1: planet / player price modifiers such as the Emperor's
    // discount, the corruption price multiplier, the tech-upgrade multiplier), block = GalacticSim::can_enqueue's reason
    // (queue full, pop cap, funds; const reads, no side effects), enabled = no block, queued = the local player's entries of
    // the type in the planet's queues; structure = ground / orbital structure or starbase (b_Create_NN);
    // production_disabled = the player's production-disabled list (REMAINING_GAPS §1.5).
    // ui4 t12 (GALACTIC_DIALOGS §5.1.1): row = GUI_Row 0 -> 0 (lower pads), else 1 (upper pads).
    f.providers.build_options = [this, types, otypes = &data_.types, paused](uint32_t planet, std::vector<ui::GalacticBuildOption>& out) {
        const galactic::GalacticSim* gs = galaxy_;
        if (!gs) return;
        const int32_t gframe = gs->frame();
        if (!paused && gal_hud_cache_.build_sim == gs && gal_hud_cache_.build_frame == gframe &&
            gal_hud_cache_.build_player == view_.local_player && gal_hud_cache_.build_planet == planet) {
            out = gal_hud_cache_.build_options;
            return;
        }
        const PlanetIndex pi = planet_index(*gs, planet);
        if (pi == kInvalidPlanet) return;
        // Precompute static Build_Tab_* / GUI_Row metadata once per GameObjectTypes (avoids ~720 XML tag lookups per rebuild).
        auto& meta = gal_hud_cache_.type_build_meta;
        if (meta.size() != otypes->size()) {
            meta.resize(otypes->size());
            for (size_t i = 0; i < otypes->size(); ++i) {
                const auto t = static_cast<objects::TypeIndex>(i);
                TypeBuildMeta& m = meta[i];
                m.listed = game::galactic_build_listed([otypes, t](std::string_view tag) { return otypes->get_bool(t, tag); }) ? uint8_t{1} : uint8_t{0};
                m.row = otypes->get_int(t, "GUI_Row") == 0 ? uint8_t{0} : uint8_t{1};
                m.tab_space = (otypes->get_bool(t, "Build_Tab_Space_Units") || otypes->get_bool(t, "Build_Tab_Space_Station")) ? uint8_t{1} : uint8_t{0};
                m.tab_land = (otypes->get_bool(t, "Build_Tab_Land_Units") || otypes->get_bool(t, "Build_Tab_Special_Structures") ||
                              otypes->get_bool(t, "Build_Tab_Outpost"))
                                 ? uint8_t{1}
                                 : uint8_t{0};
            }
        }
        out = galactic_build_options(*gs, view_.local_player, pi,
                                     [types](uint32_t t) { return t < types->size() ? (*types)[t].icon_name : std::string(); });
        if (paused) apply_paused_production(*paused, *gs, view_.local_player, pi, out);  // #1125
        // mcx4 t14 (§5.1.1 step 1): a type with no Build_Tab_* flag is never listed.
        std::erase_if(out, [&meta](const ui::GalacticBuildOption& o) {
            return o.type_index >= meta.size() || !meta[o.type_index].listed;
        });
        for (ui::GalacticBuildOption& o : out) {
            const TypeBuildMeta& m = meta[o.type_index];
            o.row = m.row;
            // #1474: honor explicit Build_Tab_* flags so mods that gate ships with Required_Special_Structures
            // (Required_Star_Base_Level 0 -> fixup's required_ground_base 1) keep space units on the space tab.
            if (m.tab_space && !m.tab_land) o.space = true;
            else if (m.tab_land && !m.tab_space) o.space = false;
        }
        // #1474: structures before units, ascending cost (matches retail build tray ordering).
        std::stable_sort(out.begin(), out.end(), [](const ui::GalacticBuildOption& a, const ui::GalacticBuildOption& b) {
            if (a.structure != b.structure) return a.structure;
            return a.cost < b.cost;
        });
        if (!paused) {
            gal_hud_cache_.build_sim = gs;
            gal_hud_cache_.build_frame = gframe;
            gal_hud_cache_.build_player = view_.local_player;
            gal_hud_cache_.build_planet = planet;
            gal_hud_cache_.build_options = out;
        }
    };
    // GALACTIC_DIALOGS §5.2: the selected planet's build queues (the local player's entries, head first): space queue on
    // queue00..04, ground queue on queue05..09 (HudQueueEntry::land); the head's timer gives the dial. A click cancels
    // through Production {cancel, queue, index} at the planet.
    f.providers.build_queue = [this, types, sel = view_.selected_planet, paused](std::vector<ui::HudQueueEntry>& out) {
        const galactic::GalacticSim* gs = galaxy_;
        if (!gs || sel == 0) return;
        const PlanetIndex pi = planet_index(*gs, sel);
        if (pi == kInvalidPlanet) return;
        const int32_t me = view_.local_player;
        const int32_t now = gs->frame();
        // #1125: while paused, the queues as the orders will leave them; an ordered item waits at 0 %, and a click on it
        // cancels it by its index after the buys (the cancel drains after them).
        if (const auto* pq = paused ? paused->at(pi) : nullptr) {
            for (const uint32_t q : {static_cast<uint32_t>(galactic::kSpaceQueue), static_cast<uint32_t>(galactic::kGroundQueue)})
                for (size_t i = 0; i < (*pq)[q].size() && i <= 0xFFu; ++i) {
                    const PausedQueueEntry& pe = (*pq)[q][i];
                    if (pe.player != me || pe.type > 0xFFFFu) continue;
                    ui::HudQueueEntry e;
                    e.type_index = static_cast<uint16_t>(pe.type);
                    e.icon = pe.type < types->size() ? (*types)[pe.type].icon_name : std::string();
                    if (i == 0 && !pe.pending && pe.real_index == 0) {
                        const galactic::BuildEntry& b = gs->queue_of(pi, q)[0];
                        e.progress = b.duration > 0 ? std::clamp(static_cast<float>(now - b.start) / static_cast<float>(b.duration), 0.0f, 1.0f)
                                                    : 0.0f;
                    }
                    e.location = sel;
                    e.queue = static_cast<uint8_t>(q);
                    e.index = static_cast<uint8_t>(i);
                    e.land = q == galactic::kGroundQueue;
                    out.push_back(std::move(e));
                }
            return;
        }
        for (const uint32_t q : {static_cast<uint32_t>(galactic::kSpaceQueue), static_cast<uint32_t>(galactic::kGroundQueue)}) {
            const std::span<const galactic::BuildEntry> queue = gs->queue_of(pi, q);
            for (size_t i = 0; i < queue.size() && i <= 0xFFu; ++i) {
                const galactic::BuildEntry& b = queue[i];
                if (b.player != me || b.type > 0xFFFFu) continue;
                ui::HudQueueEntry e;
                e.type_index = static_cast<uint16_t>(b.type);
                e.icon = b.type < types->size() ? (*types)[b.type].icon_name : std::string();
                e.progress = (i == 0 && b.duration > 0)
                                 ? std::clamp(static_cast<float>(now - b.start) / static_cast<float>(b.duration), 0.0f, 1.0f)
                                 : 0.0f;
                e.location = sel;
                e.queue = static_cast<uint8_t>(q);
                e.index = static_cast<uint8_t>(i);
                e.land = q == galactic::kGroundQueue;
                out.push_back(std::move(e));
            }
        }
    };
    // #455: the drag rows, cached per fleet and galaxy frame (drag_special_row).
    f.providers.drag_special_ability = [this](uint32_t fleet_id, uint32_t planet, ui::GalacticSpecialAbility& out) {
        const galactic::GalacticSim* gs = galaxy_;
        if (!gs) return false;
        if (drag_rows_.fleet != fleet_id || drag_rows_.frame != gs->frame()) drag_rows_ = {fleet_id, gs->frame(), {}};
        for (const auto& [p, row] : drag_rows_.rows)
            if (p == planet) {
                if (row) out = *row;
                return row.has_value();
            }
        const std::optional<ui::GalacticSpecialAbility> row = drag_special_row(fleet_id, planet);
        drag_rows_.rows.emplace_back(planet, row);
        if (row) out = *row;
        return row.has_value();
    };
}

// #455 (docs/re/GALACTIC_ABILITY_ROWS.md "The row"): the g_special_ability row of an own map fleet at a planet, the fleet
// classified there (game::drag_ability_slot, ranked by Ranking_In_Category).
// - Its own planet [M: 0x3d2900 has a same-planet branch]: when the fleet is not moving, and never the raid row (a raid
//   is a move) [port] (docs/DECISIONS.md "Galactic ability rows").
// - Another planet when the move is valid: fleet_drag_route finds a path (the drag lines' request, 0x3da30; retail's
//   0x3f0010 is not read [M]).
// - Raid: the planet's owner is an enemy and the fleet passes the Raid_Force test (0x432e20; what 0x2e6020 tests is [M]).
std::optional<ui::GalacticSpecialAbility> GalacticHudFeed::drag_special_row(uint32_t fleet_id, uint32_t planet_id) const {
    const galactic::GalacticSim* gs = galaxy_;
    if (!gs) return std::nullopt;
    const galactic::FleetState* fl = game::fleet_by_id(*gs, fleet_id);
    const PlanetIndex target = planet_index(*gs, planet_id);
    const int32_t me = view_.local_player;
    if (!fl || target == kInvalidPlanet || me < 0) return std::nullopt;
    const bool home = target == fl->planet;
    if (home ? fl->moving : game::fleet_drag_route(*gs, me, fleet_id, target).empty()) return std::nullopt;
    const int32_t owner = gs->planets()[target].owner;
    const galactic::ConflictManager* cm = view_.conflicts;
    const bool raid = !home && cm && owner >= 0 && owner != me && gs->relation(me, owner) == galactic::Relation::Enemy &&
                      cm->raid_force(me, fl->contents);
    const game::DragAbilitySlot d =
        game::drag_ability_slot(*gs, fl->contents, target, [this](uint32_t t) { return type_ranking(t); }, raid);
    if (d.slot.kind < 0 || !d.slot.label || d.slot.label[0] == '\0') return std::nullopt;
    ui::GalacticSpecialAbility r;
    r.text_key = d.slot.label;
    const objects::ObjectStore& st = gs->store();
    if (st.alive(d.member))
        if (const objects::TypeIndex t = st.type(d.member); t < types_.size()) r.icon = types_[t].icon_name;
    return r;
}

void GalacticHudFeed::fill_planets(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown,
                                   std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f) {
    const bool simp_colors = view_.simplified_colors;
    const uint32_t sel_fleet = view_.selected_fleet;
    const int32_t gframe = g ? g->frame() : -1;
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
