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

// GALAXY_MAP_PRESENTATION §1.4 (0x3d15b0): the representative unit of a fleet / land force - every unit competes on max
// tactical health (Tactical_Health; a hero needs >=, a non-hero >); with the hero filter (b_filters3) on, the hero with the
// lowest Ranking_In_Category wins (GalacticHud::filter_bits fed back as view_.hero_filter).
std::string GalacticHudFeed::representative_icon(std::span<const RepUnit> units) const {
    objects::TypeIndex best = objects::kNone, hero = objects::kNone;
    float best_hp = -1.0f;
    int32_t hero_rank = 0;
    for (const RepUnit& u : units) {
        if (u.type >= types_.size() || types_[u.type].icon_name.empty()) continue;
        const auto t = static_cast<objects::TypeIndex>(u.type);
        const bool is_hero = u.named_hero || types_[t].is_hero;
        const float hp = u.tactical_health;
        if (best == objects::kNone || (is_hero ? hp >= best_hp : hp > best_hp)) {
            best = t;
            best_hp = hp;
        }
        if (is_hero) {
            const int32_t r = u.ranking;
            if (hero == objects::kNone || r < hero_rank) {
                hero = t;
                hero_rank = r;
            }
        }
    }
    const objects::TypeIndex pick = view_.hero_filter && hero != objects::kNone ? hero : best;
    return pick == objects::kNone ? std::string() : types_[pick].icon_name;
}

void GalacticHudFeed::planet_icons(const render::GalacticPanelSnapshot& snap, PlanetIndex row, ui::GalacticPlanetInfo& out,
                                   std::span<const size_t> orbit_fleets) const {
    const auto& ps = snap.planets.planets[row];
    auto icon = [this](uint32_t t) { return t < types_.size() ? types_[t].icon_name : std::string(); };
    auto is_hero = [this](uint32_t t) { return t < types_.size() && types_[t].is_hero; };
    using PI = galactic::GalacticSim::PlanetInfo;
    const int32_t me = view_.local_player;
    auto see = [&](PI what) { return ps.can_see(what); };
    const bool fleet_contents = see(PI::FleetContents);
    const bool ground_count = see(PI::NumGroundCompanies), ground_contents = see(PI::GroundCompanyContents);
    const bool num_fleets = see(PI::NumFleets), most_powerful = see(PI::MostPowerfulShip);
    auto friendly = [&](int32_t owner) { return me >= 0 && owner >= 0 && snap.diplomacy.allied(me, owner); };

    float best = -1.0f;
    objects::TypeIndex best_t = objects::kNone;
    std::map<int32_t, uint32_t> land;  // owner -> surface units (owner order)
    for (const auto& su : ps.surface) {
        if (!friendly(su.owner) && !ground_contents) {
            if (ground_count && !is_hero(su.type)) ++land[su.owner];
            continue;
        }
        if (is_hero(su.type)) {
            const int32_t fx = su.owner >= 0 ? snap.diplomacy.faction_icon(su.owner) : -1;
            out.hero_rebel = out.hero_rebel || fx == 0;
            out.hero_empire = out.hero_empire || fx == 1;
            out.hero_underworld = out.hero_underworld || fx == 3;
            out.hero_you = out.hero_you || friendly(su.owner);
            if (!friendly(su.owner) && out.enemy_hero < 0) out.enemy_hero = fx == 1 ? 1 : 0;
            continue;
        }
        ++land[su.owner];
        if (su.ai_combat_power > best || (su.ai_combat_power == best && su.type < best_t)) {
            best = su.ai_combat_power;
            best_t = static_cast<objects::TypeIndex>(su.type);
        }
    }
    if (best_t != objects::kNone) out.garrison_icon = icon(best_t);
    if (see(PI::GroundBaseLevel))
        out.label_class = ui::planet_label_class(static_cast<size_t>(ps.ground_structure_count()), hud_consts_.medium_planet_structures, hud_consts_.large_planet_structures);

    bool foreign_visible = false;
    const auto& fleets = snap.fleets.fleets;
    for (const size_t fi : orbit_fleets) {
        const auto& fl = fleets[fi];
        if (fl.owner == me || foreign_visible) continue;
        for (const auto& m : fl.members)
            if (!m.hidden) {
                foreign_visible = true;
                break;
            }
    }
    out.orbit_local = ui::galactic_orbit_local(me, ps.orbit_controller, foreign_visible);

    struct Merged {
        std::vector<RepUnit> units;
        bool all_stealth = true;
        bool raid = false;
        uint32_t fleet = 0;
    };
    auto push_stack = [&](int32_t owner, bool own, std::span<const RepUnit> live, bool all_stealth, bool raid,
                          uint32_t fleet, int32_t orbit_slot, std::string_view name = {}) {
        const bool contents = own || fleet_contents;
        ui::GalacticPlanetStack s;
        s.faction = std::max(0, snap.diplomacy.faction_icon(owner));
        s.owner_color = color(&snap, owner);
        s.units = contents ? static_cast<uint32_t>(live.size()) : 1u;
        s.count = std::clamp<uint32_t>(s.units, 1, 5);
        if (contents || most_powerful) s.icon = representative_icon(live);
        if (contents && !friendly(owner) && out.enemy_hero < 0)
            for (const RepUnit& m : live)
                if (is_hero(m.type)) {
                    out.enemy_hero = snap.diplomacy.faction_icon(owner) == 1 ? 1 : 0;
                    break;
                }
        if (friendly(owner) && !out.hero_you)
            for (const RepUnit& m : live)
                if (is_hero(m.type)) {
                    out.hero_you = true;
                    break;
                }
        s.enemy = owner != me;
        s.stealth = all_stealth;
        s.raid = !s.stealth && raid;
        s.selected = fleet != 0 && view_.selected_fleet == fleet;
        s.fleet = fleet;
        s.slot = orbit_slot;
        s.name = ui::utf8_to_utf32(name);
        out.stacks.push_back(std::move(s));
    };

    Merged slot0;
    std::vector<uint32_t> slot0_others;
    std::string_view slot0_name;
    for (const size_t fi : orbit_fleets) {
        const auto& fl = fleets[fi];
        if (fl.members.empty()) continue;
        const bool own = friendly(fl.owner);
        if (fl.owner == me && fl.slot == 0 && !fl.moving) {
            for (const auto& m : fl.members) {
                slot0.units.push_back({m.type, m.named_hero, m.tactical_health, m.ranking});
                slot0.all_stealth = slot0.all_stealth && m.hidden;
            }
            if (slot0.fleet == 0) {
                slot0.fleet = fl.id;
                slot0.raid = fl.merged_slot0_raid;
                slot0_name = displayed_object_name(fl.id, fl.name);
            } else if (fl.id != 0) {
                slot0_others.push_back(fl.id);
            }
            continue;
        }
        if (!own && !num_fleets) continue;
        if (!own && fl.all_stealth) continue;
        std::vector<RepUnit> live;
        live.reserve(fl.members.size());
        for (const auto& m : fl.members) live.push_back({m.type, m.named_hero, m.tactical_health, m.ranking});
        push_stack(fl.owner, own, live, fl.all_stealth, fl.raid, fl.id, fl.slot,
                   fl.owner == me ? displayed_object_name(fl.id, fl.name) : std::string_view{});
    }
    if (!slot0.units.empty()) {
        push_stack(me, true, slot0.units, slot0.all_stealth, slot0.raid, slot0.fleet, 0, slot0_name);
        out.stacks.back().merged_fleets = std::move(slot0_others);
        for (const uint32_t f : out.stacks.back().merged_fleets)
            out.stacks.back().selected = out.stacks.back().selected || (view_.selected_fleet == f);
    }
    for (const auto& [owner, n] : land) {
        ui::GalacticPlanetStack s;
        s.faction = std::max(0, snap.diplomacy.faction_icon(owner));
        s.owner_color = color(&snap, owner);
        s.units = n;
        s.count = std::clamp<uint32_t>(n, 1, 5);
        s.enemy = owner != me;
        s.land = true;
        if (owner == me && ps.id != 0) s.fleet = ps.id;
        if (friendly(owner) || ground_contents) {
            std::vector<RepUnit> units;
            for (const auto& su : ps.surface)
                if (su.owner == owner) units.push_back({su.type, su.named_hero, su.tactical_health, su.ranking});
            s.icon = representative_icon(units);
        }
        out.stacks.push_back(std::move(s));
    }
}

