#include "game_app.hpp"
#include "alamo/data/values.hpp"

namespace alamo_game_app {

// Encyclopedia pop-up for what the cursor is over (presentation only): galactic = a planet (its type), battle = the
// nearest object whose screen position is within 24 px of the cursor [port]. Delays from the panel's TooltipConfig.
// #1030 (0x2e2910 with force 1, 0x308890 zoomed, 0x2ff5a0 [H]): in the planet close-up (organiser shown, planet map
// closed) the selected planet's pop-up is drawn every frame at the planet_info button, with no hover or delay, when the
// planet is revealed (raw byte D +0x2c9). Same content as the planet's hover pop-up.
void App::build_closeup_planet_popup(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    if (screen() != Screen::Galactic || !gview_.attached() || !gview_.camera().zoomed() || session_ui_.selected_planet == 0 || session_ui_.planet_map_open)
        return;
    const auto panels = galactic_panels();
    const auto* pe = panels ? panels->planets.find_planet(session_ui_.selected_planet) : nullptr;
    if (!pe || !pe->revealed_raw) return;
    const std::optional<ui::Vec2f> at = ui_.galactic_hud.planet_info_anchor();
    if (!at || pe->type >= data_.types.size()) return;
    ui::EncyclopediaEntry e = encyclopedia_entry(data_, ui_.text, ui_.hud_types, static_cast<objects::TypeIndex>(pe->type));
    planet_popup_state(*panels, pe->row, e);
    if (encyclopedia().build_pinned(dl, canvas, e, *at, ui_.faction_alt()).x > 0.0f) ++info_ui_.encyclopedia_shown;
}

// #1030 (0x2e2910 -> 0x2eb890 / 0x2ec0b0 [H]):
//   emblem   g_planet_fleet's Icon_Alternate_Texture_Name at the owner's 0x3d18f0 index (galactic_faction_icon);
//   income   "$ %d" of round(0x3f9610): Planet_Income now with the CreditIncome visibility (0x50b2a0), else the planet's base
//            value; shown only when > 0;
//   destroyed  TEXT_ENCYCLOPEDIA_PLANET_DESTROYED instead of the description, no weather icon;
//   pips     space: the starbase level while StarbaseLevel (0x50c420) is visible, of Max_Space_Base (0x372780); land:
//            0x3f8af0 (planet data +0x160 while the ground base level > 0 [M: read as the live special structures]) while
//            GroundBaseLevel (0x50b840) is visible, of Special_Structures_Land (0x372740) [port: the per-planet overrides
//            +0x230 / +0x238 are not kept]; in the faction <Color> of the owner the local player sees (0x50bf10), else
//            the Neutral faction's.
void App::planet_popup_state(const render::GalacticPanelSnapshot& panels, PlanetIndex pi, ui::EncyclopediaEntry& e) const {
    using PI = galactic::GalacticSim::PlanetInfo;
    const auto* ps = panels.planets.at(pi);
    if (!ps) return;
    e.icon.clear();
    if (const int32_t fx = panels.diplomacy.faction_icon(ps->owner); fx >= 0)
        if (const ui::CommandBarComponent* c = ui_.components.get("g_planet_fleet"); c && static_cast<size_t>(fx) < c->icon_alternate_texture.size())
            e.icon = c->icon_alternate_texture[static_cast<size_t>(fx)];
    const galactic::TypeInfo* ti = ps->type < data_.rules.types.size() ? &data_.rules.types[ps->type] : nullptr;
    int64_t income = 0;
    if (ps->can_see(PI::CreditIncome))
        income = ps->income.net_preview;
    else if (ti)
        income = ps->destroyed ? ps->income.destroyed_credit_value : ps->income.base_value;
    e.cost = income > 0 ? ui::utf8_to_utf32("$ " + std::to_string(income)) : std::u32string();
    if (ps->destroyed) {
        e.abilities.clear();
        e.description = ui::text_or_port(&ui_.text, "TEXT_ENCYCLOPEDIA_PLANET_DESTROYED", U"Destroyed");
    }
    ui::EncyclopediaEntry::PipRow space{"i_bar_icons_space.tga", 0, ti ? ti->max_space_base : 0};
    if (ps->can_see(PI::StarbaseLevel)) space.filled = ps->starbase_level;
    ui::EncyclopediaEntry::PipRow land{"i_bar_icons_land.tga", 0, ti ? ti->ground_structure_slots : 0};
    if (ps->can_see(PI::GroundBaseLevel)) land.filled = ps->ground_structure_count();
    e.pip_rows = {space, land};
    e.pip_color = panel_faction_rgba(panels, ps->map_owner, false, ui::Rgba8{192, 192, 192, 255});
    // #724 (0x2e2910 [H]): a corrupted planet seen by a faction without Benefits_From_Corruption gets a subtitle under the
    // head in the Corrupt_Side_Name faction's colour (0x33e340(faction, 1)). [port] drawn as the first, centred row.
    if (ps->corruption.type != galactic::kCorruptionNone && !panels.diplomacy.benefits_from_corruption(panels.local_player)) {
        ui::EncyclopediaRow r;
        r.center = ency_text(ui_.text, corrupted_planet_subtitle(corruption_art(data_), ps->corruption.type));
        r.color = corrupt_side_rgba(panels);
        e.rows.insert(e.rows.begin(), std::move(r));
    }
}

// #724 / #1486: a text id through the MasterTextFile (unescaped for \n/\t), else the id itself.
std::u32string App::ency_text(const ui::TextDatabase& text, std::string_view id) {
    if (const std::u16string* s = text.find(id)) return ui::gui_unescape(ui::utf16_to_utf32(*s));
    return ui::utf8_to_utf32(std::string(id));
}

// #724: the colour of the faction GameConstants Corrupt_Side_Name names (its first player's, else the faction table's
// <Color>); white when there is none.
ui::Rgba8 App::corrupt_side_rgba(const render::GalacticPanelSnapshot& panels) const {
    const render::GalacticRgba8 c = panels.diplomacy.corrupt_side_color;
    return {c.r, c.g, c.b, c.a};
}

// #724 (0x2e0c20, g_corruption_icon [H]): the pop-up of a planet's corruption icon - for a corrupted planet the type's
// requirement icon, Corruption_Planet_Icon_Encyclopedia_Name and _Desc; for an uncorrupted one (shown to a
// Benefits_From_Corruption faction) the saboteur icon and TEXT_CORRUPTION_ENCYCLOPEDIA_TITLE.
std::optional<ui::EncyclopediaEntry> App::corruption_icon_entry(uint32_t planet_id) const {
    const auto panels = galactic_panels();
    const auto* pe = panels ? panels->planets.find_planet(planet_id) : nullptr;
    if (!pe) return std::nullopt;
    const int32_t type = pe->corruption.type;
    if (type == galactic::kCorruptionNone && !panels->diplomacy.benefits_from_corruption(panels->local_player)) return std::nullopt;
    const CorruptionChoiceTip tip = corruption_icon_tip(corruption_art(data_), type);
    ui::EncyclopediaEntry e;
    e.icon = std::string(tip.icon);
    e.header = ency_text(ui_.text, tip.title_id);
    if (!tip.body_id.empty()) e.description = ency_text(ui_.text, tip.body_id);
    if (type == galactic::kCorruptionNone) {  // #724 (0x2ed780 [H]): the planet's corruption requirements
        const CorruptionChoiceArt art = corruption_art(data_);
        e.req_header = art.enc_header;
        e.req_backdrop = art.enc_backdrop;
        e.req_complete = art.enc_complete;
        e.req_incomplete = art.enc_incomplete;
        e.req_left_edge = art.enc_left_edge;
        e.req_spacing = art.enc_spacing;
        e.req_title = ency_text(ui_.text, "TEXT_CORRUPTION_REQUIREMENT");
        e.req_title_color = corrupt_side_rgba(*panels);
        e.req_footer = ency_text(ui_.text, "TEXT_TOOLTIP_CLICK_FOR_MORE_INFO");
        for (const auto& c : pe->corruption.choices) {
            if (c.type < 0) continue;
            CorruptionReqInput in;
            in.type = c.type;
            in.cost = static_cast<int32_t>(std::lround(c.credit_cost));
            in.credits = panels->economy.local_credits;
            in.mission_type = c.required_mission;
            in.mission_have = c.mission_have;
            in.mission_need = c.mission_need;
            if (c.required_unit_type < ui_.hud_types.size())
                in.unit_icon = ui_.hud_types[c.required_unit_type].icon_name;
            in.units_have = c.units_have;
            in.units_need = c.units_need;
            in.planets_have = c.planets_have;
            in.planets_need = c.planets_need;
            e.req_rows.push_back(corruption_req_row(art, in));
        }
    }
    return e;
}

void App::build_encyclopedia(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    build_closeup_planet_popup(dl, canvas);
    auto& panels = session_ui_.panels;
    if (ui_.gui.has_focus()) {
        panels.tooltip_fleet = 0;
        popup().hover(-1, {}, now_s_);
        return;
    }
    const int32_t mx = controls_.world.mouse_x(), my = controls_.world.mouse_y();
    uint32_t object = 0;
    objects::TypeIndex type = objects::kNone;
    int32_t price = -1;  // #1137: a hovered build pad's price
    const uint32_t w = targets_.width, h = targets_.height;
    uint32_t stack_fleet = 0;  // a fleet under the cursor (map fleet in transit or a planet's fleet button)
    bool stack_land = false;
    if (screen() == Screen::Galactic && gview_.attached() && !ui_.gui.hit(mx, my)) {  // HUD_GAPS §6: not under a dialog
        const ui::View v = ui::make_view(gview_.camera_params(w, h), w, h);
        const std::vector<ui::PickSphere> items = gview_.pick_items();
        stack_fleet = ui_.galactic_hud.stack_under(controls_.routed.hover_component, static_cast<float>(mx), static_cast<float>(my), stack_land);
        const auto fhit = ui::pick_spheres(items, ui::pixel_ray(v, mx, my));
        // #471 (0x2f1130 [H]): a fleet object on the map has a tooltip (and fleet_tooltip) only when it is the local player's.
        if (stack_fleet == 0 && controls_.routed.hover_component < 0 && fhit && items[*fhit].kind == ui::PickKind::Fleet && own_fleet(items[*fhit].id))
            stack_fleet = items[*fhit].id;
        // #1030 (0x2e2910 [H]): no planet hover pop-up in the planet close-up (the pinned one shows instead).
        if (const auto hit = fhit; hit && items[*hit].kind == ui::PickKind::Planet && !gview_.camera().zoomed()) {
            object = items[*hit].id;
            for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
                if (static_cast<uint32_t>(p.id) == object) type = p.type;
        }
        // #1030 (0x2f0af0 [H]): a planet's map weather icon has the weather's own pop-up.
        if (const uint32_t wp = controls_.routed.hover_component < 0 ? ui_.galactic_hud.weather_under(static_cast<float>(mx), static_cast<float>(my)) : 0u;
            wp != 0 && stack_fleet == 0) {
            object = kEncyWeatherKey | wp;
            type = objects::kNone;
            for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
                if (static_cast<uint32_t>(p.id) == wp) type = p.type;
        }
        // #724 (0x2e0c20 [H]): a planet's status-row corruption icon has its own pop-up.
        if (const uint32_t cp = controls_.routed.hover_component < 0 ? ui_.galactic_hud.corruption_under(static_cast<float>(mx), static_cast<float>(my)) : 0u;
            cp != 0 && stack_fleet == 0) {
            object = kEncyCorruptIconKey | cp;
            type = objects::kNone;
            for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
                if (static_cast<uint32_t>(p.id) == cp) type = p.type;
        }
    } else if (screen() == Screen::Battle && bview_.active()) {
        // HUD_GAPS §2.2: the hover pick of build_tactical_hud (the world pick; reticle owner kept).
        for (const ui::HudUnit& u : session_ui_.battle.hud.units)
            if (u.id == hover_ship() && hover_ship() != 0 && !u.fog_hidden && !u.stealthed && u.type < data_.types.size()) {
                object = u.id;
                type = u.type;
            }
    }
    if (controls_.routed.hover_component >= 0) object = 0;  // over the HUD: no world pop-up
    // ui1 t03 / #471 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "t13"): a fleet stack shows the fleet summary and fires the
    // story trigger fleet_tooltip, a land-forces stack the land summary and land_tooltip (once per hovered stack). The
    // pop-up's subject is the stack key (fleet_summary_entry): the fleet's id, or kEncyLandKey | the planet's id.
    const bool summary = stack_fleet != 0;  // the entry is built for the shown subject below
    if (summary) object = stack_land ? (kEncyLandKey | stack_fleet) : stack_fleet;
    {
        const uint32_t key = stack_fleet == 0 ? 0u : (stack_fleet ^ (stack_land ? 0x80000000u : 0u));
        if (key != 0 && key != panels.tooltip_fleet) session_ui_.story_ui.generic(stack_land ? "land_tooltip" : "fleet_tooltip");
        panels.tooltip_fleet = key;
    }
    if (type == objects::kNone && !summary) object = 0;
    int32_t component = -1;
    // FIXPASS_GALACTIC §2.2 hover: a good hero slot shows its hero's pop-up.
    if (panels.heroes.open() && panels.heroes.hover_component() >= 0 && panels.heroes.hover_hero() != 0)
        for (const auto& [id, t] : panels.hero_types)
            if (id == panels.heroes.hover_hero()) {
                component = panels.heroes.hover_component();
                object = id;
                type = t;
            }
    // #724 (0x2e0c20 [H]): a hovered corruption choice button (corrupt_button_icon_a/b/c) shows its choice's pop-up.
    if (component < 0 && panels.corruption.open() && panels.corruption.hover_component() >= 0) {
        component = panels.corruption.hover_component();
        object = kEncyCorruptKey | static_cast<uint32_t>(panels.corruption.hover_option());
        type = objects::kNone;
    }
    // ui4 t07 (HUD_GAPS §2.2): a hovered build pad or queue hologram shows its type's pop-up (keyed kEncyTypeKey | type: it
    // has no object), an organiser / land-forces unit pad its unit's.
    constexpr uint32_t kEncyTypeKey = 0xE0000000u;  // [port] above every object id the sim hands out
    constexpr uint32_t kEncyOptionKey = 0xF0000000u;  // the same for an option in the command bar's row
    if (component < 0 && screen() == Screen::Galactic && controls_.routed.hover_component >= 0) {
        ui::GalacticHud::PadSubject ps;
        if (ui_.galactic_hud.pad_subject(controls_.routed.hover_component, ps)) {
            objects::TypeIndex t = objects::kNone;
            if (ps.object != 0) {
                if (const auto gp = galactic_panels()) {
                    const uint32_t ft = gp->find_object_type(ps.object);
                    if (ft < data_.types.size()) t = static_cast<objects::TypeIndex>(ft);
                }
            } else if (ps.type < data_.types.size()) {
                t = static_cast<objects::TypeIndex>(ps.type);
            }
            if (t != objects::kNone && t < data_.types.size()) {
                component = controls_.routed.hover_component;
                object = ps.object != 0 ? ps.object : (kEncyTypeKey | static_cast<uint32_t>(t));
                type = t;
                price = ps.price;
            }
        }
    }
    // #1841 (0x2e0c20 [H]): a battle's build option or queue entry shows its type's pop-up.
    if (component < 0 && screen() == Screen::Battle)
        if (const auto s = ui_.tactical_hud.build_subject(controls_.routed.hover_component); s && s->type_index < data_.types.size()) {
            component = controls_.routed.hover_component;
            object = (s->row ? kEncyOptionKey : kEncyTypeKey) | s->type_index;
            type = static_cast<objects::TypeIndex>(s->type_index);
            price = s->cost;
        }
    // FoC 0x2e1cf5, HUD enum 4 is Text_Planetary_Income. It refers to the selected planet.
    constexpr uint32_t kEncyIncomeKey = 0x90000000u;
    if (component < 0 && screen() == Screen::Galactic && gview_.attached() && !session_ui_.transition.choosing() &&
        !ui_.gui.hit(mx, my) && session_ui_.selected_planet != 0 &&
        controls_.routed.hover_component >= 0 &&
        controls_.routed.hover_component == ui_.components.find("Text_Planetary_Income")) {
        component = controls_.routed.hover_component;
        object = kEncyIncomeKey | session_ui_.selected_planet;
        type = objects::kNone;
    }
    const auto subject = popup().hover(component, {object, type, price}, now_s_);
    const uint32_t shown = subject.id;
    if (shown == 0) return;
    const ui::HudLayout& layout = screen() == Screen::Battle ? ui_.tactical_hud.layout() : ui_.galactic_hud.layout();
    {  // #727 (0x9db00 [H]): the Droid Log and tech tree dialogs move the pop-up by Droid_Encyclopedia_Offset.
        const std::string page = info_ui_.dialogs.info_dialog();
        popup().panel.set_holocron_open(page == ui::dlg::kDroidLog || page.starts_with("IDD_TECH_TREE"));
    }
    if (screen() == Screen::Galactic && (shown & 0xF0000000u) == kEncyIncomeKey) {
        const auto gp = galactic_panels();
        const auto* pe = gp ? gp->planets.find_planet(shown & 0x0FFFFFFFu) : nullptr;
        if (pe && pe->id == session_ui_.selected_planet &&
            encyclopedia().build(dl, canvas, game::planet_credit_entry(*pe, ui_.text), layout, ui_.faction_alt()).x > 0.0f)
            ++info_ui_.encyclopedia_shown;
        return;
    }
    const bool weather = screen() == Screen::Galactic && (shown & 0xF0000000u) == kEncyWeatherKey;
    if (screen() == Screen::Galactic && (shown & 0xF0000000u) == kEncyCorruptIconKey) {
        if (const std::optional<ui::EncyclopediaEntry> ce = corruption_icon_entry(shown & 0x0FFFFFFFu))
            if (encyclopedia().build(dl, canvas, *ce, layout, ui_.faction_alt()).x > 0.0f) ++info_ui_.encyclopedia_shown;
        return;
    }
    if ((shown & 0xF0000000u) == kEncyCorruptKey) {
        const size_t i = shown & 0x0FFFFFFFu;
        if (i < panels.corrupt_tips.size() && !panels.corrupt_tips[i].header.empty() &&
            encyclopedia().build(dl, canvas, panels.corrupt_tips[i], layout, ui_.faction_alt()).x > 0.0f)
            ++info_ui_.encyclopedia_shown;
        return;
    }
    if (std::optional<ui::EncyclopediaEntry> fleet = screen() == Screen::Galactic && !weather ? fleet_summary_entry(shown) : std::nullopt) {
        if (!summary || object != shown) return;  // a previous stack can still be in the encyclopedia's hold interval
        if (encyclopedia().build(dl, canvas, *fleet, layout, ui_.faction_alt()).x > 0.0f) ++info_ui_.encyclopedia_shown;
        return;
    }
    const auto shown_type = subject.type;
    const int32_t shown_price = subject.price;
    if (shown_type == objects::kNone) return;
    const SessionSpec* spec = active_spec();  // #2069: the dedicated host's in dedicated play
    const bool skirmish_battle = screen() == Screen::Battle && spec && spec->kind == SessionKind::Skirmish;  // mcx4 t14
    ui::EncyclopediaEntry e = weather ? weather_entry(data_, ui_.text, shown_type)
                                      : encyclopedia_entry(data_, ui_.text, ui_.hud_types, shown_type, skirmish_battle);
    // #1137: a build pad's pop-up shows the pad's price (the planet price, #1124), not Build_Cost_Credits. 0x2f15d0 takes a
    // price only for a type on offer or in a queue: a unit's own pop-up has none [H].
    if (!weather && shown_price > 0) e.cost = ui::utf8_to_utf32("$ " + std::to_string(shown_price));  // the font's credit sign, 0x2eb890
    else if (shown < kEncyTypeKey) e.cost.clear();
    if ((shown & 0xF0000000u) == kEncyOptionKey) {  // 0x2e0c20 [H]: an option in the row has no class line and no abilities
        e.unit_class.clear();
        e.abilities.clear();
    }
    // #2254 (0x2f15d0 -> 0x371a50 [H]): an object with a name of its own (ShipNameTextFiles) shows it, quoted, in place of
    // its class line.
    if (screen() == Screen::Battle && shown < kEncyTypeKey)
        if (const auto pub = bview_.latest_publication())
            if (const auto facts = published_scene_facts(*pub))
                if (const std::string_view name = facts->ship_name(static_cast<objects::ObjectId>(shown)); !name.empty())
                    e.unit_class = ui::utf8_to_utf32(name);
    // #1030 (0x2e2910 [H]): a planet's pop-up only once it is revealed (planet data +0x2c9), with its state.
    if (screen() == Screen::Galactic && !weather)
        if (const auto gp = galactic_panels())
            if (const auto* pe = gp->planets.find_planet(shown)) {
                if (!pe->revealed_raw) return;
                planet_popup_state(*gp, pe->row, e);
                game::add_control_pips(e, *pe, gp->diplomacy, data_.rules.constants.max_political_control);
            }
    // HUD_GAPS §2.2: anchored at the hint bone of the HUD on screen (not the cursor).
    if (encyclopedia().build(dl, canvas, e, layout, ui_.faction_alt()).x > 0.0f) ++info_ui_.encyclopedia_shown;
}

bool App::own_fleet(uint32_t fleet_id) const {
    const auto panels = galactic_panels();
    const auto* fl = panels ? panels->fleets.find_fleet(fleet_id) : nullptr;
    return fl && fl->owner == local_player();
}

// #471 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "t13" [H]): the summary pop-up of a hovered stack. `key` = a fleet's id
// (0x2efb40: the fleets of the stack, their members by type) or kEncyLandKey | a planet's id (0x2f25a0: the local player's
// surface units there; the port's hoverable land stack is the local player's own). Only local idle slot-zero fleets
// share a button. Types are known for own and allied fleets, else with the planet's FleetContents visibility (i_button_unknown
// otherwise; the counts stay, as retail's "partial" marks only the icons [M]). nullopt = not a stack key / nothing to show.
std::optional<ui::EncyclopediaEntry> App::fleet_summary_entry(uint32_t key) const {
    const auto panels = galactic_panels();
    if (!panels || key == 0) return std::nullopt;
    const int32_t me = local_player();
    const bool land = (key & 0xF0000000u) == kEncyLandKey;
    const uint32_t id = key & ~kEncyLandKey;
    struct UnitRow {
        uint32_t type = galactic::kNoIndex;
        bool hidden = false;
        bool named_hero = false;
        float tactical_health = 0.0f;
        int32_t ranking = 0;
    };
    std::vector<UnitRow> units;
    int32_t owner = -1;
    bool known = true, all_raid = false, all_stealth = false;
    if (land) {
        const auto* pe = panels->planets.find_planet(id);
        if (!pe || me < 0) return std::nullopt;
        owner = me;
        for (const auto& su : pe->surface)
            if (su.owner == owner) units.push_back({su.type, su.hidden, su.named_hero, su.tactical_health, su.ranking});
    } else {
        const auto* fp = panels->fleets.find_fleet(id);
        if (!fp) return std::nullopt;
        owner = fp->owner;
        using PI = galactic::GalacticSim::PlanetInfo;
        const bool at_planet = fp->planet != kInvalidPlanet && !fp->moving;
        const auto members = game::fleet_preview_members(*panels, *fp);
        units.reserve(members.size());
        for (const auto* m : members) units.push_back({m->type, m->hidden, m->named_hero, m->tactical_health, m->ranking});
        const auto* pe = at_planet ? panels->planets.at(fp->planet) : nullptr;
        known = owner == me || panels->diplomacy.allied(me, owner) || (pe && pe->can_see(PI::FleetContents));
        all_raid = (owner == me && fp->slot == 0 && at_planet) ? fp->merged_slot0_raid : fp->raid;
        all_stealth = !units.empty() && std::all_of(units.begin(), units.end(), [](const UnitRow& u) { return u.hidden; });
    }
    const auto* owner_entry = panels->diplomacy.find_player(owner);
    if (units.empty() || !owner_entry) return std::nullopt;
    ui::EncyclopediaEntry e;
    if (known && !land && session_ui_.panels.feed) {
        std::vector<game::GalacticHudFeed::RepUnit> rep;
        rep.reserve(units.size());
        for (const UnitRow& u : units) rep.push_back({u.type, u.named_hero, u.tactical_health, u.ranking});
        e.representative_icon = session_ui_.panels.feed->representative_icon(rep);
    }
    // 0x2efb40 groups by type key. Use load order as on the reinforcement pad.
    if (!land) std::stable_sort(units.begin(), units.end(), [](const UnitRow& a, const UnitRow& b) { return a.type < b.type; });
    std::vector<objects::TypeIndex> types;
    std::vector<game::FleetTooltipGroup> groups;
    for (const UnitRow& u : units) {
        const auto t = static_cast<objects::TypeIndex>(u.type);
        const auto at = std::find(types.begin(), types.end(), t);
        if (at != types.end()) {
            ++groups[static_cast<size_t>(at - types.begin())].count;
            continue;
        }
        types.push_back(t);
        game::FleetTooltipGroup gr;
        gr.count = 1;
        gr.pop = t < data_.types.size() ? data_.types.get_int(t, "Population_Value") : 0;
        gr.icon = t < ui_.hud_types.size() ? ui_.hud_types[t].icon_name : std::string();
        gr.known = known;
        gr.stealth = u.hidden;
        groups.push_back(std::move(gr));
    }
    const game::FleetTooltip s = game::fleet_tooltip_summary(owner_entry->faction_name, land, groups, all_raid, all_stealth);
    const auto text = [this](const std::string& k) {
        const std::u16string* t = ui_.text.find(k);
        return t ? ui::gui_unescape(ui::utf16_to_utf32(*t)) : ui::utf8_to_utf32(k);
    };
    e.header = text(s.title);
    e.population = s.total;
    e.icon = "fleet_stacks_0" + std::to_string(ui::fleet_stack_layers(static_cast<uint32_t>(units.size()))) + ".tga";
    e.icon_tint = panel_faction_rgba(*panels, owner, false, ui::Rgba8{});
    for (const std::string& b : s.badges) e.badges += (e.badges.empty() ? U"" : U", ") + text(b);
    for (const game::FleetTooltipCell& c : s.cells) e.cells.push_back({c.icon, ui::utf8_to_utf32(c.label), c.stealth});
    return e;
}

}  // namespace alamo_game_app
