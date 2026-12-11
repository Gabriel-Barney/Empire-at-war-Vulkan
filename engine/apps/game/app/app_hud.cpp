// alamo_game App: galactic / tactical HUD frame building (split from game_main.cpp).
#include "game_app.hpp"

#include <array>

#include "alamo/assets/texture.hpp"

namespace alamo_game_app {

// ------------------------------------------------------------------------------------------------ HUD frames
// #725 (0x2fc7a0 [H]): the advisor movie's offset from its command-bar bone.
ui::Vec2f App::advisor_offset() const {
    const auto v = data_.db.constants().get("CB_Movie_Offset");  // ledger: consumes GameConstants.CB_Movie_Offset
    const int* cb = advisor_movie_.commandbar_offset();
    return ui::advisor_movie_offset(v ? *v : std::string_view(), cb[0], cb[1]);
}

std::string_view App::displayed_object_name(const galactic::GalacticSim& g, objects::ObjectHandle object) const {
    if (g.store().alive(object))
        if (auto pending = pending_renames_.find(static_cast<uint32_t>(g.store().id(object))); pending != pending_renames_.end())
            return pending->second.name;
    return g.object_name(object);
}

// g_planet_fleet faction-emblem index of `player` (game::galactic_faction_emblem, #1243: 0x3d18f0 by the GameConstants
// side names); -1 = no player.
int32_t App::galactic_faction_icon(const galactic::GalacticSim& g, int32_t player) const {
    if (player < 0 || static_cast<size_t>(player) >= g.players().size()) return -1;
    const uint32_t fi = g.players()[static_cast<size_t>(player)].faction;
    if (fi >= g.rules().factions.size()) return -1;
    return galactic_faction_emblem(g.rules().factions[fi].name, g.rules().constants);
}

// the owner faction's colour from the Factions.xml table (render::load_faction_colors), not a guess: text = true
// -> <Display_Font_Color> (planet labels / Planet Info name: GALACTIC_DIALOGS §9.2 [H] reads faction +0xb8..+0xc4;
// that the map labels use it too is [M]), else <Color> (pancake secondary colour, ring / selection tint). An unowned
// planet or a player of the Neutral faction takes the Neutral faction's entry; `fallback` when the table has none.
ui::Rgba8 App::faction_rgba(const galactic::GalacticSim& g, int32_t player, bool text, ui::Rgba8 fallback) const {
    const galactic::GalacticRules& rules = g.rules();
    uint32_t fi = rules.neutral_faction();
    if (player >= 0 && static_cast<size_t>(player) < g.players().size()) fi = g.players()[static_cast<size_t>(player)].faction;
    if (fi >= rules.factions.size()) return fallback;
    materials::float4 c;
    const std::string_view name = rules.factions[fi].name;
    if (!(text ? render::faction_text_color(faction_colors_, name, c) : render::faction_map_color(faction_colors_, name, c))) return fallback;
    if (!text && player >= 0) {  // #468: <Color> goes through the 0x33e340 lookup; Display_Font_Color does not
        const auto simple = render::simplified_owner_colors(g, local_player(), simplified_colors());
        if (static_cast<size_t>(player) < simple.size() && simple[static_cast<size_t>(player)]) c = *simple[static_cast<size_t>(player)];
    }
    auto to8 = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return {to8(c.x), to8(c.y), to8(c.z), 255};
}

bool App::space_reinforce_overlay_now() const {
    return ui::space_reinforce_overlay_shown(hud_consts_.space_reinforce_feedback_only_while_dragging,
                                             ui_.tactical_hud.reinforce_list_open(), targeting_.picks().is(game::WorldPick::Reinforcement));
}

bool App::simplified_colors_now() const {
    if (!session_ || local_player() < 0) return false;  // 0x33e340 [H]: only with a local player
    if (gameplay_.simplified_colors) return true;
#ifdef ALAMO_SIM_HAVE_STORY
    if (const sim::StorySession* story = session_->host().story()) {  // local_player+0x3c0 (SET_TUTORIAL_PLAYER 0x456970) [H]
            const std::vector<int32_t>& marked = story->tutorial().marked_players;
            return std::find(marked.begin(), marked.end(), local_player()) != marked.end();
        }
#endif
    return false;
}

// #468: the galactic palette / routes, and (outside skirmish, retail's MP-colour mode keeps the lobby colours [M]) the
// battle's team colours. The battle's owners are the galaxy's player ids [M]; without a galaxy the palette stays.
void App::sync_simplified_colors() {
    if (!session_) return;
    const render::SimplifiedColors sc = simplified_colors();
    const galactic::GalacticSim* g = session_->galaxy();
    if (g && gview_.attached()) gview_.set_simplified_colors(*g, sc);
    if (!bview_.active()) {
        battle_simplified_.reset();
        return;
    }
    const bool campaign = g && session_->spec().kind != SessionKind::Skirmish;
    const bool on = sc.on && campaign;
    if (battle_simplified_ == on) return;  // rebuilt only when the flag changes (or on battle start)
    battle_simplified_ = on;
    // #1537: campaign tactical battles take Factions.xml <Color> (or #468 Player_Color / Enemy_Color when simplified);
    // skirmish keeps the lobby's MP_Color_* palette.
    bview_.set_owner_display_colors(campaign ? render::battle_owner_display_colors(*g, faction_colors_, local_player(), sc)
                                             : std::vector<std::optional<materials::float4>>{});
}

// Planet overlay icons (ui pass 2): the strongest garrison unit (AI combat power, then type index), the heroes at the
// planet (surface and orbit), and one stack per fleet (count = members, 1..5) plus one land-force stack per owner.
// GALAXY_MAP_PRESENTATION §1.4 (0x3d15b0): the representative unit of a fleet / land force - every unit competes on max
// tactical health (Tactical_Health; a hero needs >=, a non-hero >); with the hero filter (b_filters3) on, the hero with the
// lowest Ranking_In_Category wins (GalacticHud::filter_bits fed back as hero_filter_); transports'
// cargo is already in the fleet contents.
std::string App::representative_icon(std::span<const objects::ObjectHandle> units, bool hero_filter) const {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return {};
    const objects::ObjectStore& st = g->store();
    objects::TypeIndex best = objects::kNone, hero = objects::kNone;
    float best_hp = -1.0f;
    int32_t hero_rank = 0;
    for (const objects::ObjectHandle h : units) {
        if (!st.alive(h)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t >= ui_.hud_types.size() || ui_.hud_types[t].icon_name.empty()) continue;
        const bool is_hero = is_named_hero(*g, static_cast<uint32_t>(t)) || ui_.hud_types[t].is_hero;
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
    return pick == objects::kNone ? std::string() : ui_.hud_types[pick].icon_name;
}

void App::planet_icons(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out, uint32_t vis_mask,
                       std::span<const uint32_t> orbit_fleets) const {
    const objects::ObjectStore& st = g.store();
    const galactic::PlanetState& ps = g.planets()[row];
    auto icon = [this](objects::TypeIndex t) { return type_icon(t); };
    auto is_hero = [this](objects::TypeIndex t) { return t < ui_.hud_types.size() && ui_.hud_types[t].is_hero; };
    // GRC 2 / REMAINING_GAPS §6.3 (can_see_planet_info for the local player): other players' forces show only as far as
    // the planet's visibility allows - fleet stacks with FleetPresence (one stack per owner unless NumFleets), their
    // size and heroes with FleetContents, the stack's representative icon with FleetContents or MostPowerfulShip, land
    // stacks with NumGroundCompanies, the garrison icon and land heroes with GroundCompanyContents. Own and allied
    // objects are always shown [port]. [port: Minor/MajorStealthHeroes not applied - which heroes are minor or major
    // stealth heroes is not traced (STRATEGIC_GAPS); an all-stealthed enemy fleet stays hidden as before.]
    using PI = galactic::GalacticSim::PlanetInfo;
    const int32_t me = local_player();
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
    const galactic::ConflictManager* cm = session_ && session_->battles() ? &session_->battles()->conflicts() : nullptr;
    struct Merged { std::vector<objects::ObjectHandle> live; bool all_stealth = true; uint32_t fleet = 0; };
    auto push_stack = [&](int32_t owner, bool own, const std::vector<objects::ObjectHandle>& live, bool all_stealth, uint32_t fleet,
                          int32_t orbit_slot, std::string_view name = {}) {
        const bool contents = own || fleet_contents;
        ui::GalacticPlanetStack s;
        s.faction = std::max(0, galactic_faction_icon(g, owner));
        s.owner_color = faction_rgba(g, owner, false, ui::Rgba8{});  // §1.4 secondary colour (white when the table has none)
        s.units = contents ? static_cast<uint32_t>(live.size()) : 1u;
        s.count = std::clamp<uint32_t>(s.units, 1, 5);
        if (contents || most_powerful) s.icon = representative_icon(live, hero_filter_);  // b_filters3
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
        s.selected = fleet != 0 && !orders_.selection().empty() && orders_.selection().front() == fleet;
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
            out.stacks.back().selected = out.stacks.back().selected || (!orders_.selection().empty() && orders_.selection().front() == f);
    }
    for (const auto& [owner, n] : land) {
        ui::GalacticPlanetStack s;
        s.faction = std::max(0, galactic_faction_icon(g, owner));
        s.owner_color = faction_rgba(g, owner, false, ui::Rgba8{});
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
            s.icon = representative_icon(units, hero_filter_);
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
bool App::local_benefits_from_corruption(const galactic::GalacticSim& g) const {
    const int32_t me = local_player();
    if (me < 0 || static_cast<size_t>(me) >= g.players().size()) return false;
    const uint32_t fx = g.players()[static_cast<size_t>(me)].faction;
    return fx < g.rules().factions.size() && g.rules().factions[fx].benefits_from_corruption;
}

// ---- the planet map (GALACTIC_PLANET_MAP) -------------------------------------------------------------------
// §1.1: a selected planet in galactic mode with an accessible surface; for a planet the local player does not own, ground
// the local player may see (GroundCompanyContents: the corruption bypass, the Planet_Groundbase_Stealth gate, the
// visibility bit) - then `foreign` is set.
bool App::planet_map_allowed(bool& foreign) const {
    foreign = false;
    const galactic::GalacticSim* g = galaxy();
    if (!g || screen() != Screen::Galactic || selected_planet_ == 0) return false;
    const PlanetIndex row = planet_index(*g, selected_planet_);
    if (row == kInvalidPlanet || !g->surface_accessible(row)) return false;
    const int32_t me = local_player();
    if (g->planets()[row].owner == me) return true;
    using PI = galactic::GalacticSim::PlanetInfo;
    if (!g->can_see_planet_info(me, row, PI::GroundCompanyContents)) return false;
    foreign = true;
    return true;
}

void App::set_planet_map(bool open) {
    bool foreign = false;
    // §1.1 condition 2: no FoC ability dialog (corruption, sabotage, black market / slice, hack) open. A refused open does
    // nothing (no sound, no text).
    const bool dialog = corruption_.open() || sabotage_.open() || market_.open() || hack_.open() || info_.slice_open();
    if (open && (planet_map_open_ || dialog || !gview_.camera().zoomed() || !planet_map_allowed(foreign))) return;
    planet_map_open_ = open;
    planet_map_planet_ = open ? selected_planet_ : 0u;
    map_marker_sent_.clear();
}

const game::PlanetMapMarkers& App::planet_map_markers(objects::TypeIndex planet_type) {
    auto [it, fresh] = planet_map_markers_.try_emplace(planet_type);
    if (fresh) it->second = game::load_planet_map_markers(data_, planet_type);
    return it->second;
}

void App::planet_map_feed(ui::GalacticPlanetMap& m) {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return;
    const PlanetIndex row = planet_index(*g, selected_planet_);
    if (row == kInvalidPlanet) return;
    const galactic::PlanetState& ps = g->planets()[row];
    const objects::ObjectStore& st = g->store();
    const int32_t me = local_player();
    planet_map_allowed(m.foreign);
    m.planet = selected_planet_;
    const auto pt = static_cast<objects::TypeIndex>(ps.type);
    auto icon = [&](uint32_t t) { return t < ui_.hud_types.size() ? ui_.hud_types[t].icon_name : std::string(); };
    if (pt != objects::kNone && pt < data_.types.size()) {  // §3.1 picture, §1.2 step 6 icons
        m.picture = ui::planet_info_map_icon(ascii_trim(data_.types.get_string(pt, "Land_Tactical_Map")));
        m.weather_icon = std::string(data_.types.get_string(pt, "Encyclopedia_Weather_Icon"));
        m.ability_icon = std::string(data_.types.get_string(pt, "Planet_Ability_Icon"));
    }
    m.images = &hud_images_;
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
        const auto it = map_marker_sent_.find(e.object);
        if (it != map_marker_sent_.end() && it->second.sent == e.marker) continue;
        map_marker_sent_[e.object] = {e.marker, sim_marker(e.object)};
        submit(commands::ev::set_marker_id(e.object, e.marker), false);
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

void App::planet_status(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out) const {
    const galactic::PlanetState& ps = g.planets()[row];
    const int32_t me = local_player();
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
        const int32_t idx = out.corrupted ? static_cast<int32_t>(ps.corruption) : (local_benefits_from_corruption(g) ? 8 : -1);
        if (idx >= 0 && static_cast<size_t>(idx) < corruption_planet_icons_.size()) out.corruption_icon = corruption_planet_icons_[static_cast<size_t>(idx)];
    }
    if (g.corruption_transition_active(row)) {
        const auto pct = static_cast<int32_t>(g.corruption_transition_fraction(row) * 100.0f);
        const char* key = ps.corruption_removing ? "TEXT_CORRUPTION_REMOVE_PERCENT" : "TEXT_CORRUPTION_PERCENT";
        const std::u16string* t = ui_.text.find(key);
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

// GALACTIC_DIALOGS §9.2: IDD_PLANET_INFO from the planet TYPE (static XML text); no live sim state and no
// REMAINING_GAPS §6.3 gating (the original shows the same dialog for enemy, fogged or stealthed planets). Only the name
// colour reveals the owner: the owner faction's Factions.xml <Display_Font_Color>, white when unowned or neutral.
// IDC_PLANET_ICON = the planet type's portrait (render::PlanetPortraits, "planet_portrait:<type>"); planet_overlay "" =
// load_overlay.tga.
ui::PlanetInfoData App::planet_info_data(const galactic::GalacticSim& g, PlanetIndex row) const {
    ui::PlanetInfoData d;
    if (row >= g.planets().size()) return d;
    const galactic::PlanetState& ps = g.planets()[row];
    planet_type_info(d, ps.type < data_.types.size() ? static_cast<objects::TypeIndex>(ps.type) : objects::kNone);
    if (d.name.empty() && row < g.map().planets.name.size()) d.name = ui::utf8_to_utf32(g.map().planets.name[row]);
    const int32_t own = ps.owner;
    if (own >= 0 && static_cast<size_t>(own) < g.players().size()) {
        const uint32_t fx = g.players()[static_cast<size_t>(own)].faction;
        if (fx < g.rules().factions.size() && fx != g.rules().neutral_faction()) {
            // <Display_Font_Color> (faction +0xb8..+0xc4, GALACTIC_DIALOGS §9.2 [H]), was <Color>.
            d.name_color = faction_rgba(g, own, true, d.name_color);
        }
    }
    return d;
}

// The static text and icons of a planet type (GALACTIC_DIALOGS §9.2): IDD_PLANET_INFO and the battle load screens.
void App::planet_type_info(ui::PlanetInfoData& d, objects::TypeIndex t) const {
    const bool typed = t != objects::kNone && t < data_.types.size();
    auto field = [&](std::string_view tag) {
        std::string_view v = typed ? data_.types.get_string(t, tag) : std::string_view{};
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) v.remove_prefix(1);
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) v.remove_suffix(1);
        return v;
    };
    auto text = [&](std::string_view tag) {
        const std::string_view id = field(tag);
        if (id.empty()) return std::u32string();
        const std::u16string* txt = ui_.text.find(id);
        // MasterTextFile "\n" escapes break the line, as in the paragraph lists (Thrawn's Revenge's
        // "Native: Ishi Tib\n300 Million" population line) [port: decoded at display, gui_unescape].
        return txt ? ui::gui_unescape(ui::utf16_to_utf32(*txt)) : ui::utf8_to_utf32(id);
    };
    d.name = text("Text_ID");
    if (std::u32string v = text("Describe_Tactical"); !v.empty()) d.tactical.push_back(std::move(v));
    if (std::u32string v = text("Describe_Advantage"); !v.empty()) d.advantages.push_back(std::move(v));
    if (std::u32string v = text("Describe_History"); !v.empty()) d.history.push_back(std::move(v));
    if (typed && t < data_.rules.types.size()) d.planet_icon = render::planet_portrait_name(data_.rules.types[t].name);
    d.natives = text("Describe_Population");
    // #726 (0x8f6c0 load screen, 0xd3eb0 planet info [H]): set on IDC_STATIC_WILDLIFE, which the shipped GUIDIALOGS.RC
    // does not have, so only a mod dialog that adds the control shows it.
    // ledger: consumes GameObjectType.Describe_Wildlife
    d.wildlife = text("Describe_Wildlife");
    d.terrain = text("Describe_Terrain");
    d.weather = text("Describe_Weather");
    d.weather_icon = ui::planet_info_weather_icon(field("Encyclopedia_Weather_Icon"));
    d.native_icon = std::string(field("Native_Icon_Name"));
    // IDC_MAP_ICON: Land_Tactical_Map .ted -> .dds, switched off when the texture does not resolve (the Art/Textures
    // folder is among the lookup candidates, assets::texture_candidates).
    if (const std::string map = ui::planet_info_map_icon(field("Land_Tactical_Map")); !map.empty())
        for (const std::string& c : assets::texture_candidates(map))
            if (data_.files->exists(c)) {
                d.map_icon = map;
                break;
            }
}

// QA U1: the place a battle is fought at, localized; a skirmish map's planet type (_MP_SPACE_KUAT -> Kuat). "" when
// unknown: never the map file name.
std::u32string App::battle_place_name(PlanetIndex planet) const {
    if (!session_) return {};
    if (session_->spec().kind == SessionKind::Skirmish) {
        const uint32_t t = data_.rules.find_type(game::skirmish_map_planet_type(data_.rules, session_->spec().skirmish_map, session_->skirmish_map_planet()));
        return t != galactic::kNoIndex && t < data_.types.size() ? type_label(data_, ui_.text, static_cast<objects::TypeIndex>(t)) : std::u32string();
    }
    const galactic::GalacticSim* g = session_->galaxy();
    return g && planet < g->planets().size() ? planet_label(data_, ui_.text, *g, planet) : std::u32string();
}

// #1250 (GALACTIC conflict state 1 -> 2 -> 3, 0x2be640 [H]): after the Fight answer the galactic camera dollies to the
// conflict planet (GalacticCameraController::start_battle_dolly: GMC_Battle_Zoom_Time of wall time, the fade to black
// from GMC_Battle_Fade_Time before its end) and the battle starts when it ends. The conflict waits for it: the sim is
// held (SimHold::BattleZoom), then the load screen opens as before. [port] A planet not drawn (no pick sphere) skips it.
bool App::start_battle_dolly(PlanetIndex planet, bool space) {
    const galactic::GalacticSim* g = session_ ? session_->galaxy() : nullptr;
    if (!g || planet >= g->planets().size() || screen() != Screen::Galactic) return false;
    const auto id = static_cast<uint32_t>(g->store().id(g->planets()[planet].object));
    for (const ui::PickSphere& s : gview_.pick_items())
        if (s.kind == ui::PickKind::Planet && s.id == id) {
            gview_.camera().start_battle_dolly(s.center);
            battle_dolly_ = true;
            dolly_planet_ = planet;
            dolly_space_ = space;
            std::printf("battle dolly: to planet %u\n", planet);
            battle_dolly_step();  // a look-at already on the planet ends it at once
            return true;
        }
    return false;
}
void App::battle_dolly_step() {
    if (!battle_dolly_ || !gview_.camera().battle_dolly_done()) return;
    const PlanetIndex planet = dolly_planet_;
    const bool space = dolly_space_;
    end_battle_dolly();
    open_battle_load(planet, space);
}
void App::end_battle_dolly() {
    battle_dolly_ = false;
    dolly_planet_ = kInvalidPlanet;
    gview_.camera().end_battle_dolly();
}

// QA t16 (legacy docs/re/UI.md §5.1 step 1, §5.2): fills the load dialog from the planet type's text, as IDD_PLANET_INFO (GALACTIC_DIALOGS
// §9.2) [inferred: the same fields; the fill function of the load dialog is not traced field by field]. The sim
// is held until it has been presented (end_load_intro_frame); no load moved off this thread.
bool App::open_battle_load(PlanetIndex planet, bool space, bool mission) {
    if (ui_.load.is_open()) return true;
    if (!session_) return false;
    const bool skirmish = session_->spec().kind == SessionKind::Skirmish;
    ui::PlanetInfoData d;
    bool place = true;
    if (skirmish) {
        const uint32_t t = data_.rules.find_type(game::skirmish_map_planet_type(data_.rules, session_->spec().skirmish_map, session_->skirmish_map_planet()));
        if (t != galactic::kNoIndex) planet_type_info(d, static_cast<objects::TypeIndex>(t));
        place = t != galactic::kNoIndex;
    } else if (const galactic::GalacticSim* g = session_->galaxy()) {
        d = planet_info_data(*g, planet);
        // The displayed planet type's portrait (render::PlanetPortraits) as the planet icon.
        if (planet < g->planets().size())
            if (const uint32_t pt = display_planet_type(*g, planet); pt < g->rules().types.size())
                d.planet_icon = render::planet_portrait_name(g->rules().types[pt].name);
    }
    // legacy docs/re/UI.md §5.1 step 1: the land or space picture by battle kind; IDD_PLANET_INFO's land map on a space battle would show
    // the wrong place [inferred: Space_Tactical_Map, hidden when its .dds does not exist].
    if (space) {
        d.map_icon.clear();
        objects::TypeIndex t = objects::kNone;
        if (skirmish) {
            const uint32_t st = data_.rules.find_type(game::skirmish_map_planet_type(data_.rules, session_->spec().skirmish_map, session_->skirmish_map_planet()));
            if (st != galactic::kNoIndex) t = static_cast<objects::TypeIndex>(st);
        } else if (const galactic::GalacticSim* g = session_->galaxy(); g && planet < g->planets().size()) {
            t = static_cast<objects::TypeIndex>(g->planets()[planet].type);
        }
        if (t != objects::kNone && t < data_.types.size())
            if (const std::string map = ui::planet_info_map_icon(data_.types.get_string(t, "Space_Tactical_Map")); !map.empty())
                for (const std::string& c : assets::texture_candidates(map))
                    if (data_.files->exists(c)) {
                        d.map_icon = map;
                        break;
                    }
    }
    // #1040 (the fill 0x8f6c0 [H]): a battle with a map name (a skirmish) shows the map's own picture, its file name with
    // the extension .dds, hidden when that texture does not exist (no planet-field fallback), and no IDC_LIST_TACTICAL /
    // IDC_LIST_ADVANTAGE: those lists are filled only without a map name (a galactic battle).
    if (skirmish) {
        d.tactical.clear();
        d.advantages.clear();
        d.map_icon.clear();
        if (const std::string map = game::battle_load_map_icon(session_->spec().skirmish_map); !map.empty())
            for (const std::string& c : assets::texture_candidates(map))
                if (data_.files->exists(c)) {
                    d.map_icon = map;
                    break;
                }
    }
    ui::LoadScreenInfo info;
    info.planet_name = battle_place_name(planet);
    // #1040 (0x8f6c0 [H]): outside a mission the title is "%s %s" of TEXT_PREPARE_FOR_LAND_BATTLE / _SPACE_BATTLE ("Land
    // Battle at") and the planet's name, by the battle's mode (skirmishes included).
    if (!mission)
        if (const std::u16string* s = ui_.text.find(space ? "TEXT_PREPARE_FOR_SPACE_BATTLE" : "TEXT_PREPARE_FOR_LAND_BATTLE"))
            info.title_prefix = ui::utf16_to_utf32(*s);
    // #1149 (0x8f6c0 [H]): a galactic battle's title takes the planet owner's faction <Display_Font_Color> (the Neutral
    // faction's too, unlike Planet Info); a skirmish has no battle planet there and stays white.
    if (!skirmish)
        if (const galactic::GalacticSim* g = session_->galaxy(); g && planet < g->planets().size())
            if (const int32_t own = g->planets()[planet].owner; own >= 0 && static_cast<size_t>(own) < g->players().size())
                info.title_color = faction_rgba(*g, own, true, info.title_color);
    info.tactical = std::move(d.tactical);
    info.advantages = std::move(d.advantages);
    info.history = std::move(d.history);
    info.terrain = std::move(d.terrain);
    info.weather = std::move(d.weather);
    info.natives = std::move(d.natives);
    info.wildlife = std::move(d.wildlife);
    info.planet_icon = std::move(d.planet_icon);
    info.weather_icon = std::move(d.weather_icon);
    info.map_icon = std::move(d.map_icon);
    info.native_icon = std::move(d.native_icon);
    info.place = place;  // 0x8f6c0: no battle planet, no fill (the rc's text stays; TR's map-only skirmishes)
    info.begin_button = !session_->spec().attract;  // OI host: the attract demo starts as soon as it is loaded
    const ui::LoadScreenKind kind = ui::battle_load_screen(mission, skirmish, space);  // legacy docs/re/UI.md §5.1 "Which dialog"
    screens_.close_planet_info();  // GALACTIC_DIALOGS §9.4: IDD_PLANET_INFO never survives into a battle
    ui_.load.set_progress_source([this] { return bview_.active() ? bview_.load_progress() : 0.0f; });
    if (!ui_.load.open(ui_.gui, kind, info)) return false;
    audio_.music(MusicScene::LoadScreen, local_faction());
    load_intro_frames_ = kLoadIntroMaxFrames;
    load_intro_shown_ = 0;
    load_open_tick_ = session_->host().frame();
    return true;
}

// After each presented frame: the hold ends once the dialog has been drawn complete (its textures and the planet portrait
// are uploaded over the first frames) or after kLoadIntroMaxFrames. Also: a Fight answer that never became a battle (the
// conflict was dropped or auto-resolved instead) closes the load screen again.
void App::end_load_intro_frame() {
    if (load_intro_frames_ > 0) {
        ++load_intro_shown_;
        bool pending = load_intro_shown_ < 2;
        for (const ui::GuiImagePages::Entry& e : ui_.pages.entries()) pending = pending || (e.width == 0 && !e.failed);
        load_intro_frames_ = pending ? load_intro_frames_ - 1 : 0;
        if (load_intro_frames_ == 0) std::printf("load screen: %u frames presented before the blocking load\n", load_intro_shown_);
        return;
    }
    if (screen() == Screen::Galactic && ui_.load.is_open() && session_ && !session_->in_battle() &&
        session_->host().frame() > load_open_tick_ + kLoadIntroMaxTicks) {
        ui_.load.close();
        audio_.music(MusicScene::Galactic, local_faction());
    }
}

void App::build_galactic_hud(ui::GalacticHudFrame& f, std::vector<ui::GalacticPlanetInfo>& planets) {
    const uint32_t w = targets_.width, h = targets_.height;
    const galactic::GalacticSim* g = galaxy();
    // Presentation reads only: the visibility / production holder scans run once per player for the whole HUD build.
    std::optional<galactic::GalacticSim::QueryScan> scan;
    if (g) scan.emplace(*g);
    f.view = ui::make_view(gview_.camera_params(w, h), w, h);
    f.objectives_open = story_present_.objectives_shown();  // ENABLE_OBJECTIVE_DISPLAY
    const bool simp_colors = simplified_colors_now();
    const uint32_t sel_fleet = !orders_.selection().empty() ? orders_.selection().front() : 0u;
    const uint64_t gframe = g ? g->frame() : UINT64_MAX;
    const int32_t me = local_player();
    const size_t snap_n = gview_.frame().planets.size();
    const bool cache_hit = g && gal_hud_cache_.sim == g && gal_hud_cache_.frame == gframe && gal_hud_cache_.local_player == me &&
                           gal_hud_cache_.selected_fleet == sel_fleet && gal_hud_cache_.snap_planets == snap_n &&
                           gal_hud_cache_.hero_filter == hero_filter_ && gal_hud_cache_.simplified_colors == simp_colors;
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
        for (const render::GalacticPlanetSnap& p : gview_.frame().planets) {
            if (!(p.flags & render::kGalPlanet) || (p.flags & render::kGalHidden) || p.id == objects::kNoObjectId) continue;
            ui::GalacticPlanetInfo i;
            i.planet = static_cast<uint32_t>(p.id);
            i.position = {p.position.x, p.position.y, p.position.z};
            i.radius = gview_.planet_radius(p.type);
            std::string row = g && p.row < g->map().planets.name.size() ? g->map().planets.name[p.row] : std::string();
            // Display name: the planet type's Text_ID in MasterTextFile, else the row name.
            const std::u16string* txt = nullptr;
            if (p.type != objects::kNone && p.type < data_.types.size())
                if (const std::string_view id = data_.types.get_string(p.type, "Text_ID"); !id.empty()) txt = ui_.text.find(id);
            i.name = txt ? ui::utf16_to_utf32(*txt) : ui::utf8_to_utf32(row);
            auto to8 = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
            i.owner_color = {to8(p.team_color.x), to8(p.team_color.y), to8(p.team_color.z), 255};
            const uint32_t vm = g && p.row < vis_masks.size() ? vis_masks[p.row] : 0u;
            // #1025 (0x3ea1b0 / 0x3e8a80 [H]): the map colour (name, value, ring, pips, radar blip) and the selected planet's
            // readout = the faction colour lookup 0x33e340 (<Color>, or the #468 simplified colours) of the owner the local
            // player sees (GalacticSim::map_owner), else the Neutral faction's. The palette colour stays the fallback when
            // the table has no such faction.
            if (g && p.row < g->planets().size()) {
                const int32_t own = g->planets()[p.row].owner;
                const int32_t fx = own >= 0 ? galactic_faction_icon(*g, own) : -1;
                i.owner_color = faction_rgba(*g, g->map_owner_masked(me, p.row, vm), false, i.owner_color);
                // GALACTIC_DIALOGS §5.3: the allegiance emblem index (0 rebel, 1 empire, 2 underworld, 3 pirate, 4 hutt; the
                // faction-icon order above swaps pirate / underworld); neutral or unowned -> none.
                static constexpr int32_t kAllegiance[] = {0, 1, 3, 2, 4};
                if (fx >= 0 && g->players()[static_cast<size_t>(own)].faction != g->rules().neutral_faction())
                    i.allegiance = kAllegiance[fx];
            }
            // Fog (render apply_galactic_fog: kGalFogged), garrison / hero icons and the fleet / land-force stacks.
            i.fogged = (p.flags & render::kGalFogged) != 0;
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
            i.conflict = (p.flags & render::kGalInBattle) != 0;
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
            gal_hud_cache_.hero_filter = hero_filter_;
            gal_hud_cache_.simplified_colors = simp_colors;
            gal_hud_cache_.planets = planets;
            gal_hud_cache_.pop = g->population_used(me);
            gal_hud_cache_.pop_cap = g->population_capacity(me);
            gal_hud_cache_.income = static_cast<int64_t>(std::lround(g->player_income_preview(me)));
        }
    }
    hero_filter_ = (ui_.galactic_hud.filter_bits() & ui::kFilterHero) != 0;  // read by planet_icons next frame
    f.planets = planets;
    hud_planet_ids_.clear();
    for (const ui::GalacticPlanetInfo& i : planets) hud_planet_ids_.push_back(i.planet);
    // #1125: the production orders given while paused apply at the first tick after unpause (no tick runs while paused);
    // the HUD shows their outcome at once, as retail runs them at once (game::paused_production).
    std::shared_ptr<const PausedProduction> paused;
    if (g && session_ && session_->paused())
        if (PausedProduction pp = paused_production(*g, local_player(), session_->pending_orders(local_player())); !pp.planets.empty())
            paused = std::make_shared<const PausedProduction>(std::move(pp));
    if (g) {
        f.credits = static_cast<int64_t>(paused ? paused->credits : g->credits(local_player()));
        f.day = g->galactic_day();
        f.tech = g->players()[static_cast<size_t>(local_player())].tech_level;
        // ui ask 7: population used / capacity. #1031 (0x3e8a80 [H]): Text_Day_Credits = "$ %d" of round(Player_Income(local,
        // consume 0)), the next cycle's income (already non-zero on day 1), not the last payment.
        f.pop = gal_hud_cache_.pop + (paused ? paused->population : 0);
        f.pop_cap = gal_hud_cache_.pop_cap;
        f.income = gal_hud_cache_.income;
        // HUD_GAPS §4: the day pips = the fiscal-cycle timer (mode frame - cycle start) / round(30 x Fiscal_Cycle_Time).
        f.cycle_fraction = galactic_cycle_fraction(*g);
        f.day_pip_flash = true;
    }
    f.faction_alt = ui_.faction_alt();
    f.shells_loaded = ui_.galactic_shells_ok;
    // Playtest 2 (base 24 / 26.jpg): the fleet organiser (Fleet 1..3 boxes) belongs to the zoomed planet view only - never
    // over the galaxy view, even with a fleet selected (ui ask 9's fleet-selection trigger opened it there).
    f.organize_open = gview_.camera().zoomed() && selected_planet_ != 0;
    // Playtest 3 (base 40.jpg): a selected fleet / fleet unit shows every planet's fleet-slot ovals.
    f.show_fleet_slots = !orders_.selection().empty();
    if (g) f.empty_slot_color = faction_rgba(*g, local_player(), false, ui::Rgba8{});
    f.left_queue_tint = hud_consts_.left_queue_tint;  // #727
    f.right_queue_tint = hud_consts_.right_queue_tint;
    f.simplified_colors = simplified_colors_now();  // #468
    f.paused = session_ && session_->pause_requested();
    for (ui::GalacticPlanetInfo& p : planets) p.selected = p.planet == selected_planet_;
    // #1070 (0x3e3a20 [H]): the land picture (land_art_ALT*) dims to alpha 0.25 while the planet's ground forces are unseen.
    float land_alpha = 1.0f;
    if (g && selected_planet_ != 0)
        if (const PlanetIndex lpi = planet_index(*g, selected_planet_); lpi != kInvalidPlanet) {
            using PI = galactic::GalacticSim::PlanetInfo;
            land_alpha = game::organiser_land_alpha(g->can_see_planet_info(local_player(), lpi, PI::GroundCompanyContents),
                                                    g->can_see_planet_info(local_player(), lpi, PI::NumGroundCompanies));
        }
    // #1029 (0x3e83a0 [H]): the organiser's land picture is its shell alternate (land_art_ALT<n>), not the faction's.
    int32_t land_art = -1;
    if (g && selected_planet_ != 0)
        if (const PlanetIndex spi = planet_index(*g, selected_planet_); spi != kInvalidPlanet) {
            const galactic::PlanetState& ps = g->planets()[spi];
            const auto pt = static_cast<objects::TypeIndex>(ps.type);
            const int32_t zoomed = pt < data_.types.size() ? data_.types.get(pt, objects::tags::Zoomed_Terrain_Index) : 0;
            land_art = game::organiser_land_art(zoomed, ps.destroyed);
            // #1068 (0x3e8a80 -> 0x3e1280 [H]): the structure row. Special_Structures_Land (0x372740); the special structures
            // (0x3f8b60, none without a ground base: 0x3f8af0) with their icons, only while the local player sees them
            // (0x50c300).
            f.structure_slots = ps.type < g->rules().types.size() ? g->rules().types[ps.type].ground_structure_slots : -1;
            f.structures_seen = g->can_see_planet_info(local_player(), spi, galactic::GalacticSim::PlanetInfo::SpecialStructures);
            hud_structure_icons_.clear();
            if (f.structures_seen && g->ground_base_level(spi) > 0) {
                const objects::ObjectStore& st = g->store();
                for (const objects::ObjectHandle sh : ps.structures) {
                    if (!st.alive(sh)) continue;
                    const objects::TypeIndex t = st.type(sh);
                    hud_structure_icons_.push_back(t < ui_.hud_types.size() ? ui_.hud_types[t].icon_name : std::string());
                }
            }
            f.structure_icons = hud_structure_icons_;
            // #1083 (0x3e3a20 [H]): the garrison on the board. Pads only on an accessible surface (0x375220) and while the
            // ground company contents (0x50b970) or count (0x50ba40) are seen; the units of the surface list that 0x39a2c0
            // accepts for the planet's owner ([M] read as allied with it), not flagged +0x3a0 & 2 ([port] not modelled).
            using PI = galactic::GalacticSim::PlanetInfo;
            f.garrison_known = g->can_see_planet_info(local_player(), spi, PI::GroundCompanyContents);
            f.garrison_shown = g->surface_accessible(spi) && (f.garrison_known || g->can_see_planet_info(local_player(), spi, PI::NumGroundCompanies));
            hud_garrison_.clear();
            if (f.garrison_shown) {
                const objects::ObjectStore& st = g->store();
                for (const objects::ObjectHandle uh : ps.surface) {
                    if (!st.alive(uh) || !g->allied(st.owner(uh), ps.owner) || hud_garrison_.size() >= 10) continue;
                    ui::GalacticFleetSlot gs;
                    gs.object = static_cast<uint32_t>(st.id(uh));
                    gs.foreign = st.owner(uh) != local_player();  // 0x3e3a20: only own units drag from the board
                    const objects::TypeIndex t = st.type(uh);
                    gs.icon = t < ui_.hud_types.size() ? ui_.hud_types[t].icon_name : std::string();
                    hud_garrison_.push_back(std::move(gs));
                }
            }
            f.garrison = hud_garrison_;
        }
    for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
        if (s.model_name.find("organize") != std::string::npos) {
            ui_.galactic_shells.set_visible(s.component, f.organize_open && !planet_map_open_);
            if (land_art >= 0) ui_.galactic_shells.set_alt(s.component, land_art);
            ui_.galactic_shells.set_mesh_alpha(s.component, "land_art_ALT", land_alpha);
        }
    // HUD_GAPS §4.2: the advanced planet map = the zoomed planet view [port]; map_shell is shown with it and its bones
    // (day_clock) re-applied to the layout.
    // GALACTIC_DIALOGS §4: the advanced planet map is the FoC planet map entered by the organiser's advanced_planetary
    // ("Base Layout") button - not the zoomed planet view. [port] it closes when the close-up or the selection ends; the
    // map screen itself is not built yet (only map_shell is shown).
    // ui4 t04 (GALACTIC_PLANET_MAP §1.3): closed when the close-up or the selection ends, another planet is selected, or a
    // foreign planet's ground can no longer be seen (the per-frame check of 0x3e4cb0).
    if (planet_map_open_) {
        bool foreign = false;
        const bool zoomed = gview_.camera().zoomed();
        const game::MapCloseStep step =
            game::planet_map_close_step(zoomed, selected_planet_, planet_map_planet_, planet_map_allowed(foreign));
        if (step.close) set_planet_map(false);
        if (step.zoom_out) gview_.camera().zoom_out();
    }
    f.advanced_map_open = planet_map_open_;
    if (planet_map_open_) planet_map_feed(f.planet_map);
    if (f.advanced_map_open != map_shell_open_) {
        map_shell_open_ = f.advanced_map_open;
        for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
            if (static_cast<size_t>(s.component) < ui_.components.size() && ui_.components[s.component].name == "map_shell")
                ui_.galactic_shells.set_visible(s.component, map_shell_open_);
        ui_.galactic_shells.apply(ui_.galactic_hud.layout());
    }
    // GALACTIC_DIALOGS §1 banner, §2.1 holocron flash, screen text ([port] each line 6 s, the last second fading).
    if (choice_open_) {
        f.battle.active = true;
        f.battle.single = prompt_.story_pending;
        f.battle.color = hud_consts_.battle_pending_color;  // Battle_Pending_Message_Color
        f.battle.space = !prompt_.land;
        f.battle.planet = prompt_.planet_name;
        f.battle.left = {prompt_.left.icon, prompt_.left.units, static_cast<int32_t>(prompt_.left.stacks)};
        f.battle.right = {prompt_.right.icon, prompt_.right.units, static_cast<int32_t>(prompt_.right.stacks)};
    }
    f.holocron_flash = holocron_flash_;
    screen_text_.clear();
    // t47 [port]: GALACTIC_DIALOGS §3.1 posts the red result line and opens the battle-end screen in one step; the screen fills
    // the view and the line would sit on its header, so the line waits (clock held) and shows for its 6 s once the screen closes.
    if (battle_end_open_)
        for (ScreenLine& l : screen_lines_) l.at = now_s_;
    std::erase_if(screen_lines_, [this](const ScreenLine& l) { return now_s_ - l.at > 6.0; });
    for (const ScreenLine& l : screen_lines_) {
        if (battle_end_open_) break;
        const double left = 6.0 - (now_s_ - l.at);
        screen_text_.push_back({l.text, l.color, static_cast<uint8_t>(std::clamp(left, 0.0, 1.0) * 255.0)});
    }
    f.screen_text = screen_text_;
    f.time = now_s_;
    f.cursor_px = {static_cast<float>(input_.mouse_x()), static_cast<float>(input_.mouse_y())};
    f.dialog_has_focus = ui_.gui.has_focus();
    // HUD_GAPS §6: no galactic hover (planet rings, tooltips) under an open GUI dialog (the story dialog).
    if (ui_.gui.hit(input_.mouse_x(), input_.mouse_y()) || bench_active()) f.cursor_px = {-1.0e6f, -1.0e6f};  // BM2a: no hover
    if (hud_hit_debug_) {
        const bool fixed = hud_hit_px_ >= 0;
        const int32_t px = fixed ? hud_hit_px_ : input_.mouse_x(), py = fixed ? hud_hit_py_ : input_.mouse_y();
        const int32_t before = hud_hit_last_;
        hud_hit_dump("galactic", ui_.galactic_hud.hit_test(px, py), px, py);
        if (fixed && before != hud_hit_last_) {
            std::printf("hud hit: galactic shells visible:");
            for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
                if (s.visible && static_cast<size_t>(s.component) < ui_.components.size())
                    std::printf(" %s", ui_.components[s.component].name.c_str());
            std::printf(" (planet %u, selection %zu)\n", selected_planet_, orders_.selection().size());
        }
    }
    const GameSession* s = session_.get();
    const std::vector<ui::HudTypeInfo>* types = &ui_.hud_types;
    // legacy docs/re/UI.md §7.5: every fleet in orbit that the local player may see, with its slot and enemy flag; the ui places them in the
    // three panes. The visibility is the map stacks' rule (planet_icons): own and allied fleets always, others with
    // FleetPresence and not all-stealthed, their units only with FleetContents (else one blank unit, as the map's single stack).
    // #515: each unit's fleet-lead flag (GalacticSim::pathfinder) and whether its type may lead (not TACTICAL_SUPER_WEAPON).
    f.providers.fleets = [this, s, types, otypes = &data_.types](uint32_t planet, std::vector<ui::GalacticFleet>& out) {
        const galactic::GalacticSim* gs = s ? s->galaxy() : nullptr;
        if (!gs) return;
        const PlanetIndex row = planet_index(*gs, planet);
        if (row == kInvalidPlanet) return;
        using PI = galactic::GalacticSim::PlanetInfo;
        const int32_t me = s->local_player();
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
                gf.units.push_back({static_cast<uint32_t>(st.id(m)), t < types->size() ? (*types)[t].icon_name : std::string(), 1, false, t,
                                    ui::utf8_to_utf32(displayed_object_name(*gs, m)), gs->pathfinder(m),
                                    otypes->has_behavior(t, objects::BehaviorSet::Space, objects::beh::TacticalSuperWeapon)});
            }
            if (gf.units.empty() || gf.fleet == 0 || (!own && all_stealth)) continue;
            // The map stack's badges (planet_icons): stealth when every unit is hidden, else raid by the conflict rule.
            gf.stealth = all_stealth;
            if (!gf.stealth && session_ && session_->battles()) {
                std::vector<objects::ObjectHandle> live;
                for (const objects::ObjectHandle m : fl.contents)
                    if (st.alive(m)) live.push_back(m);
                gf.raid = session_->battles()->conflicts().raid_force(fl.owner, live);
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
    f.providers.build_options = [s, types, otypes = &data_.types, paused](uint32_t planet, std::vector<ui::GalacticBuildOption>& out) {
        const galactic::GalacticSim* gs = s ? s->galaxy() : nullptr;
        if (!gs) return;
        const PlanetIndex pi = planet_index(*gs, planet);
        if (pi == kInvalidPlanet) return;
        out = galactic_build_options(*gs, s->local_player(), pi,
                                     [types](uint32_t t) { return t < types->size() ? (*types)[t].icon_name : std::string(); });
        if (paused) apply_paused_production(*paused, *gs, s->local_player(), pi, out);  // #1125
        // mcx4 t14 (§5.1.1 step 1): a type with no Build_Tab_* flag is never listed.
        std::erase_if(out, [otypes](const ui::GalacticBuildOption& o) {
            const auto t = static_cast<objects::TypeIndex>(o.type_index);
            return o.type_index >= otypes->size() ||
                   !game::galactic_build_listed([otypes, t](std::string_view tag) { return otypes->get_bool(t, tag); });
        });
        for (ui::GalacticBuildOption& o : out) {
            const auto t = static_cast<objects::TypeIndex>(o.type_index);
            o.row = otypes->get_int(t, "GUI_Row") == 0 ? 0 : 1;
            // #1474: honor explicit Build_Tab_* flags so mods that gate ships with Required_Special_Structures
            // (Required_Star_Base_Level 0 -> fixup's required_ground_base 1) keep space units on the space tab.
            const bool tab_space = otypes->get_bool(t, "Build_Tab_Space_Units") || otypes->get_bool(t, "Build_Tab_Space_Station");
            const bool tab_land = otypes->get_bool(t, "Build_Tab_Land_Units") ||
                                  otypes->get_bool(t, "Build_Tab_Special_Structures") || otypes->get_bool(t, "Build_Tab_Outpost");
            if (tab_space && !tab_land) o.space = true;
            else if (tab_land && !tab_space) o.space = false;
        }
        // #1474: structures before units, ascending cost (matches retail build tray ordering).
        std::stable_sort(out.begin(), out.end(), [](const ui::GalacticBuildOption& a, const ui::GalacticBuildOption& b) {
            if (a.structure != b.structure) return a.structure;
            return a.cost < b.cost;
        });
    };
    // §5.1.1 (0x3e8a80): an inaccessible (or destroyed) surface forces the space tab.
    if (g && selected_planet_ != 0)
        if (const PlanetIndex spi = planet_index(*g, selected_planet_); spi != kInvalidPlanet) {
            f.land_tab_allowed = g->surface_accessible(spi);
            // ui4 t10 (§1.7): Text_Land_Fleet's gates - no ground picture (a destroyed or space-only planet, #1029), the
            // ground forces' visibility (0x50ba40).
            f.planet_destroyed = land_art == game::kOrganiserNoGround;
            f.ground_forces_unknown = g->planets()[spi].owner != local_player() &&
                                      !g->can_see_planet_info(local_player(), spi, galactic::GalacticSim::PlanetInfo::GroundCompanyContents);
        }
    // GALACTIC_DIALOGS §5.2: the selected planet's build queues (the local player's entries, head first): space queue on
    // queue00..04, ground queue on queue05..09 (HudQueueEntry::land); the head's timer gives the dial. A click cancels
    // through Production {cancel, queue, index} at the planet.
    f.providers.build_queue = [s, types, sel = selected_planet_, paused](std::vector<ui::HudQueueEntry>& out) {
        const galactic::GalacticSim* gs = s ? s->galaxy() : nullptr;
        if (!gs || sel == 0) return;
        const PlanetIndex pi = planet_index(*gs, sel);
        if (pi == kInvalidPlanet) return;
        const int32_t me = s->local_player();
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
        const galactic::GalacticSim* gs = galaxy();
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
std::optional<ui::GalacticSpecialAbility> App::drag_special_row(uint32_t fleet_id, uint32_t planet_id) const {
    const galactic::GalacticSim* gs = galaxy();
    if (!gs) return std::nullopt;
    const galactic::FleetState* fl = game::fleet_by_id(*gs, fleet_id);
    const PlanetIndex target = planet_index(*gs, planet_id);
    const int32_t me = local_player();
    if (!fl || target == kInvalidPlanet || me < 0) return std::nullopt;
    const bool home = target == fl->planet;
    if (home ? fl->moving : game::fleet_drag_route(*gs, me, fleet_id, target).empty()) return std::nullopt;
    const int32_t owner = gs->planets()[target].owner;
    const galactic::ConflictManager* cm = session_ && session_->battles() ? &session_->battles()->conflicts() : nullptr;
    const bool raid = !home && cm && owner >= 0 && owner != me && gs->relation(me, owner) == galactic::Relation::Enemy &&
                      cm->raid_force(me, fl->contents);
    const game::DragAbilitySlot d =
        game::drag_ability_slot(*gs, fl->contents, target, [this](uint32_t t) { return type_ranking(t); }, raid);
    if (d.slot.kind < 0 || !d.slot.label || d.slot.label[0] == '\0') return std::nullopt;
    ui::GalacticSpecialAbility r;
    r.text_key = d.slot.label;
    const objects::ObjectStore& st = gs->store();
    if (st.alive(d.member))
        if (const objects::TypeIndex t = st.type(d.member); t < ui_.hud_types.size()) r.icon = ui_.hud_types[t].icon_name;
    return r;
}

int32_t App::type_ranking(uint32_t type) const {
    return type < data_.types.size() ? data_.types.get_int(static_cast<objects::TypeIndex>(type), "Ranking_In_Category") : 0;
}

void App::build_tactical_hud() {
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const uint32_t w = targets_.width, h = targets_.height;
    ui::TacticalHudFrame hf;
    hf.world.view = ui::make_view(bview_.camera_params(w, h), w, h);
    hf.world.land = !bview_.space();
    hf.world.local_player = local_player();
    if (tm && tm->bounds().max.x - tm->bounds().min.x < 1.0e5f) {  // #320: the radar rect (radar_world_box)
        const ui::RadarFieldPaint box = radar_world_box();
        hf.map_min_x = box.min_x;
        hf.map_min_y = box.min_y;
        hf.map_max_x = box.max_x;
        hf.map_max_y = box.max_y;
    }
    // ui ask 7: the battle's planet (the feed fills tech level and population). A skirmish has no planet object in retail:
    // the map's MN_ name (skirmish_map_label, 0x316260 [H]), not the port's skirmish-galaxy planet.
    if (session_ && session_->spec().kind == SessionKind::Skirmish) {
        const game::SkirmishMapLabel l = game::skirmish_map_label(session_->spec().skirmish_map);
        const std::u16string* s = l.key.empty() ? nullptr : ui_.text.find(l.key);
        hf.planet_name = s ? ui::utf16_to_utf32(*s) : ui::utf8_to_utf32(l.fallback);
    } else if (const galactic::GalacticSim* g = galaxy())
        if (const sim::TacticalBattle* b = session_->battle(); b && b->request().info.planet < g->planets().size()) {
            const uint32_t pt = display_planet_type(*g, b->request().info.planet);
            hf.planet_name = pt != g->planets()[b->request().info.planet].type && pt < data_.types.size()
                                 ? type_label(data_, ui_.text, static_cast<objects::TypeIndex>(pt))
                                 : planet_label(data_, ui_.text, *g, b->request().info.planet);
        }
    // ui pass 2: the mission objectives box - the story's objectives, else the skirmish win condition: ui3 t07 the retail
    // TEXT_TACTICAL_PRIMARY_SPACE_ATTACK / _LAND_ATTACK (the HUD numbers the lines itself).
    hud_objectives_.clear();
#if defined(ALAMO_SIM_HAVE_STORY) && defined(ALAMO_UI_HAVE_LUA)
    if (const sim::StorySession* story = session_ ? session_->host().story() : nullptr)
        if (const lua::StoryModel* m = story->tactical_model()) hud_objectives_ = ui::hud_objectives(*m);
#endif
    if (hud_objectives_.empty() && session_ && session_->spec().kind == SessionKind::Skirmish) {
        ui::HudObjective o;
        o.text_key = bview_.space() ? "TEXT_TACTICAL_PRIMARY_SPACE_ATTACK" : "TEXT_TACTICAL_PRIMARY_LAND_ATTACK";
        hud_objectives_.push_back(std::move(o));
    }
    hf.objectives = hud_objectives_;
    hf.faction_alt = ui_.faction_alt();
    hf.shells_loaded = ui_.tactical_shells_ok;
    hf.time = now_s_;
    hf.cursor_px = {static_cast<float>(input_.mouse_x()), static_cast<float>(input_.mouse_y())};
    // Drag-select box: the world-owned left drag that OrderTranslator box-selects on release (same rect and threshold).
    hf.drag_select = input_.button(ui::Button::Left).dragging && !setup_drag_;  // #1291 a setup drag is no box
    hf.drag_rect = input_.button(ui::Button::Left).drag;
    if (hf.drag_select) {  // #734 0x02ee40: the box colour; the fill's alpha flickers by 0..0.12 per update [port: per frame]
        ui::Rgba8 box = hud_consts_.neutral_ui_color;
        if (!hud_consts_.use_neutral_ui_color)
            if (const galactic::GalacticSim* g = galaxy()) box = faction_rgba(*g, local_player(), false, box);
        drag_flicker_seed_ = drag_flicker_seed_ * 1664525u + 1013904223u;  // UI only, never the sim's random
        const float flicker = static_cast<float>(drag_flicker_seed_ >> 8) / 16777216.0f * ui::kDragBoxFlickerMax;
        hf.drag_colors = ui::drag_box_colors(box, flicker);
    }
    std::vector<ui::HudUnit>& units = hud_units_;  // built in place (hud_units(); its capacity kept between frames)
    const std::vector<uint32_t> sel = orders_.selection();
    // ui asks 3 / 4: the bracket radius from the model's bounding sphere x scale; one unit icon per squadron / unit.
    ui::hud_units_from_frame(bview_.frame(), sel, {}, 0, [this](objects::TypeIndex t) { return bview_.type_radius(t); }, units);
    {  // #1121 (0x2e7fd0 [H]): each record's anchor from the drawn model's box (both lists ascending id)
        const std::vector<render::SnapshotObject>& fo = bview_.frame().objects;
        const sim::TacticalBattle* sb = session_ ? session_->battle() : nullptr;
        size_t k = 0;
        for (ui::HudUnit& u : units) {
            // #1238: a base shield's radar range shows while it is on.
            if (sb) u.shield_on = sim::LiveBattleReadView(*sb).base_shield_on(static_cast<objects::ObjectId>(u.id));
            while (k < fo.size() && static_cast<uint32_t>(fo[k].id) < u.id) ++k;
            if (k < fo.size() && static_cast<uint32_t>(fo[k].id) == u.id) u.has_box = bview_.world_box(fo[k], u.box_center, u.box_axes);
            // #1069: a fog-hidden object the renderer draws as a fog ghost keeps its radar blip (ui::radar_blip_shown).
            u.fog_ghost = u.fog_hidden && bview_.has_fog_ghost(static_cast<objects::ObjectId>(u.id));
        }
    }
    tactical_hover(hf, units);
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;  // ascending id
    // #802: the battle feed (game::TacticalHudFeed) over the drawn objects.
    hud_objects_.clear();
    for (const render::SnapshotObject& o : objs)
        hud_objects_.push_back({static_cast<uint32_t>(o.id), static_cast<uint32_t>(o.type), o.owner, o.position});
    {
        game::TacticalHudView v;
        v.local_player = local_player();
        v.space = bview_.space();
        v.standalone = session_ && session_->spec().kind == SessionKind::Skirmish;  // #1094
        v.view_active = bview_.active();
        v.objects = hud_objects_;
        v.selection = sel;
        v.controls_locked = story_controls_locked();
        v.fleet_groups_option = session_ && session_->spec().fleet_groups;
        v.show_path_lines = camera_.show_path_lines;
        v.ground = !bview_.space() && bview_.scene() ? &bview_.scene()->map() : nullptr;
        v.now_s = now_s_;
        v.types = &data_.types;
        v.hud_types = ui_.hud_types;
        v.consts = &hud_consts_;
        // #1058: the local player's Ctrl+N groups (SimHost::control_group, sorted ids). An object in several groups shows
        // the first in key order 1..9, 0 [port: retail keeps one byte, the last assigned].
        // Only the non-empty groups, in key order, looked up once per build; none: no callback (every unit's group -1).
        hud_groups_.clear();
        if (session_ && local_player() >= 0)
            for (const uint8_t g : std::array<uint8_t, 10>{1, 2, 3, 4, 5, 6, 7, 8, 9, 0})
                if (const std::vector<objects::ObjectId>& ids = session_->host().control_group(static_cast<uint8_t>(local_player()), g);
                    !ids.empty())
                    hud_groups_.push_back({g, &ids});
        if (!hud_groups_.empty())
            v.control_group = [this](uint32_t id) -> int8_t {
                for (const auto& [g, ids] : hud_groups_)
                    if (std::binary_search(ids->begin(), ids->end(), static_cast<objects::ObjectId>(id))) return static_cast<int8_t>(g);
                return -1;
            };
        // [port: Gabriel 2026-12-04] #157: an object's galactic unit (its battle participant's) name, the player's own
        // (pending renames included). A company's members share its name.
        if (const sim::TacticalBattle* nb = battle(); nb && galaxy())
            v.unit_name = [this, nb, g = galaxy()](uint32_t id) -> std::u32string {
                const std::span<const sim::TacticalBattle::Unit> us = nb->units();
                const auto it = std::lower_bound(us.begin(), us.end(), static_cast<objects::ObjectId>(id),
                                                 [](const sim::TacticalBattle::Unit& u, objects::ObjectId k) { return u.id < k; });
                if (it == us.end() || it->id != static_cast<objects::ObjectId>(id) || it->participant >= nb->participants().size())
                    return {};
                const sim::TacticalBattle::Participant& part = nb->participants()[it->participant];
                if (part.built || part.map || part.galactic_id == objects::kNoObjectId) return {};  // no galactic unit
                const objects::ObjectId gid = part.galactic_id;
                const objects::ObjectHandle h = g->store().find(gid);
                return g->store().alive(h) ? ui::utf8_to_utf32(displayed_object_name(*g, h)) : std::u32string();
            };
        v.interface_hidden = interface_hidden_;
        v.objectives_hidden = objectives_hidden_;
        v.reinforce_selected = targeting_.picks().is(game::WorldPick::Reinforcement);
        v.beacon_ready = now_s_ - beacon_last_s_ >= static_cast<double>(beacon_delay_s_);
        v.beacon_selected = targeting_.picks().is(game::WorldPick::Beacon);
        v.movie_mode = cine_.cam.state() == BattleCam::State::Movie;
        v.faction_icon = space_weapon_faction_icon(local_faction());
        if (bview_.space() && battle()) space_weapon(v.space_weapon_icon, v.space_weapon_ready);
        v.tsw_pressed = tsw_pressed_;
        hud_battle_view_.reset();
        if (const sim::TacticalBattle* b = battle()) hud_battle_view_.emplace(*b);
        hud_feed_.fill(hud_battle_view_ ? &*hud_battle_view_ : nullptr, galaxy(), tm ? &tm->primary() : nullptr, v, units, hf);
        // #319 (legacy docs/re/UI.md 1.5): the waypoint lines are WaypointLineSubClass objects in the 3D scene; the battle view
        // draws them with the beams when it can, and the HUD keeps only the [port] unit path lines (width_px > 0).
        hud_waypoints_.clear();
        world_waypoints_.clear();
        if (bview_.draws_waypoint_lines()) {
            for (const ui::HudWaypointLine& l : hf.waypoints) (l.width_px > 0.0f ? hud_waypoints_ : world_waypoints_).push_back(l);
            hf.waypoints = hud_waypoints_;
        }
        bview_.set_waypoint_texture(hud_consts_.waypoint_texture);  // #734
        bview_.set_waypoint_lines(world_waypoints_);
    }
    // Pause look, radar picture (fog of war).
    hf.paused = session_ && session_->pause_requested();
    hf.dialog_has_focus = ui_.gui.has_focus();
    update_radar();
    if (!radar_.empty()) hf.radar_image = &radar_;
    hf.radar_events = &radar_events_;
    hf.radar_settings = &radar_settings_;
    hf.has_radar_pivot = true;
    hf.radar_pivot = bview_.camera().look_at();
    hf.radar_colorize_selected = hud_consts_.radar_colorize_selected;  // Radar_Colorize_Selected_Units
    hf.radar_selected_color = hud_consts_.radar_selected_color;        // Radar_Selected_Units_Color
    // #1069 (0x35b4d0 [H]): a neutral owner's radar icons take the Neutral faction's <Color> (FoC 100, 100, 100).
    if (const galactic::GalacticSim* g = galaxy()) {
        hf.radar_neutral = [g](int32_t owner) {
            if (owner < 0 || static_cast<size_t>(owner) >= g->players().size()) return true;
            return g->players()[static_cast<size_t>(owner)].faction == g->rules().neutral_faction();
        };
        hf.radar_neutral_color = faction_rgba(*g, -1, false, hf.radar_neutral_color);
    }
    hf.radar_event_models = ui_.radar_models_ok;  // the event .alo models go through ui_.radar_drawer (Models2 step)
    radar_events_.update(dt_);
    auto obj_of = [&objs](objects::ObjectId id) -> const render::SnapshotObject* {
        const auto it = std::lower_bound(objs.begin(), objs.end(), id, [](const render::SnapshotObject& x, objects::ObjectId v) { return x.id < v; });
        return it != objs.end() && it->id == id ? &*it : nullptr;
    };
    // #731 the reinforcement-point region rings and their light effect (ReinforcementPointBehavior 0x53d860 [H],
    // docs/re/REINFORCE_REGION.md): allied points while the reinforcement list is open or a drop point is being picked.
    if (const sim::TacticalBattle* b = battle()) {
        if (region_types_.size() != data_.types.size()) {
            region_types_.assign(data_.types.size(), {});
            for (size_t t = 0; t < data_.types.size(); ++t) {
                const auto ti = static_cast<objects::TypeIndex>(t);
                // ledger: consumes GameObjectType.Reinforcement_Region_Blob_Name
                region_types_[t].first = std::string(ascii_trim(data_.types.get_string(ti, "Reinforcement_Region_Blob_Name")));
                if (!region_types_[t].first.empty())
                    region_types_[t].second = data_.types.get_float(ti, "Reinforcement_Enabling_Radius");
            }
        }
        const sim::LiveBattleReadView rv(*b);
        const int32_t me = local_player();
        std::vector<ui::ReinforceRegionPoint> pts;
        for (const render::SnapshotObject& o : objs) {
            if (o.type >= region_types_.size() || region_types_[o.type].first.empty() ||
                (o.flags & (render::kSnapDying | render::kSnapDeathClone | render::kSnapCorpse)) != 0)
                continue;
            ui::ReinforceRegionPoint p;
            p.id = static_cast<uint32_t>(o.id);
            p.position = {o.position.x, o.position.y, o.position.z};
            p.material = region_types_[o.type].first;
            p.radius = region_types_[o.type].second;
            p.allied = me >= 0 && o.owner >= 0 && (o.owner == me || !rv.is_enemy(me, o.owner));  // 0x39a230
            pts.push_back(std::move(p));
        }
        ui::ReinforceRegionStep step = reinforce_regions_.update(pts, !bview_.space(), ui_.tactical_hud.reinforce_list_open(),
                                                                 targeting_.picks().is(game::WorldPick::Reinforcement));
        render::LightPulse pulse;
        pulse.type = 5;  // Continuous_Smooth_Pulse
        pulse.c1[0] = pulse.c1[1] = pulse.c1[2] = ui::kReinforceRegionPulseColor;
        pulse.duration = ui::kReinforceRegionPulseSeconds;
        for (const uint32_t id : step.start) bview_.set_light_pulse(id, pulse, now_s_);
        for (const uint32_t id : step.stop) bview_.clear_light_pulse(id);
        region_blobs_ = std::move(step.blobs);
    } else {
        region_blobs_.clear();
    }
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "GameObjectType.End_Control_Transition_Radar_Event"): a capture point changing hands
    // raises its type's radar event at the point when the local player is friendly to the old or the new owner.
    if (const sim::TacticalBattle* b = battle())
        if (const sim::LiveBattleReadView rv(*b); rv.capture_points_enabled()) {
            const int32_t me = local_player();
            const auto friendly = [&rv, me](int32_t o) { return me >= 0 && o >= 0 && (o == me || !rv.is_enemy(me, o)); };
            for (size_t i = 0; i < rv.capture_point_count(); ++i) {
                const auto pid = rv.capture_point_at(i);
                const int32_t now = rv.capture_owner(pid);
                const auto [it, fresh] = capture_owner_seen_.try_emplace(static_cast<int64_t>(pid), now);
                const int32_t was = it->second;
                it->second = now;
                if (fresh || !control_transition_ping(was, now, friendly(was), friendly(now))) continue;
                const render::SnapshotObject* o = obj_of(static_cast<objects::ObjectId>(pid));
                if (!o || o->type >= data_.types.size()) continue;
                // ledger: consumes GameObjectType.End_Control_Transition_Radar_Event
                const std::string_view ev = ascii_trim(data_.types.get_string(o->type, "End_Control_Transition_Radar_Event"));
                if (!ev.empty()) radar_events_.add(radar_settings_, std::string(ev), o->position.x, o->position.y);
            }
        }
    // #477: the open tactical_sell button, at its object's projected point while the offer stands (the object sold, dead or
    // no longer the local player's closes it); behind the camera it is not drawn but stays open.
    if (const sim::TacticalBattle* b = battle(); b && tm && sell_object_ != 0) {
        const objects::ObjectStore& st = tm->primary();
        const auto id = static_cast<objects::ObjectId>(sell_object_);
        const std::optional<int32_t> refund =
            local_player() >= 0 ? b->sell_refund(st, static_cast<uint8_t>(local_player()), id) : std::nullopt;
        if (!refund) {
            sell_object_ = 0;
        } else {
            const objects::ObjectHandle sh = st.find(id);
            const Vec3 p = st.position(sh);
            float sx = 0.0f, sy = 0.0f;
            if (ui::project(hf.world.view, {p.x, p.y, p.z}, sx, sy)) {
                hf.sell.object = sell_object_;
                hf.sell.anchor_px = {sx, sy};
                hf.sell.name = type_label(data_, ui_.text, st.type(sh));
                hf.sell.refund = *refund;
            }
        }
    }
    // #664 generic_flytext: each live record at its projected point (behind the camera: not drawn, 0x2ff5a0's vf +0x78).
    fly_hud_.clear();
    if (const sim::TacticalBattle* b = battle()) {
        const int64_t now = b->frame();
        std::erase_if(fly_texts_, [now](const FlyTextRecord& r) {
            return !ui::fly_text_look(static_cast<int32_t>(std::clamp<int64_t>(now - r.start, -1, ui::kFlyTextFrames + 1))).alive;
        });
        for (const FlyTextRecord& r : fly_texts_) {
            const ui::FlyTextLook l = ui::fly_text_look(static_cast<int32_t>(now - r.start));
            float sx = 0.0f, sy = 0.0f;
            if (!ui::project(hf.world.view, {r.at.x, r.at.y, r.at.z}, sx, sy)) continue;
            fly_hud_.push_back({{sx, sy}, l.rise, l.alpha, r.text});
        }
        hf.fly_texts = fly_hud_;
    } else {
        fly_texts_.clear();
    }
#ifdef ALAMO_UI_HAVE_ABILITIES
    // Command bar ability buttons (special_button_NN) of the selection: S9 read-only queries between ticks.
    if (const sim::TacticalBattle* b = battle())
        hf.providers.abilities = ui::s9_ability_provider(*sim::LiveBattleReadView(*b).ability_system(), [b] { return b->frame(); });
#endif
    hf.hardpoints = hud_hardpoints_;
    hf.reticles = &reticles_;
    hf.images = &hud_images_;
    hf.fleet_preview = fleet_goals_;  // [port: Gabriel] #179 move preview circles
    // FIXPASS_GALACTIC §4.2: the advisor *_LOOP Bink in Movie_tactical (the HUD's own component), only while it plays.
    hf.advisor_page = advisor_loop_shown() ? static_cast<int32_t>(kAdvisorPage) : -1;
    hf.advisor_alpha = advisor_movie_.alpha();
    hf.advisor_offset = advisor_offset();  // #725
    hf.advisor_color = hud_consts_.cb_movie_color;  // #734 CB_Movie_Color
    hf.build_buttons = hud_consts_.tactical_build_buttons;  // #698
    // #296 the ability palette: open while its unit lives and is the local player's; TacticalHud closes it when the cursor
    // leaves its reach (0x2ff5a0) or the unit has no ability left.
    if (palette_unit_ != 0) {
        const sim::TacticalBattle* pb = battle();
        const objects::ObjectHandle ph = pb && tm ? tm->primary().find(static_cast<objects::ObjectId>(palette_unit_)) : objects::ObjectHandle{};
        if (pb && tm && tm->primary().alive(ph) && tm->primary().owner(ph) == local_player()) {
            hf.palette.unit = palette_unit_;
            hf.palette.click_px = palette_px_;
        } else {
            palette_unit_ = 0;
        }
    }
#ifdef ALAMO_UI_HAVE_ABILITIES
    // #296 bribe_display (0x2ad280 -> 0x3e3f20 [H]): during a Tactical_Bribe pick, the cost of the object under the cursor
    // when the users' bribe accepts it.
    if (const sim::TacticalBattle* bb = battle(); bb && tm && targeting_.picks().is(game::WorldPick::Ability) &&
                                                  targeting_.picks().ability().ability_type() == tactical::abilities::kTacticalBribe) {
        tactical::QueryContext qc;
        const auto hit = ui::pick_world(tm->trees().all(), hf.world.view,
                                        ui::pixel_ray(hf.world.view, input_.mouse_x(), input_.mouse_y()), tactical::kSkipDead,
                                        qc, world_pick_tests());
        if (hit) {
            std::vector<tactical::abilities::ObjectId> users;
            for (uint32_t u : targeting_.picks().ability().users()) users.push_back(static_cast<tactical::abilities::ObjectId>(u));
            const float cost = sim::LiveBattleReadView(*bb).ability_system()->targeting_bribe_cost(
                users, tactical::abilities::kTacticalBribe, static_cast<tactical::abilities::ObjectId>(hit->id),
                static_cast<uint32_t>(bb->frame()));
            hf.bribe_cost = cost > 0.0f ? static_cast<int32_t>(cost) : 0;
        }
    }
#endif
    {  // #1249 the simple object tooltip (0x2ee40 / 0x39d8f0 [H]): the hovered object, any owner, not fogged or stealthed;
        // its garrison / transport contents by type. [port] the last frame's hover pick (hover_ship_); no flagship flag
        // and no hard-point line (a hovered reticle shows its ship's).
        hf.object_tooltip.clear();
        const auto type_name = [this](uint32_t t) -> std::u32string {
            if (t >= data_.types.size()) return {};
            const auto ti = static_cast<objects::TypeIndex>(t);
            if (const std::string_view id = data_.types.get_string(ti, "Text_ID"); !id.empty())
                if (const std::u16string* s = ui_.text.find(id)) return ui::utf16_to_utf32(*s);
            return ui::utf8_to_utf32(t < ui_.hud_types.size() ? ui_.hud_types[t].name : std::string());
        };
        const sim::TacticalBattle* tb = battle();
        for (const ui::HudUnit& u : units) {
            if (hover_ship_ == 0 || u.id != hover_ship_ || u.fog_hidden || u.stealthed || !tb) continue;
            ui::ObjectTooltipInfo info;
            info.name = type_name(u.type);
            info.health = u.health;
            const sim::LiveBattleReadView rv(*tb);
            std::vector<std::u32string> inside;
            for (const ui::HudUnit& k : units)
                if (k.contained && rv.contained_by(static_cast<objects::ObjectId>(k.id)) == static_cast<objects::ObjectId>(u.id))
                    inside.push_back(type_name(k.type));
            info.contents = ui::group_tooltip_contents(inside);
            ui::ObjectTooltipWords words;
            if (const std::u16string* s = ui_.text.find("TEXT_CONTAINS")) words.contains = ui::utf16_to_utf32(*s);
            if (const std::u16string* s = ui_.text.find("TEXT_FLAGSHIP")) words.flagship = ui::utf16_to_utf32(*s);
            hf.object_tooltip = ui::object_tooltip_lines(info, words);
            hf.object_tooltip_bar = info.hardpoint;
            hf.object_tooltip_health = info.health;
        }
    }
    ui_.tactical_hud.build(hf, units, ui_.hud_types);
    if (ui_.tactical_hud.palette_closed()) palette_unit_ = 0;
    if (ui_.tactical_hud.stats().reticles > 0) ++reticle_frames_;
}

// HUD_GAPS §1.1 / §2.2: the hovered unit = the world pick 0x36600 (pick_world with world_pick_tests(), the
// precise model test then the Mouse_Collide_Override_Sphere_Radius sphere, the same [port] rules as the order picks;
// neutral objects skipped), replaced by the owner of the reticle under the cursor (the last build's reticles: what the
// player sees) so the set does not flicker; nothing over the HUD or a dialog. Then the hovered ship's hard-point
// reticles (§1.2: live targetable ones; destroyed ones get none) with their tint / texture inputs (§1.4 / §1.5) and
// flash start (§1.3).
void App::tactical_hover(ui::TacticalHudFrame& hf, std::vector<ui::HudUnit>& units) {
    const int32_t mx = input_.mouse_x(), my = input_.mouse_y();
    // #1038 (0x2fbc70 -> 0x2f680 [H]): the command bar's pickable shell geometry (the solid faceplate, the slot
    // placeholders) stops the world hover pick too, not only a component's hit box; the top light strip's see-through
    // rows do not.
    const bool over_shell = ui_.tactical_shells_ok && !interface_hidden_ &&
                            ui::shells_block_world(ui_.tactical_shells, ui_.tactical_hud.layout(), ui_.components,
                                                   ui_.tactical_hud.canvas().pixel_to_canvas(static_cast<float>(mx) + 0.5f,
                                                                                             static_cast<float>(my) + 0.5f));
    const bool over_ui = routed_.hover_component >= 0 || ui_.gui.hit(mx, my) || over_shell;
    uint32_t hover = 0;
    int32_t reticle = -1;
    if (!over_ui && !bench_active()) {  // BM2a: nothing hovered in a benchmark run
        reticle = ui::reticle_at(ui_.tactical_hud.canvas(), hf.world.view, reticles_, hud_hardpoints_, static_cast<float>(mx),
                                 static_cast<float>(my), now_s_);
        if (reticle >= 0) hover = hud_hardpoints_[static_cast<size_t>(reticle)].parent;
        else {
            // Only objects with an encyclopedia identity (a HUD type with an Icon_Name): props such as the space
            // backdrops (Forest_Backdrop_Large: a huge bounding sphere owned by the neutral player) are never hovered.
            // [port] The candidates are those HUD units (owned, with an icon) among the world pick's tree candidates.
            std::vector<uint32_t> pickable;
            pickable.reserve(units.size());
            for (const ui::HudUnit& u : units)
                if (u.owner >= 0 && u.type < ui_.hud_types.size() && !ui_.hud_types[u.type].icon_name.empty()) pickable.push_back(u.id);
            std::sort(pickable.begin(), pickable.end());
            const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
            if (const ui::WorldPickTests* base = tm ? world_pick_tests() : nullptr) {
                ui::WorldPickTests tests = *base;
                tests.skip = [&pickable, inner = base->skip](uint32_t id) {
                    return !std::binary_search(pickable.begin(), pickable.end(), id) || (inner && inner(id));
                };
                tactical::QueryContext qc;
                if (const auto hit = ui::pick_world(tm->trees().all(), hf.world.view, ui::pixel_ray(hf.world.view, mx, my),
                                                    tactical::kSkipDead, qc, &tests))
                    hover = hit->id;
            }
        }
    }
    const HardPointRef hovered_ref = reticle >= 0 ? hud_hp_refs_[static_cast<size_t>(reticle)] : HardPointRef{};
    hover_ship_ = hover;
    for (ui::HudUnit& u : units) u.hovered = hover != 0 && u.id == hover;
    hud_hardpoints_.clear();
    hud_hp_refs_.clear();
    const sim::TacticalBattle* b = battle();
    if (!b || hover == 0 || !bview_.space()) return;
    const sim::LiveBattleReadView rv(*b);  // #811
    const auto id = static_cast<tactical::combat::ObjectId>(hover);
    const uint32_t n = rv.hardpoint_count(id);
    if (n == 0) return;
    const tactical::combat::CombatData& cd = rv.combat_data();
    const uint32_t desc = rv.combat_desc_index(id);
    const int32_t owner = rv.combat_owner(id);
    const bool enemy = owner != local_player() && rv.is_enemy(local_player(), owner);
    ui::Vec3 pos = rv.combat_position(id);
    for (const ui::HudUnit& u : units)
        if (u.id == hover) pos = u.position;  // the interpolated draw position
    const ui::Vec3 facing = rv.combat_facing(id);
    for (uint32_t hp = 0; hp < n; ++hp) {
        if (!rv.hardpoint_targetable(id, hp)) continue;  // destroyed or not Is_Targetable (§1.2)
        const bool disabled = rv.hardpoint_disabled(id, hp);  // legacy docs/re/HARDPOINT_DISABLED.md: grey / Friendly_Disabled
        if (enemy && disabled) continue;                       // §1.2: no reticle for an enemy ship's disabled hard point
        ui::Vec3 offset{};
        if (desc < cd.units.size() && hp < cd.units[desc].hardpoints.size() && cd.units[desc].hardpoints[hp] < cd.hardpoints.size())
            offset = cd.hardpoints[cd.units[desc].hardpoints[hp]].attach_offset;
        const auto kind = static_cast<uint8_t>(rv.hardpoint_kind(id, hp));
        ui::HudHardPoint p;
        p.position = hardpoint_world(pos, facing, offset);
        p.type = hardpoint_type_name(kind);
        p.enemy = enemy;
        p.parent = hover;
        const float mx_hp = rv.hardpoint_max(id, hp);
        p.health = mx_hp > 0.0f ? std::clamp(rv.hardpoint_health(id, hp) / mx_hp, 0.0f, 1.0f) : 1.0f;
        p.disabled = disabled;
        p.repairing = !enemy && rv.hardpoint_repaired_by(id, hp, local_player());  // §1.3 blink: repaired by the local player
        p.tracked = hovered_ref.ship == hover && hovered_ref.index == hp && reticle >= 0;
        const auto f = hp_flash_.find((static_cast<uint64_t>(hover) << 8) | hp);
        p.flash_start = f != hp_flash_.end() ? f->second : -1.0;
        hud_hardpoints_.push_back(std::move(p));
        hud_hp_refs_.push_back({hover, hp, kind});
    }
}

// HUD_GAPS §1.6: a world order while the cursor is on a reticle targets the reticle's ship with that hard point - an
// attack carries ref2 = 1 + HardPointType (the sim's first targetable hard point of that type), a targeted ability its
// target; both flash the reticle. An own / allied damaged hard point that is not being repaired takes a right click as
// RepairHardpoint (command 45) when some unit of the local player's selection can repair hard points (HUD_GAPS §1.4:
// CombatSystem::can_repair_hardpoints, DUMMY_STAR_BASE). Returns true when the orders were rewritten.
bool App::reticle_orders(const ui::OrderContext& ctx, std::vector<commands::EventData>& cmds) {
    const ui::ButtonState& rb = input_.button(ui::Button::Right);
    const ui::ButtonState& lb = input_.button(ui::Button::Left);
    const bool rclick = rb.click && !rb.in_double_press;  // the release after a double press is swallowed (spec §1.1)
    if (!rclick && !lb.click) return false;
    const int32_t mx = input_.mouse_x(), my = input_.mouse_y();
    if (routed_.hover_component >= 0 || ui_.gui.hit(mx, my) || orders_.selection().empty()) return false;
    const int32_t r = ui::reticle_at(ui_.tactical_hud.canvas(), ctx.view, reticles_, hud_hardpoints_, static_cast<float>(mx),
                                     static_cast<float>(my), now_s_);
    if (r < 0) return false;
    const ui::HudHardPoint& hp = hud_hardpoints_[static_cast<size_t>(r)];
    const HardPointRef ref = hud_hp_refs_[static_cast<size_t>(r)];
    bool changed = false;
    if (rclick && selection_can_repair() && !hp.enemy && hp.health < 1.0f && !hp.repairing) {
        cmds.clear();
        commands::EventData e(commands::EventType::RepairHardpoint);
        e.set("object", ref.ship).set("hardpoint", ref.index).set("player", static_cast<uint32_t>(local_player()));
        cmds.push_back(std::move(e));
        ++reticle_orders_;
        // mcx4 t13 (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Repairing", cursor action 0x41f70 [H]): the click that queues
        // the repair plays the local faction's line, 2D, once.
        audio_.faction_sfx("SFXEvent_HUD_Repairing");  // ledger: consumes Faction.SFXEvent_HUD_Repairing
        return true;
    }
    for (commands::EventData& e : cmds) {
        if (e.type() == commands::EventType::Attack) {
            e.set("target", ref.ship).set("ref2", 1u + ref.kind);
            changed = true;
        } else if (e.type() == commands::EventType::TacticalSpecialAbility ||
                   e.type() == commands::EventType::TacticalSpecialAbilityWithDummyTarget) {
            e.set("target", ref.ship);
            changed = true;
        }
    }
    if (!changed && rclick && hp.enemy) {  // the translator saw no attack (cursor on the reticle, off the hull)
        std::erase_if(cmds, [](const commands::EventData& e) {
            using T = commands::EventType;
            const T t = e.type();
            return t == T::MoveToPosition || t == T::MoveToObject || t == T::MoveToPositionFacing || t == T::MoveToRay ||
                   t == T::MoveToRayFacing || t == T::Facing;
        });
        commands::EventData a = commands::ev::attack(static_cast<commands::ObjectId>(ref.ship), {});
        a.set("ref2", 1u + ref.kind);
        a.set_queued(input_.shift());
        cmds.push_back(std::move(a));
        changed = true;
    }
    if (changed) {
        hp_flash_[(static_cast<uint64_t>(ref.ship) << 8) | ref.index] = now_s_;
        ++reticle_orders_;
    }
    return changed;
}

// HUD_GAPS §1.4: OR of CombatSystem::can_repair_hardpoints over the local player's selected units.
bool App::selection_can_repair() const {
    const sim::TacticalBattle* b = battle();
    if (!b) return false;
    const sim::LiveBattleReadView rv(*b);  // #811
    for (const uint32_t u : orders_.selection()) {
        const auto uid = static_cast<tactical::combat::ObjectId>(u);
        if (rv.combat_owner(uid) == local_player() && rv.can_repair_hardpoints(uid)) return true;
    }
    return false;
}

void App::hud_hit_dump(const char* where, int32_t component, int32_t px, int32_t py) {
    if (component == hud_hit_last_) return;
    hud_hit_last_ = component;
    const char* name = component >= 0 && static_cast<size_t>(component) < ui_.components.size() ? ui_.components[static_cast<size_t>(component)].name.c_str() : "-";
    std::printf("hud hit (%s): %d %s at %d,%d\n", where, component, name, px, py);
}

}  // namespace alamo_game_app