void GalacticHudFeed::planet_status(const render::GalacticPanelSnapshot& snap, PlanetIndex row, ui::GalacticPlanetInfo& out) const {
    const auto& ps = snap.planets.planets[row];
    const int32_t me = view_.local_player;
    if (ps.owner == me && row < snap.queues.planets.size()) {
        const auto& pq = snap.queues.planets[row];
        out.building = !pq.ground_queue.empty() || !pq.space_queue.empty();
    }
    const bool siphon = ps.siphon_player != galactic::kNoPlayer && snap.mode_frame < ps.siphon_until;
    out.smuggler = siphon && ps.siphon_player == me;
    out.smuggled = siphon && ps.siphon_player != me;
    out.corrupted = ps.corruption.corrupted;
    {
        if (!corruption_icons_loaded_) {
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
        const int32_t idx = out.corrupted ? static_cast<int32_t>(ps.corruption.type)
                                          : (snap.diplomacy.benefits_from_corruption(me) ? 8 : -1);
        if (idx >= 0 && static_cast<size_t>(idx) < corruption_planet_icons_.size())
            out.corruption_icon = corruption_planet_icons_[static_cast<size_t>(idx)];
    }
    if (ps.corruption.transition_active) {
        const auto pct = static_cast<int32_t>(ps.corruption.transition_fraction * 100.0f);
        const char* key = ps.corruption.removing ? "TEXT_CORRUPTION_REMOVE_PERCENT" : "TEXT_CORRUPTION_PERCENT";
        const std::u16string* t = text_.find(key);
        std::u32string line = t ? ui::utf16_to_utf32(*t) : std::u32string();
        std::u32string num;
        for (const char c : std::to_string(pct)) num.push_back(static_cast<char32_t>(c));
        size_t at = std::u32string::npos;
        for (const std::u32string_view f : {std::u32string_view(U"%d"), std::u32string_view(U"%s"), std::u32string_view(U"%i")})
            if (at == std::u32string::npos) at = line.find(f);
        if (at != std::u32string::npos) line.replace(at, 2, num);
        else line += (line.empty() ? U"" : U" ") + num + U"%";
        out.corruption_text = std::move(line);
    }
}

// ---- the planet map (GALACTIC_PLANET_MAP) -------------------------------------------------------------------
bool planet_map_allowed(const galactic::GalacticSim* g, uint32_t planet, int32_t me) {
    if (!g || !planet) return false;
    const PlanetIndex row = planet_index(*g, planet);
    if (row == kInvalidPlanet || !g->surface_accessible(row)) return false;
    return g->planets()[row].owner == me ||
           g->can_see_planet_info(me, row, galactic::GalacticSim::PlanetInfo::GroundCompanyContents);
}

bool planet_map_allowed(const render::GalacticPanelSnapshot* snap, uint32_t planet, int32_t me) {
    if (!snap || !planet) return false;
    const auto* ps = snap->planets.find_planet(planet);
    if (!ps || !ps->surface_accessible) return false;
    return ps->owner == me || ps->can_see(galactic::GalacticSim::PlanetInfo::GroundCompanyContents);
}

const game::PlanetMapMarkers& GalacticHudFeed::planet_map_markers(objects::TypeIndex planet_type) {
    auto [it, fresh] = planet_map_markers_.try_emplace(planet_type);
    if (fresh) it->second = game::load_planet_map_markers(data_, planet_type);
    return it->second;
}

void GalacticHudFeed::planet_map_feed(const render::GalacticPanelSnapshot& snap, ui::GalacticPlanetMap& m) {
    const PlanetIndex row = snap.planets.find_row(view_.selected_planet);
    if (row == kInvalidPlanet) return;
    const auto& ps = snap.planets.planets[row];
    const int32_t me = view_.local_player;
    m.foreign = ps.owner != me;
    m.planet = view_.selected_planet;
    const auto pt = ps.type < data_.types.size() ? static_cast<objects::TypeIndex>(ps.type) : objects::kNone;
    auto icon = [&](uint32_t t) { return t < types_.size() ? types_[t].icon_name : std::string(); };
    if (pt != objects::kNone && pt < data_.types.size()) {
        m.picture = ui::planet_info_map_icon(ascii_trim(data_.types.get_string(pt, "Land_Tactical_Map")));
        m.weather_icon = std::string(data_.types.get_string(pt, "Encyclopedia_Weather_Icon"));
        m.ability_icon = std::string(data_.types.get_string(pt, "Planet_Ability_Icon"));
    }
    const game::PlanetMapMarkers& mk = planet_map_markers(pt);
    std::vector<game::PlanetMapPad> pads = game::planet_map_pads(mk.markers);
    std::vector<game::PlanetMapStructure> structures;
    for (const auto& sh : ps.structures) {
        if (!sh.ground) continue;
        const auto t = static_cast<objects::TypeIndex>(sh.type);
        game::PlanetMapStructure s;
        s.object = sh.id;
        s.type = t;
        const std::string_view base = t < data_.types.size() ? ascii_trim(data_.types.get_string(t, "Base_Position")) : std::string_view{};
        s.base = ascii_iequals(base, "In_Base") ? uint8_t{1} : ascii_iequals(base, "Out_Base") ? uint8_t{2} : uint8_t{0};
        s.marker = sh.marker;
        if (t < data_.types.size()) {
            const objects::TypeIndex other =
                data_.types.resolve_name(ascii_trim(data_.types.get_string(t, "Place_Other_Type_At_Every_Specific_Marker_Position")));
            s.place_other = other != objects::kNone ? other : game::kNoMapType;
            for (const std::string_view tok : data_.types.get_list(t, "Tactical_Additional_Structure_Type"))
                if (const objects::TypeIndex x = data_.types.resolve_name(ascii_trim(tok)); x != objects::kNone) s.additional.push_back(x);
        }
        structures.push_back(std::move(s));
    }
    std::vector<game::MapMarkerSend> sends;
    game::place_map_structures(
        pads, structures,
        [this](uint32_t t) {
            return t < data_.types.size() ? data_.types.get_float(static_cast<objects::TypeIndex>(t), "Base_Shield_Radius") : 0.0f;
        },
        &sends);
    std::vector<uint32_t> units, unit_types;
    std::vector<int32_t> unit_markers;
    for (const auto& su : ps.surface)
        if (su.owner == ps.owner) {
            units.push_back(su.id);
            unit_types.push_back(su.type);
            unit_markers.push_back(su.marker);
        }
    game::place_map_units(pads, units, unit_types, unit_markers, &sends);
    auto sim_marker = [&](uint32_t object) { return snap.planets.marker_of(row, object); };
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
        q.alt = p.cls == game::MapMarkerClass::Bunker ? 0 : p.cls == game::MapMarkerClass::BuildPad ? 1 : -1;
        q.dimmed = p.dimmed;
        q.shield = mk.world_width > 0.0f ? 2.0f * p.shield_radius / mk.world_width : 0.0f;
        m.pads.push_back(std::move(q));
    }
    std::vector<const render::GalacticFleetPanelSnap::FleetEntry*> fleets;
    for (const auto& fl : snap.fleets.fleets)
        if (fl.planet == row && fl.owner == me) fleets.push_back(&fl);
    std::stable_sort(fleets.begin(), fleets.end(), [](const auto* a, const auto* b) {
        return static_cast<uint32_t>(a->slot) < static_cast<uint32_t>(b->slot);
    });
    std::vector<game::MapOrbitUnit> orbit;
    for (const auto* fl : fleets) {
        if (fl->id == 0) continue;
        for (const auto& mem : fl->members) {
            if (!mem.ground_unit) continue;
            orbit.push_back({mem.id, fl->id, mem.type});
        }
    }
    for (const game::MapOrbitStack& o : game::map_orbit_stacks(orbit)) m.orbit.push_back({o.unit, o.fleet, o.count, icon(o.type)});
    m.units = ps.surface_forces;
    m.surface_full = !ps.in_battle && m.units >= snap.economy.max_ground_forces_on_planet;
    m.unit_cap = game::kMapUnitPads;
    m.structures = ps.ground_structure_count();
    m.structure_cap = ps.ground_structure_slots;
}

GalacticHudFeed::LandArt GalacticHudFeed::fill(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown,
                                               GalacticHudView view, std::vector<ui::GalacticPlanetInfo>& planets,
                                               ui::GalacticHudFrame& f) {
    std::shared_ptr<const render::GalacticPanelSnapshot> snap;
    if (g) {
        auto built = std::make_shared<render::GalacticPanelSnapshot>();
        render::GalacticPanelCaptureContext ctx;
        ctx.local_player = view.local_player;
        ctx.simplified_colors = view.simplified_colors;
        ctx.conflicts = view.conflicts;
        ctx.object_types = &data_.types;
        ctx.type_ranking = [this](uint32_t t) { return type_ranking(t); };
        if (view.palette) {
            ctx.faction_color = [&view](int32_t owner, bool, render::GalacticRgba8& out) {
                const ui::Rgba8 c = view.palette(owner, {out.r, out.g, out.b, out.a});
                out = {c.r, c.g, c.b, c.a};
                return true;
            };
        }
        render::build_galactic_panel_snapshot(*g, ctx, *built);
        snap = std::move(built);
    }
    return fill_from_snapshot(std::move(snap), shown, std::move(view), planets, f);
}

std::u32string GalacticHudFeed::type_label(objects::TypeIndex type, std::string_view fallback) const {
    if (type != objects::kNone && type < data_.types.size())
        if (const std::string_view id = data_.types.get_string(type, "Text_ID"); !id.empty())
            if (const std::u16string* text = text_.find(id)) return ui::utf16_to_utf32(*text);
    return ui::utf8_to_utf32(fallback);
}

GalacticHudFeed::LandArt GalacticHudFeed::fill_from_snapshot(std::shared_ptr<const render::GalacticPanelSnapshot> snap,
                                                             std::span<const GalacticHudPlanet> shown, GalacticHudView view,
                                                             std::vector<ui::GalacticPlanetInfo>& planets,
                                                             ui::GalacticHudFrame& f) {
    if (view_.local_player != view.local_player) reset();
    snapshot_ = std::move(snap);
    view_ = std::move(view);
    if (snapshot_ && !view_.paused_orders.empty()) {
        if (sales_.of != snapshot_ || sales_.orders != view_.paused_orders.size())
            sales_ = {snapshot_, view_.paused_orders.size(), paused_sales(*snapshot_, data_.rules, view_.paused_orders)};
        if (sales_.after) snapshot_ = sales_.after;
    } else {
        sales_ = {};
    }
    const render::GalacticPanelSnapshot* s = snapshot_.get();
    fill_planets(s, shown, planets, f);
    std::shared_ptr<const PausedProduction> paused;
    if (s && !view_.paused_orders.empty())
        if (PausedProduction pp = paused_production(*s, data_.rules, view_.paused_orders); !pp.planets.empty())
            paused = std::make_shared<const PausedProduction>(std::move(pp));
    if (s && s->diplomacy.find_player(view_.local_player)) {
        f.credits = static_cast<int64_t>(paused ? paused->credits : s->economy.local_credits);
        f.day = s->economy.galactic_day;
        f.tech = s->economy.tech_level;
        if (paused) f.pop += paused->population;
        f.cycle_fraction = s->economy.fiscal_cycle_fraction;
        f.day_pip_flash = true;
    }
    f.organize_open = view_.zoomed && view_.selected_planet != 0;
    f.show_fleet_slots = view_.selected_fleet != 0;
    if (s) f.empty_slot_color = color(s, view_.local_player);
    f.simplified_colors = view_.simplified_colors;
    f.paused = view_.pause_requested;
    for (ui::GalacticPlanetInfo& p : planets) p.selected = p.planet == view_.selected_planet;
    f.advanced_map_open = view_.map_open;
    f.planet_map = {};
    if (f.advanced_map_open && s) planet_map_feed(*s, f.planet_map);
    providers(f, std::move(paused));
    return selected_panel(s, f);
}

GalacticHudFeed::LandArt GalacticHudFeed::selected_panel(const render::GalacticPanelSnapshot* snap, ui::GalacticHudFrame& f) {
    float land_alpha = 1.0f;
    int32_t land_art = -1;
    if (snap && view_.selected_planet != 0) {
        if (const auto* ps = snap->planets.find_planet(view_.selected_planet)) {
            using PI = galactic::GalacticSim::PlanetInfo;
            land_alpha = game::organiser_land_alpha(ps->can_see(PI::GroundCompanyContents), ps->can_see(PI::NumGroundCompanies));
            const auto pt = ps->type < data_.types.size() ? static_cast<objects::TypeIndex>(ps->type) : objects::kNone;
            const int32_t zoomed = pt < data_.types.size() ? data_.types.get(pt, objects::tags::Zoomed_Terrain_Index) : 0;
            land_art = game::organiser_land_art(zoomed, ps->destroyed);
            f.structure_slots = ps->ground_structure_slots;
            f.structures_seen = ps->can_see(PI::SpecialStructures);
            hud_structure_icons_.clear();
            hud_structure_objects_.clear();
            if (f.structures_seen) {
                for (const auto& sh : ps->structures) {
                    if (!sh.ground) continue;
                    hud_structure_icons_.push_back(sh.type < types_.size() ? types_[sh.type].icon_name : std::string());
                    hud_structure_objects_.push_back(sh.id);
                }
            }
            f.structure_icons = hud_structure_icons_;
            f.structure_objects = hud_structure_objects_;
            f.garrison_known = ps->can_see(PI::GroundCompanyContents);
            f.garrison_shown = ps->surface_accessible && (f.garrison_known || ps->can_see(PI::NumGroundCompanies));
            hud_garrison_.clear();
            if (f.garrison_shown) {
                for (const auto& su : ps->surface) {
                    if (!snap->diplomacy.allied(su.owner, ps->owner) || hud_garrison_.size() >= 10) continue;
                    ui::GalacticFleetSlot gs;
                    gs.object = su.id;
                    gs.foreign = su.owner != view_.local_player;
                    gs.selected = f.garrison_known && !gs.foreign && unit_selected(gs.object);
                    gs.icon = su.type < types_.size() ? types_[su.type].icon_name : std::string();
                    hud_garrison_.push_back(std::move(gs));
                }
            }
            f.garrison = hud_garrison_;
            f.land_tab_allowed = ps->surface_accessible;
            f.planet_destroyed = land_art == game::kOrganiserNoGround;
            f.ground_forces_unknown = ps->owner != view_.local_player && !ps->can_see(PI::GroundCompanyContents);
        }
    }
    return {land_art, land_alpha};
}

namespace {

std::optional<ui::GalacticOrganiserDrag> slot_source(const render::GalacticPanelSnapshot& snap, int32_t me, uint32_t id) {
    if (const auto* fl = snap.fleets.find_fleet(id)) {
        if (fl->moving || fl->planet == kInvalidPlanet || fl->owner != me || fl->planet >= snap.planets.planets.size())
            return std::nullopt;
        return ui::GalacticOrganiserDrag{true, fl->id, 0, snap.planets.planets[fl->planet].id, {}, fl->slot == 0};
    }
    if (const auto* fl = snap.fleets.find_fleet_containing(id)) {
        if (fl->moving || fl->planet == kInvalidPlanet || fl->owner != me || fl->planet >= snap.planets.planets.size())
            return std::nullopt;
        return ui::GalacticOrganiserDrag{true, fl->id, id, snap.planets.planets[fl->planet].id, {}, false};
    }
    for (const auto& p : snap.planets.planets)
        for (const auto& su : p.surface)
            if (su.id == id && su.owner == me)
                return ui::GalacticOrganiserDrag{false, 0, id, p.id, {}};
    return std::nullopt;
}

struct SlotRoutes {
    struct Origin {
        galactic::PathRequest path;
        std::vector<uint32_t> unit_types;
        bool all_hidden = true;
        bool mobile = false, merge = false;
    };
    std::vector<uint32_t> sources;
    std::vector<Origin> origins;
    galactic::PathScratch scratch;
    std::vector<PlanetIndex> path;

    void prepare(const render::GalacticPanelSnapshot& snap, const galactic::GalacticRules& rules, int32_t me,
                 std::span<const uint32_t> ids) {
        sources.assign(ids.begin(), ids.end());
        origins.clear();
        std::map<PlanetIndex, size_t> shared;
        for (uint32_t id : ids) {
            const auto source = slot_source(snap, me, id);
            if (!source) {
                origins.clear();
                return;
            }
            const PlanetIndex planet = snap.planets.find_row(source->planet);
            size_t i = origins.size();
            if (source->shared_slot) i = shared.try_emplace(planet, i).first->second;
            if (i == origins.size()) origins.emplace_back().path.source = planet;
            else origins[i].merge = true;
            auto& origin = origins[i];
            if (source->unit) {
                if (source->fleet) {
                    if (const auto* fl = snap.fleets.find_fleet(source->fleet))
                        for (const auto& m : fl->members)
                            if (m.id == id) {
                                origin.unit_types.push_back(m.type);
                                origin.all_hidden = origin.all_hidden && m.hidden;
                                break;
                            }
                } else if (planet < snap.planets.planets.size()) {
                    for (const auto& su : snap.planets.planets[planet].surface)
                        if (su.id == id) {
                            origin.unit_types.push_back(su.type);
                            origin.all_hidden = origin.all_hidden && su.hidden;
                            break;
                        }
                }
            } else if (const auto* fl = snap.fleets.find_fleet(id)) {
                for (const auto& m : fl->members) {
                    origin.unit_types.push_back(m.type);
                    origin.all_hidden = origin.all_hidden && m.hidden;
                }
            }
        }
        for (auto& origin : origins) {
            origin.mobile = render::galactic_can_jump(origin.unit_types, rules);
            const bool hidden = !origin.unit_types.empty() && origin.all_hidden;
            auto& request = origin.path;
            request.allow_unknown_or_neutral = request.allow_enemy_owned = request.skip_danger_check = hidden;
        }
    }

    bool reachable(const render::GalacticPanelSnapshot& snap, const galactic::GalacticRules& rules, int32_t me,
                   std::span<const uint32_t> ids, PlanetIndex target) {
        if (!std::ranges::equal(sources, ids)) prepare(snap, rules, me, ids);
        if (origins.empty()) return false;
        for (auto& origin : origins) {
            auto& request = origin.path;
            if (request.source == kInvalidPlanet) return false;
            if (origin.merge && snap.economy.local_human && !snap.advisor.story_gates.fleet_combine) return false;
            if (request.source == target) continue;
            if (!origin.mobile || snap.advisor.story_gates.has(target, galactic::StoryGates::kRestricted)) return false;
            request.destination = target;
            if (!galactic::find_fleet_path(snap.actions.graph, snap.actions.drag_player_view, request, scratch, path)) return false;
        }
        return true;
    }
};

}  // namespace

void GalacticHudFeed::providers(ui::GalacticHudFrame& f, std::shared_ptr<const PausedProduction> paused) {
    f.slot_sources.clear();
    if (view_.selection.empty() && view_.selected_fleet) view_.selection.push_back(view_.selected_fleet);
    const std::shared_ptr<const render::GalacticPanelSnapshot> snap = snapshot_;
    if (snap) {
        for (uint32_t id : view_.selection) {
            auto source = slot_source(*snap, view_.local_player, id);
            if (!source) {
                f.slot_sources.clear();
                break;
            }
            f.slot_sources.push_back(*source);
        }
    }
    f.providers.fleet_destination = [this, snap, routes = SlotRoutes{}](std::span<const uint32_t> drag, uint32_t planet) mutable {
        if (!snap) return false;
        const int32_t me = view_.local_player;
        const PlanetIndex target = snap->planets.find_row(planet);
        if (target == kInvalidPlanet || !snap->diplomacy.find_player(me)) return false;
        std::vector<uint32_t> garrison;  // #1822: a planet's id stands for the player's land units there
        if (drag.empty()) {
            drag = view_.selection;
        } else if (const auto* from = snap->planets.find_planet(drag.front())) {
            for (const auto& su : from->surface)
                if (su.owner == me) garrison.push_back(su.id);
            if (from->id == planet && snap->economy.local_human && !snap->advisor.story_gates.fleet_combine) return false;  // 0x3d5530
            drag = garrison;
        }
        return routes.reachable(*snap, data_.rules, me, drag, target);
    };
    // 0x3ec380 / 0x3d5640: a surface to land on, and troops for it. Against a defended surface every own fleet in the orbit
    // counts, as in GalacticSim's kFleetLand.
    f.providers.land_destination = [this, snap](std::span<const uint32_t> drag, uint32_t planet) {
        const auto* ps = snap ? snap->planets.find_planet(planet) : nullptr;
        if (!ps || !ps->surface_accessible || drag.empty()) return false;
        const int32_t me = view_.local_player;
        const bool allied = snap->diplomacy.allied(me, ps->owner);
        if (!allied && snap->advisor.story_gates.has(ps->row, galactic::StoryGates::kNoInvasion)) return false;
        const auto enemy = [&](const auto& o) { return snap->diplomacy.relation(me, o.owner) == galactic::Relation::Enemy; };
        const bool defended = !allied && (std::ranges::any_of(ps->surface, enemy) ||
                                          std::ranges::any_of(ps->structures, [&](const auto& s) { return s.ground && enemy(s); }));
        return std::ranges::any_of(snap->fleets.fleets, [&](const auto& fl) {
            return fl.owner == me && !fl.moving && fl.planet == ps->row && (defended || fl.id == drag.front()) &&
                   std::ranges::any_of(fl.members, [&](const auto& m) {
                       return m.ground_unit && (ps->owner == me || !data_.rules.planet_restricts(ps->type, m.type));
                   });
        });
    };
    const std::vector<ui::HudTypeInfo>* types = &types_;
    f.providers.sell_offer = [this, snap](uint32_t object) -> std::optional<ui::GalacticSellOffer> {
        const render::GalacticSaleSnap* sale = snap ? snap->find_sale(object) : nullptr;
        if (!sale) return std::nullopt;
        return ui::GalacticSellOffer{type_label(static_cast<objects::TypeIndex>(sale->type), data_.types.name(static_cast<objects::TypeIndex>(sale->type))), sale->refund, sale->in_production};
    };
    f.providers.fleets = [this, snap, types](uint32_t planet, std::vector<ui::GalacticFleet>& out) {
        if (!snap) return;
        const PlanetIndex row = snap->planets.find_row(planet);
        if (row == kInvalidPlanet) return;
        using PI = galactic::GalacticSim::PlanetInfo;
        const auto& ps = snap->planets.planets[row];
        const int32_t me = view_.local_player;
        const bool presence = ps.can_see(PI::FleetPresence);
        const bool contents = ps.can_see(PI::FleetContents);
        for (const auto& fl : snap->fleets.fleets) {
            if (fl.planet != row || fl.members.empty()) continue;
            const bool own = me >= 0 && fl.owner >= 0 && snap->diplomacy.allied(me, fl.owner);
            if (!own && !presence) continue;
            if (!own && fl.all_stealth) continue;
            ui::GalacticFleet gf;
            gf.fleet = fl.id;
            gf.slot = fl.slot;
            gf.enemy = fl.owner != me;
            gf.name = ui::utf8_to_utf32(displayed_object_name(fl.id, fl.name));
            gf.emblem = fl.emblem;
            for (const auto& m : fl.members) {
                if (!own && !contents) {
                    if (gf.units.empty()) gf.units.push_back({0u, std::string(), 1, false});
                    continue;
                }
                const auto t = static_cast<objects::TypeIndex>(m.type);
                gf.units.push_back({m.id, t < types->size() ? (*types)[t].icon_name : std::string(), 1,
                                    !gf.enemy && unit_selected(m.id), t,
                                    ui::utf8_to_utf32(displayed_object_name(m.id, m.name)), m.pathfinder,
                                    m.tactical_super_weapon});
            }
            if (gf.units.empty() || gf.fleet == 0) continue;
            gf.stealth = fl.all_stealth;
            gf.raid = !gf.stealth && fl.raid;
            out.push_back(std::move(gf));
        }
    };
    f.providers.build_options = [this, snap, types, otypes = &data_.types, paused](uint32_t planet, std::vector<ui::GalacticBuildOption>& out) {
        if (!snap) return;
        const int32_t gframe = snap->mode_frame;
        if (!paused && gal_hud_cache_.build_snap.lock().get() == snap.get() && gal_hud_cache_.build_frame == gframe &&
            gal_hud_cache_.build_player == view_.local_player && gal_hud_cache_.build_planet == planet) {
            out = gal_hud_cache_.build_options;
            return;
        }
        const PlanetIndex pi = snap->planets.find_row(planet);
        if (pi == kInvalidPlanet) return;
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
        out = galactic_build_options(*snap, pi, [types](uint32_t t) { return t < types->size() ? (*types)[t].icon_name : std::string(); });
        if (paused) apply_paused_production(*paused, *snap, data_.rules, pi, out);
        std::erase_if(out, [&meta](const ui::GalacticBuildOption& o) {
            return o.type_index >= meta.size() || !meta[o.type_index].listed;
        });
        for (ui::GalacticBuildOption& o : out) {
            const TypeBuildMeta& m = meta[o.type_index];
            o.row = m.row;
            if (m.tab_space && !m.tab_land) o.space = true;
            else if (m.tab_land && !m.tab_space) o.space = false;
        }
        std::stable_sort(out.begin(), out.end(), [](const ui::GalacticBuildOption& a, const ui::GalacticBuildOption& b) {
            if (a.structure != b.structure) return a.structure;
            return a.cost < b.cost;
        });
        if (!paused) {
            gal_hud_cache_.build_snap = snap;
            gal_hud_cache_.build_frame = gframe;
            gal_hud_cache_.build_player = view_.local_player;
            gal_hud_cache_.build_planet = planet;
            gal_hud_cache_.build_options = out;
        }
    };
    f.providers.build_queue = [this, snap, types, sel = view_.selected_planet, paused](std::vector<ui::HudQueueEntry>& out) {
        if (!snap || sel == 0) return;
        const PlanetIndex pi = snap->planets.find_row(sel);
        if (pi == kInvalidPlanet || pi >= snap->queues.planets.size()) return;
        const auto& pq_snap = snap->queues.planets[pi];
        const int32_t me = view_.local_player;
        const int32_t now = snap->mode_frame;
        if (const auto* pq = paused ? paused->at(pi) : nullptr) {
            for (const uint32_t q : {static_cast<uint32_t>(galactic::kSpaceQueue), static_cast<uint32_t>(galactic::kGroundQueue)}) {
                const auto& real_q = q == static_cast<uint32_t>(galactic::kGroundQueue) ? pq_snap.ground_queue : pq_snap.space_queue;
                for (size_t i = 0; i < (*pq)[q].size() && i <= 0xFFu; ++i) {
                    const PausedQueueEntry& pe = (*pq)[q][i];
                    if (pe.player != me || pe.type > 0xFFFFu) continue;
                    ui::HudQueueEntry e;
                    e.type_index = static_cast<uint16_t>(pe.type);
                    e.icon = pe.type < types->size() ? (*types)[pe.type].icon_name : std::string();
                    if (i == 0 && !pe.pending && pe.real_index == 0 && !real_q.empty()) {
                        const auto& b = real_q[0];
                        e.progress = b.duration > 0 ? std::clamp(static_cast<float>(now - b.start) / static_cast<float>(b.duration), 0.0f, 1.0f)
                                                    : 0.0f;
                    }
                    e.location = sel;
                    e.queue = static_cast<uint8_t>(q);
                    e.index = static_cast<uint8_t>(i);
                    e.land = q == galactic::kGroundQueue;
                    out.push_back(std::move(e));
                }
            }
            return;
        }
        for (const uint32_t q : {static_cast<uint32_t>(galactic::kSpaceQueue), static_cast<uint32_t>(galactic::kGroundQueue)}) {
            const auto& queue = q == static_cast<uint32_t>(galactic::kGroundQueue) ? pq_snap.ground_queue : pq_snap.space_queue;
            for (size_t i = 0; i < queue.size() && i <= 0xFFu; ++i) {
                const auto& b = queue[i];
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
    f.providers.drag_special_ability = [this, snap](uint32_t fleet_id, uint32_t planet, ui::GalacticSpecialAbility& out) {
        if (!snap) return false;
        if (drag_rows_.fleet != fleet_id || drag_rows_.frame != snap->mode_frame || drag_rows_.snap.lock().get() != snap.get())
            drag_rows_ = {fleet_id, snap->mode_frame, snap, {}};
        for (const auto& [p, row] : drag_rows_.rows)
            if (p == planet) {
                if (row) out = *row;
                return row.has_value();
            }
        const std::optional<ui::GalacticSpecialAbility> row = drag_special_row(*snap, fleet_id, planet);
        drag_rows_.rows.emplace_back(planet, row);
        if (row) out = *row;
        return row.has_value();
    };
}

std::optional<ui::GalacticSpecialAbility> GalacticHudFeed::drag_special_row(const render::GalacticPanelSnapshot& snap,
                                                                            uint32_t fleet_id, uint32_t planet_id) const {
    const auto* fl = snap.fleets.find_fleet(fleet_id);
    const PlanetIndex target = snap.planets.find_row(planet_id);
    const int32_t me = view_.local_player;
    if (!fl || target == kInvalidPlanet || me < 0) return std::nullopt;
    const bool home = target == fl->planet;
    if (home ? fl->moving : render::galactic_panel_drag_route(snap, fleet_id, target).empty()) return std::nullopt;
    const auto& tp = snap.planets.planets[target];
    const bool raid = !home && tp.owner >= 0 && tp.owner != me &&
                      snap.diplomacy.relation(me, tp.owner) == galactic::Relation::Enemy && fl->raid;
    if (fl->members.empty()) return std::nullopt;
    const render::GalacticFleetPanelSnap::MemberEntry* best_m = &fl->members.front();
    int32_t best_r = best_m->ranking;
    for (size_t i = 1; i < fl->members.size(); ++i) {
        if (fl->members[i].ranking < best_r) {
            best_m = &fl->members[i];
            best_r = best_m->ranking;
        }
    }
    galactic::ActivatedAbilitySlot member_slot;
    member_slot.kind = best_m->activated_ability_kind;
    member_slot.label = best_m->activated_ability_label.empty() ? nullptr : best_m->activated_ability_label.c_str();
    const galactic::ActivatedAbilitySlot slot =
        game::drag_row_slot(member_slot, fl->members.size(), tp.no_abilities_gate, raid);
    if (slot.kind < 0 || !slot.label || slot.label[0] == '\0') return std::nullopt;
    ui::GalacticSpecialAbility r;
    r.text_key = slot.label;
    if (best_m->type < types_.size()) r.icon = types_[best_m->type].icon_name;
    return r;
}

void GalacticHudFeed::fill_planets(const render::GalacticPanelSnapshot* snap, std::span<const GalacticHudPlanet> shown,
                                   std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f) {
    const bool simp_colors = view_.simplified_colors;
    const uint32_t sel_fleet = view_.selected_fleet;
    const int32_t gframe = snap ? snap->mode_frame : -1;
    const int32_t me = view_.local_player;
    const size_t snap_n = shown.size();
    const bool cache_hit = snap && gal_hud_cache_.snap.lock().get() == snap && gal_hud_cache_.frame == gframe &&
                           gal_hud_cache_.local_player == me && gal_hud_cache_.selected_fleet == sel_fleet &&
                           gal_hud_cache_.snap_planets == snap_n && gal_hud_cache_.hero_filter == view_.hero_filter &&
                           gal_hud_cache_.simplified_colors == simp_colors;
    if (cache_hit) {
        planets = gal_hud_cache_.planets;
    } else {
        planets.clear();
        planets.reserve(snap_n);
        std::vector<std::vector<size_t>> fleets_by_planet;
        if (snap) {
            fleets_by_planet.resize(snap->planets.planets.size());
            for (size_t fi = 0; fi < snap->fleets.fleets.size(); ++fi) {
                const auto& fl = snap->fleets.fleets[fi];
                if (fl.planet < fleets_by_planet.size()) fleets_by_planet[fl.planet].push_back(fi);
            }
        }
        for (const GalacticHudPlanet& p : shown) {
            ui::GalacticPlanetInfo i;
            i.planet = static_cast<uint32_t>(p.id);
            i.position = {p.position.x, p.position.y, p.position.z};
            i.radius = p.radius;
            const auto* ps = snap && p.row < snap->planets.planets.size() ? &snap->planets.planets[p.row] : nullptr;
            const std::string_view row = ps ? std::string_view(ps->row_name) : std::string_view{};
            i.name = type_label(p.type, row);
            i.owner_color = p.color;
            if (snap && ps) {
                const int32_t own = ps->owner;
                const int32_t fx = own >= 0 ? snap->diplomacy.faction_icon(own) : -1;
                i.owner_color = color(snap, ps->map_owner, i.owner_color);
                static constexpr int32_t kAllegiance[] = {0, 1, 3, 2, 4};
                if (const auto* pe = snap->diplomacy.find_player(own); fx >= 0 && pe && !pe->neutral)
                    i.allegiance = kAllegiance[fx];
            }
            i.fogged = p.fogged;
            if (snap && ps) planet_icons(*snap, p.row, i, fleets_by_planet[p.row]);
            i.political_control = p.control;
            i.space_level = p.starbase_level > 0 ? p.starbase_level : -1;
            i.ground_level = p.ground_level > 0 ? p.ground_level : -1;
            if (ps) {
                i.space_max = ps->space_max;
                i.ground_max = ps->ground_max;
            }
            i.conflict = p.conflict;
            if (p.type != objects::kNone && p.type < data_.types.size()) {
                i.weather_icon = std::string(data_.types.get_string(p.type, "Encyclopedia_Weather_Icon"));
                i.ability_icon = std::string(data_.types.get_string(p.type, "Planet_Ability_Icon"));
            }
            if (snap && ps) {
                planet_status(*snap, p.row, i);
                using PI = galactic::GalacticSim::PlanetInfo;
                i.starbase_info = ps->can_see(PI::StarbaseLevel);
                i.groundbase_info = ps->can_see(PI::GroundBaseLevel);
                if (!i.starbase_info) i.space_level = -1;
                if (!i.groundbase_info) i.ground_level = -1;
                if (!ps->can_see(PI::PoliticalControl)) i.political_control = -1.0f;
                i.credits = ps->destroyed ? ps->income.destroyed_credit_value : ps->income.base_value;
                if (!i.fogged && ps->can_see(PI::CreditIncome)) {
                    i.income = ps->income.net_preview;
                    i.credits = static_cast<int32_t>(std::max<int64_t>(0, i.income));
                }
            }
            planets.push_back(std::move(i));
        }
        if (snap) {
            gal_hud_cache_.snap = snapshot_;
            gal_hud_cache_.frame = gframe;
            gal_hud_cache_.local_player = me;
            gal_hud_cache_.selected_fleet = sel_fleet;
            gal_hud_cache_.snap_planets = snap_n;
            gal_hud_cache_.hero_filter = view_.hero_filter;
            gal_hud_cache_.simplified_colors = simp_colors;
            gal_hud_cache_.planets = planets;
            gal_hud_cache_.pop = snap->economy.pop_used;
            gal_hud_cache_.pop_cap = snap->economy.pop_cap;
            gal_hud_cache_.income = snap->economy.net_income_preview;
        }
    }
    f.planets = planets;
    if (snap) {
        f.pop = gal_hud_cache_.pop;
        f.pop_cap = gal_hud_cache_.pop_cap;
        f.income = gal_hud_cache_.income;
    }
}

}  // namespace alamo::game
