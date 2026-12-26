// alamo_game App: galactic / tactical HUD frame building (split from game_main.cpp).
#include "game_app.hpp"

#include <utility>

#include "battle_load.hpp"
#include "bench_threaded.hpp"

namespace alamo_game_app {

// ------------------------------------------------------------------------------------------------ HUD frames
ui::AdvisorMovieFrame App::advisor_movie_frame() const {
    const int* cb = advisor_movie_.commandbar_offset();
    return {advisor_loop_shown() ? static_cast<int32_t>(kAdvisorPage) : -1, advisor_movie_.alpha(),
            {static_cast<float>(cb[0]), static_cast<float>(cb[1])}};
}

void App::capture_galactic_view() {
    if (auto* live = session_ ? nullptr : game::live_session_host_ptr(session_ui_.live_sim)) {  // #2068 the owner captures
        (void)game::set_dedicated_campaign_preview(*live, session_ui_.panels.preview, session_ui_.panels.preview_planet);
        return;
    }
    if (!session_ || !gview_.attached()) return;
    game::GalacticSessionCaptureInputs in;
    in.data = &data_;
    in.hud_types = ui_.hud_types;
    in.preview_kind = session_ui_.panels.preview;
    in.preview_planet_id = session_ui_.panels.preview_planet;
    gview_.capture_session(*session_, in);
}

ui::Rgba8 App::panel_faction_rgba(const render::GalacticPanelSnapshot& panels, int32_t player, bool text, ui::Rgba8 fallback) const {
    const render::GalacticRgba8 fb{fallback.r, fallback.g, fallback.b, fallback.a};
    const render::GalacticRgba8 c = text ? panels.diplomacy.text_color_of(player, fb)
                                         : panels.diplomacy.map_color_of(player, fb);
    return {c.r, c.g, c.b, c.a};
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
    if (!text && player >= 0 && simplified_colors_now()) {  // #468: <Color> goes through the 0x33e340 lookup; Display_Font_Color does not
        const auto simple = render::simplified_owner_colors(g, local_player(), simplified_colors());
        if (static_cast<size_t>(player) < simple.size() && simple[static_cast<size_t>(player)]) c = *simple[static_cast<size_t>(player)];
    }
    auto to8 = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return {to8(c.x), to8(c.y), to8(c.z), 255};
}

bool App::simplified_colors_now() const {
    if (!session_)  // #2045: dedicated play has the option only (the tutorial's marked player is the owner's story state)
        return game::live_session_host_ptr(session_ui_.live_sim) && local_player() >= 0 && menu_.options.gameplay.simplified_colors;
    if (local_player() < 0) return false;  // 0x33e340 [H]: only with a local player
    if (menu_.options.gameplay.simplified_colors) return true;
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
    if (!session_) {  // #2045: dedicated campaign play; the owner rebuilds the galactic palette (battle colours stay)
        auto* live = game::live_session_host_ptr(session_ui_.live_sim);
        const render::SimplifiedColors sc = simplified_colors();
        if (live && live->campaign_poll() && gview_.attached() && sc.on != gview_.simplified_on())
            (void)game::set_dedicated_campaign_simplified_colors(*live, sc);
        return;
    }
    const render::SimplifiedColors sc = simplified_colors();
    const galactic::GalacticSim* g = session_->galaxy();
    if (g && gview_.attached() && gview_.set_simplified_colors(*g, sc)) capture_galactic_view();
    if (!bview_.active()) {
        session_ui_.battle.battle_simplified.reset();
        return;
    }
    const bool campaign = g && session_->spec().kind != SessionKind::Skirmish;
    const bool on = sc.on && campaign;
    if (session_ui_.battle.battle_simplified == on) return;  // rebuilt only when the flag changes (or on battle start)
    session_ui_.battle.battle_simplified = on;
    // #1537: campaign tactical battles take Factions.xml <Color> (or #468 Player_Color / Enemy_Color when simplified);
    // skirmish keeps the lobby's MP_Color_* palette.
    bview_.set_owner_display_colors(campaign ? render::battle_owner_display_colors(*g, faction_colors_, local_player(), sc)
                                             : std::vector<std::optional<materials::float4>>{});
}

bool App::local_benefits_from_corruption(const galactic::GalacticSim& g) const {
    return benefits_from_corruption(g, local_player());
}

void App::set_planet_map(bool open) {
    // §1.1 condition 2: no FoC ability dialog (corruption, sabotage, black market / slice, hack) open. A refused open does
    // nothing (no sound, no text).
    const bool dialog = session_ui_.panels.special_open() || info_ui_.dialogs.slice_open();
    if (open && (screen() != Screen::Galactic || session_ui_.planet_map_open || dialog || !gview_.camera().zoomed() ||
                 !planet_map_allowed(galactic_panels().get(), session_ui_.selected_planet, local_player()))) return;
    session_ui_.planet_map_open = open;
    session_ui_.planet_map_planet = open ? session_ui_.selected_planet : 0u;
    if (session_ui_.panels.feed) session_ui_.panels.feed->close_map();
}

// GALACTIC_DIALOGS §9.2: IDD_PLANET_INFO from the planet TYPE (static XML text); no live sim state and no
// REMAINING_GAPS §6.3 gating (the original shows the same dialog for enemy, fogged or stealthed planets). Only the name
// colour reveals the owner: the owner faction's Factions.xml <Display_Font_Color>, white when unowned or neutral.
// IDC_PLANET_ICON = the planet type's portrait (render::PlanetPortraits, "planet_portrait:<type>"); planet_overlay "" =
// load_overlay.tga.
ui::PlanetInfoData App::planet_info_data(const render::GalacticPanelSnapshot& panels, PlanetIndex row) const {
    ui::PlanetInfoData d;
    const auto* ps = panels.planets.at(row);
    if (!ps) return d;
    planet_type_info(d, ps->type < data_.types.size() ? static_cast<objects::TypeIndex>(ps->type) : objects::kNone);
    if (d.name.empty() && !ps->row_name.empty()) d.name = ui::utf8_to_utf32(ps->row_name);
    if (const auto* pe = panels.diplomacy.find_player(ps->owner); pe && !pe->neutral) {
        // <Display_Font_Color> (faction +0xb8..+0xc4, GALACTIC_DIALOGS §9.2 [H]), was <Color>.
        d.name_color = panel_faction_rgba(panels, ps->owner, true, d.name_color);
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
    d.map_icon = available_map_icon(*data_.files, ui::planet_info_map_icon(field("Land_Tactical_Map")));
}

// QA U1: the place a battle is fought at, localized; a skirmish map's planet type (_MP_SPACE_KUAT -> Kuat). "" when
// unknown: never the map file name.
const SessionSpec* App::running_spec() const {
    if (session_) return &session_->spec();
    const auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    return live ? &live->spec() : nullptr;
}

App::BattlePlace App::battle_place(PlanetIndex planet) const {
    if (!running_spec()) return {};
    const SessionSpec& spec = *running_spec();  // #2068 dedicated play too
    if (spec.kind == SessionKind::Skirmish) {
        const auto& rules = data_.rules;
        const std::string& map_planet = session_ ? session_->skirmish_map_planet() : session_ui_.live_story.state.skirmish_map_planet;
        const uint32_t t = rules.find_type(game::skirmish_map_planet_type(rules, spec.skirmish_map, map_planet));
        return {t, t < data_.types.size() ? type_label(data_, ui_.text, t) : std::u32string()};
    }
    const auto panels = galactic_panels();
    const auto* ps = panels ? panels->planets.at(planet) : nullptr;
    if (!ps) return {};
    return {ps->type, planet_label(data_, ui_.text, *panels, planet)};
}

// #1250 (GALACTIC conflict state 1 -> 2 -> 3, 0x2be640 [H]): after the Fight answer the galactic camera dollies to the
// conflict planet (GalacticCameraController::start_battle_dolly: GMC_Battle_Zoom_Time of wall time, the fade to black
// from GMC_Battle_Fade_Time before its end) and the battle starts when it ends. The conflict waits for it: the sim is
// held (SimHold::BattleZoom), then the load screen opens as before. [port] A planet not drawn (no pick sphere) skips it.
bool App::start_battle_dolly(PlanetIndex planet) {
    const auto panels = galactic_panels();
    const auto* ps = panels ? panels->planets.at(planet) : nullptr;
    if (!ps || ps->id == 0 || screen() != Screen::Galactic) return false;
    const uint32_t id = ps->id;
    for (const ui::PickSphere& s : gview_.pick_items())
        if (s.kind == ui::PickKind::Planet && s.id == id) {
            gview_.camera().start_battle_dolly(s.center);
            std::printf("battle dolly: to planet %u\n", planet);
            return true;
        }
    return false;
}
bool App::dolly_done() { return gview_.camera().battle_dolly_done(); }
void App::end_battle_dolly() {
    gview_.camera().end_battle_dolly();
}

// QA t16 (legacy docs/re/UI.md §5.1 step 1, §5.2): fills the load dialog from the planet type's text, as IDD_PLANET_INFO (GALACTIC_DIALOGS
// §9.2) [inferred: the same fields; the fill function of the load dialog is not traced field by field]. The sim
// is held until it has been presented (end_load_intro_frame); no load moved off this thread.
bool App::open_battle_load(PlanetIndex planet, bool space, bool mission) {
    if (ui_.load.is_open()) return true;
    const SessionSpec* spec = active_spec();  // #2039: dedicated play has no inline session
    if (!spec) return false;
    const bool skirmish = spec->kind == SessionKind::Skirmish;
    BattlePlace place = battle_place(planet);
    ui::PlanetInfoData d;
    const auto panels = galactic_panels();
    if (skirmish) {
        if (place.type != galactic::kNoIndex) planet_type_info(d, place.type);
        apply_skirmish_map(d, *data_.files, spec->skirmish_map);
    } else if (panels) {
        d = planet_info_data(*panels, planet);
        if (place.type < data_.rules.types.size())
            d.planet_icon = render::planet_portrait_name(data_.rules.types[place.type].name);
        // legacy docs/re/UI.md §5.1 step 1: IDD_PLANET_INFO's land map would show the wrong place in space
        // [inferred: Space_Tactical_Map, hidden when its .dds does not exist].
        if (space && place.type < data_.types.size())
            d.map_icon = available_map_icon(*data_.files, ui::planet_info_map_icon(data_.types.get_string(place.type, "Space_Tactical_Map")));
    }
    ui::LoadScreenInfo info;
    info.planet_name = std::move(place.name);
    // #1040 (0x8f6c0 [H]): outside a mission the title is "%s %s" of TEXT_PREPARE_FOR_LAND_BATTLE / _SPACE_BATTLE ("Land
    // Battle at") and the planet's name, by the battle's mode (skirmishes included).
    if (!mission)
        if (const std::u16string* s = ui_.text.find(space ? "TEXT_PREPARE_FOR_SPACE_BATTLE" : "TEXT_PREPARE_FOR_LAND_BATTLE"))
            info.title_prefix = ui::utf16_to_utf32(*s);
    // #1149 (0x8f6c0 [H]): a galactic battle's title takes the planet owner's faction <Display_Font_Color> (the Neutral
    // faction's too, unlike Planet Info); a skirmish has no battle planet there and stays white.
    if (!skirmish && panels)
        if (const auto* ps = panels->planets.at(planet); ps && panels->diplomacy.find_player(ps->owner))
            info.title_color = panel_faction_rgba(*panels, ps->owner, true, info.title_color);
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
    info.place = !skirmish || place.type != galactic::kNoIndex;  // 0x8f6c0: no battle planet, no fill (the rc's text stays; TR's map-only skirmishes)
    info.begin_button = !spec->attract;  // OI host: the attract demo starts as soon as it is loaded
    const ui::LoadScreenKind kind = ui::battle_load_screen(mission, skirmish, space);  // legacy docs/re/UI.md §5.1 "Which dialog"
    info_ui_.screens.close_planet_info();  // GALACTIC_DIALOGS §9.4: IDD_PLANET_INFO never survives into a battle
    ui_.load.set_progress_source([this] { return bview_.active() ? bview_.load_progress() : 0.0f; });
    if (!ui_.load.open(ui_.gui, kind, info)) return false;
    audio_.music(MusicScene::LoadScreen, local_faction());
    if (session_) {
        session_ui_.transition.load_opened(session_->host().frame());
    } else {
        session_ui_.transition.load_opened(session_ui_.live_story.state.host_frame);  // #2039: the published frame
    }
    return true;
}

// After each presented frame: the hold ends once the dialog has been drawn complete (its textures and the planet portrait
// are uploaded over the first frames) or after 30 frames. Also: a Fight answer that never became a battle (the
// conflict was dropped or auto-resolved instead) closes the load screen again.
void App::end_load_intro_frame() {
    if (session_ui_.transition.intro()) {
        bool pending = false;
        for (const auto& e : ui_.pages.entries()) pending = pending || (e.width == 0 && !e.failed);
        if (const auto shown = session_ui_.transition.present(pending))
            std::printf("load screen: %u frames presented before the blocking load\n", shown);
        return;
    }
    // #2062: dedicated play reads the owner's published frame (no battle pushed: the take_battle_enter step holds none)
    const auto* live = session_ ? nullptr : game::live_session_host_ptr(session_ui_.live_sim);
    bool stale = live && !live->in_battle() && !bview_.active() &&
                 session_ui_.transition.stale(session_ui_.live_story.state.host_frame);
    if (screen() == Screen::Galactic && ui_.load.is_open() && session_ && !session_->in_battle() &&
        session_ui_.transition.stale(session_->host().frame())) {
        stale = true;
    }
    if (stale && screen() == Screen::Galactic && ui_.load.is_open()) {
        ui_.load.close();
        audio_.music(MusicScene::Galactic, local_faction());
    }
}

void App::build_galactic_hud(ui::GalacticHudFrame& f, std::vector<ui::GalacticPlanetInfo>& planets) {
    const uint32_t w = targets_.width, h = targets_.height;
    const auto panels = galactic_panels();
    f.view = ui::make_view(gview_.camera_params(w, h), w, h);
    f.objectives_open = session_ui_.presenter.objectives_shown();  // ENABLE_OBJECTIVE_DISPLAY
    // ui4 t04 (GALACTIC_PLANET_MAP §1.3): closed when the close-up or the selection ends, another planet is selected, or a
    // foreign planet's ground can no longer be seen (the per-frame check of 0x3e4cb0).
    if (session_ui_.planet_map_open) {
        const bool zoomed = gview_.camera().zoomed();
        const game::MapCloseStep step =
            game::planet_map_close_step(zoomed, session_ui_.selected_planet, session_ui_.planet_map_planet,
                                        planet_map_allowed(panels.get(), session_ui_.selected_planet, local_player()));
        if (step.close) set_planet_map(false);
        if (step.zoom_out) gview_.camera().zoom_out();
    }
    game::GalacticHudView view;
    view.selected_planet = session_ui_.selected_planet;
    view.map_open = session_ui_.planet_map_open;
    view.send_marker = [this](game::MapMarkerSend e) { submit(commands::ev::set_marker_id(e.object, e.marker), false); };
    view.simplified_colors = panels ? panels->diplomacy.simplified_colors : simplified_colors_now();
    view.selected_fleet = !session_ui_.orders.selection().empty() ? session_ui_.orders.selection().front() : 0u;
    view.selection = session_ui_.orders.selection();
    view.local_player = local_player();
    view.hero_filter = (ui_.galactic_hud.filter_bits() & ui::kFilterHero) != 0;
    view.name = [this](uint32_t id, std::string_view fallback) { return session_ui_.panels.displayed_object_name(id, fallback); };
    std::vector<game::GalacticHudPlanet> shown;
    shown.reserve(gview_.frame().planets.size());
    auto to8 = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    for (const render::GalacticPlanetSnap& p : gview_.frame().planets) {
        if (!(p.flags & render::kGalPlanet) || (p.flags & render::kGalHidden) || p.id == objects::kNoObjectId) continue;
        shown.push_back({p.row, p.id, p.type, p.position, gview_.planet_radius(p.type),
                         {to8(p.team_color.x), to8(p.team_color.y), to8(p.team_color.z), 255},
                         p.control, p.starbase_level, p.ground_level, (p.flags & render::kGalFogged) != 0,
                         (p.flags & render::kGalInBattle) != 0});
    }
    view.zoomed = gview_.camera().zoomed();
    view.pause_requested = pause_requested_now();
    if (session_ && session_->paused()) view.paused_orders = session_->pending_orders(local_player());
    const auto land = session_ui_.panels.feed->fill_from_snapshot(panels, shown, std::move(view), planets, f);
    f.alternate_mouse = session_ui_.orders.alternate_mouse();
    f.faction_alt = ui_.faction_alt();
    f.shells_loaded = ui_.galactic_shells_ok;
    for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
        if (s.model_name.find("organize") != std::string::npos) {
            ui_.galactic_shells.set_visible(s.component, f.organize_open && !session_ui_.planet_map_open);
            if (land.alternate >= 0) ui_.galactic_shells.set_alt(s.component, land.alternate);
            ui_.galactic_shells.set_mesh_alpha(s.component, "land_art_ALT", land.alpha);
        }
    if (f.advanced_map_open) f.planet_map.images = &hud_images_;
    if (f.advanced_map_open != ui_.map_shell_open) {
        ui_.map_shell_open = f.advanced_map_open;
        for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
            if (static_cast<size_t>(s.component) < ui_.components.size() && ui_.components[s.component].name == "map_shell")
                ui_.galactic_shells.set_visible(s.component, ui_.map_shell_open);
        ui_.galactic_shells.apply(ui_.galactic_hud.layout());
    }
    // GALACTIC_DIALOGS §1 banner, §2.1 holocron flash, screen text ([port] each line 6 s, the last second fading).
    if (session_ui_.transition.choosing()) {
        f.battle.active = true;
        f.battle.single = session_ui_.transition.prompt.story_pending;
        f.battle.space = !session_ui_.transition.prompt.land;
        f.battle.planet = session_ui_.transition.prompt.planet_name;
        f.battle.left = {session_ui_.transition.prompt.left.icon, session_ui_.transition.prompt.left.units, static_cast<int32_t>(session_ui_.transition.prompt.left.stacks)};
        f.battle.right = {session_ui_.transition.prompt.right.icon, session_ui_.transition.prompt.right.units, static_cast<int32_t>(session_ui_.transition.prompt.right.stacks)};
    }
    f.holocron_flash = session_ui_.holocron_flash;
    session_ui_.screen_text.clear();
    // t47 [port]: GALACTIC_DIALOGS §3.1 posts the red result line and opens the battle-end screen in one step; the screen fills
    // the view and the line would sit on its header, so the line waits (clock held) and shows for its 6 s once the screen closes.
    if (session_ui_.transition.end_open())
        for (ScreenLine& l : session_ui_.screen_lines) l.at = now_s_;
    std::erase_if(session_ui_.screen_lines, [this](const ScreenLine& l) { return now_s_ - l.at > 6.0; });
    for (const ScreenLine& l : session_ui_.screen_lines) {
        if (session_ui_.transition.end_open()) break;
        const double left = 6.0 - (now_s_ - l.at);
        session_ui_.screen_text.push_back({l.text, l.color, static_cast<uint8_t>(std::clamp(left, 0.0, 1.0) * 255.0)});
    }
    // build_story_text appends these after the last wrapped transmission row.
    f.time = now_s_;
    f.cursor_px = {static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y())};
    f.dialog_has_focus = ui_.gui.has_focus();
    // HUD_GAPS §6: no galactic hover (planet rings, tooltips) under an open GUI dialog (the story dialog).
    if (ui_.gui.hit(controls_.world.mouse_x(), controls_.world.mouse_y()) || bench_active()) f.cursor_px = {-1.0e6f, -1.0e6f};  // BM2a: no hover
    if (ui_.debug_hud_hit(false, controls_.world.mouse_x(), controls_.world.mouse_y())) {
        std::printf("hud hit: galactic shells visible:");
        for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
            if (s.visible && static_cast<size_t>(s.component) < ui_.components.size())
                std::printf(" %s", ui_.components[s.component].name.c_str());
        std::printf(" (planet %u, selection %zu)\n", session_ui_.selected_planet, session_ui_.orders.selection().size());
    }
}

void App::build_tactical_hud() {
    const auto hf0 = Clock::now();
    const uint32_t w = targets_.width, h = targets_.height;
    auto& hud = session_ui_.battle.hud;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    const auto pub = bview_.latest_publication();
    const auto hc = pub ? published_hud_copy(*pub) : nullptr;
    if ((bench_live_battle() || !session_) && hc && hc->has_full_data()) {
        // Decision B / #1924: Full tactical HUD built strictly from immutable PublishedSnapshot + BattleView::StartInfo
        // with zero live GameSession / TacticalBattle / GalacticSim / ObjectStore reads.
        const auto& si = bview_.start_info();
        ui::TacticalHudFrame hf;
        hf.world.view = ui::make_view(bview_.camera_params(w, h), w, h);
        hf.world.land = !bview_.space();
        hf.world.local_player = local_player();
        if (si.bounds.max.x - si.bounds.min.x < 1.0e5f) {
            const ui::RadarFieldPaint box = radar_world_box();
            hf.map_min_x = box.min_x;
            hf.map_min_y = box.min_y;
            hf.map_max_x = box.max_x;
            hf.map_max_y = box.max_y;
        }
        if (si.standalone) {
            const game::SkirmishMapLabel l = game::skirmish_map_label(si.skirmish_map);
            const std::u16string* str = l.key.empty() ? nullptr : ui_.text.find(l.key);
            hf.planet_name = str ? ui::utf16_to_utf32(*str) : ui::utf8_to_utf32(l.fallback);
        } else if (si.battle_planet_type < data_.types.size()) {
            hf.planet_name = type_label(data_, ui_.text, static_cast<objects::TypeIndex>(si.battle_planet_type));
        } else if (!si.battle_planet_map_name.empty()) {
            hf.planet_name = ui::utf8_to_utf32(si.battle_planet_map_name);
        }
        hf.faction_alt = ui_.faction_alt();
        hf.shells_loaded = ui_.tactical_shells_ok;
        hf.time = now_s_;
        hf.cursor_px = {static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y())};
        hf.drag_select = controls_.world.button(ui::Button::Left).dragging && !hud.input.dragged();
        hf.drag_rect = controls_.world.button(ui::Button::Left).drag;
        if (hf.drag_select) {
            const ui::Rgba8 box = hud_consts_.use_neutral_ui_color ? hud_consts_.neutral_ui_color : si.local_drag_color;
            hf.drag_colors = hud.drag_colors(box);
        }
        auto& units = hud.units;
        const auto& sel = session_ui_.orders.selection();
        ui::hud_units_from_frame(bview_.frame(), sel, {}, 0, [this](objects::TypeIndex t) { return bview_.type_radius(t); }, units);
        {
            const std::vector<render::SnapshotObject>& fo = bview_.frame().objects;
            size_t k = 0;
            for (ui::HudUnit& u : units) {
                while (k < fo.size() && static_cast<uint32_t>(fo[k].id) < u.id) ++k;
                if (k < fo.size() && static_cast<uint32_t>(fo[k].id) == u.id)
                    u.has_box = bview_.world_box(fo[k], u.box_center, u.box_axes);
                u.fog_ghost = u.fog_hidden && bview_.has_fog_ghost(static_cast<objects::ObjectId>(u.id));
            }
        }
        tactical_hover(hf, nullptr);
        game::TacticalHudStaticInfo sinfo;
        sinfo.standalone = si.standalone;
        sinfo.selection_colors = si.selection_colors;
        sinfo.space_selection_blobs = si.space_selection_blobs;
        sinfo.land_selection_blobs = si.land_selection_blobs;
        sinfo.land_garrison_selection_blobs = si.land_garrison_selection_blobs;
        sinfo.types = &data_.types;
        sinfo.hud_types = ui_.hud_types;
        sinfo.interface_hidden = session_ui_.battle.interface_hidden;
        sinfo.objectives_hidden = hud.objectives_hidden();  // #2045: the O key / ENABLE_OBJECTIVE_DISPLAY state
        sinfo.reinforce_selected = session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement);
        sinfo.beacon_ready = session_ui_.battle.targeting.beacon_ready(hud.since_beacon(now_s_), ui_.tactical_config.beacon_delay_s);
        sinfo.beacon_selected = session_ui_.battle.targeting.picks().is(game::WorldPick::Beacon);
        sinfo.movie_mode = cine().cam.state() == BattleCam::State::Movie;
        sinfo.tsw_pressed = session_ui_.battle.tsw_pressed;
        ui_.published_hud_reader.fill_full(*hc, hud_consts_, sinfo, units, hf);
        if (ui_.published_hud_reader.buy_bar_behind_camera()) ++totals_.tactical.buy_bar_hidden;
        battle_overlays_.waypoints(hf, bview_.draws_waypoint_lines());
        hf.paused = pause_requested_now();  // #2045
        hf.dialog_has_focus = ui_.gui.has_focus();
        update_radar();
        hf.radar_image = radar_.picture(session_ui_.battle.radar);
        hf.radar_settings = &radar_.settings;
        hf.has_radar_pivot = true;
        hf.radar_pivot = bview_.camera().look_at();
        hf.radar_neutral = [factions = si.owner_factions, neutral = si.neutral_faction](int32_t owner) {
            if (owner < 0 || static_cast<size_t>(owner) >= factions.size()) return true;
            return factions[static_cast<size_t>(owner)] == neutral;
        };
        hf.radar_neutral_color = si.radar_neutral_color;
        hf.radar_event_models = ui_.radar_models_ok;
        auto& observers = session_ui_.battle.observers;
        observers.age_radar(dt_);
        battle_overlays_.regions([hc](int32_t owner) { return hc->is_enemy(owner); }, bview_.frame().objects,
                                 local_player(), !bview_.space(), ui_.tactical_hud.reinforce_list_open(),
                                 session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement), now_s_);
        const auto pv = pub ? published_pick_view(*pub) : nullptr;
        observers.fill_published(pv.get(), local_player(),
                       [this](objects::TypeIndex type) { return type_label(data_, ui_.text, type); }, hf);
        hf.reticles = &ui_.tactical_config.reticles;
        hf.images = &hud_images_;
        hf.advisor = advisor_movie_frame();
        hf.object_tooltip.clear();
        if (hover_ship() != 0) {
            const auto type_name = [this](uint32_t t) -> std::u32string {
                if (t >= data_.types.size()) return {};
                const auto ti = static_cast<objects::TypeIndex>(t);
                if (const std::string_view id = data_.types.get_string(ti, "Text_ID"); !id.empty())
                    if (const std::u16string* str = ui_.text.find(id)) return ui::utf16_to_utf32(*str);
                return ui::utf8_to_utf32(t < ui_.hud_types.size() ? ui_.hud_types[t].name : std::string());
            };
            for (const ui::HudUnit& u : units) {
                if (u.id != hover_ship() || u.fog_hidden || u.stealthed) continue;
                ui::ObjectTooltipInfo info;
                info.name = type_name(u.type);
                info.health = u.health;
                std::vector<std::u32string> inside;
                for (const ui::HudUnit& k : units)
                    if (k.contained && hc->contained_by(k.id) == u.id) inside.push_back(type_name(k.type));
                info.contents = ui::group_tooltip_contents(inside);
                ui::ObjectTooltipWords words;
                if (const std::u16string* str = ui_.text.find("TEXT_CONTAINS")) words.contains = ui::utf16_to_utf32(*str);
                if (const std::u16string* str = ui_.text.find("TEXT_FLAGSHIP")) words.flagship = ui::utf16_to_utf32(*str);
                hf.object_tooltip = ui::object_tooltip_lines(info, words);
                hf.object_tooltip_bar = info.hardpoint;
                hf.object_tooltip_health = info.health;
            }
        }
        ft_.hud_feed += static_cast<float>(ms_since(hf0));
        const auto hb0 = Clock::now();
        ui_.tactical_hud.build(hf, units, ui_.hud_types);
        ft_.hud_build += static_cast<float>(ms_since(hb0));
        if (ui_.tactical_hud.palette_closed()) observers.palette(0);
        if (ui_.tactical_hud.stats().reticles > 0) ++totals_.tactical.reticle_frames;
        return;
    }
#endif
    // #2069: dedicated play before the owner's first full copy: no HUD this frame (the inline path has no session)
    if (!session_) return;
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const auto live = sim::live_battle_view(battle());  // providers borrow it through TacticalHud::build
    const sim::BattleReadView* view = live ? &*live : nullptr;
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
        if (view && view->battle_request()->info.planet < g->planets().size()) {
            const auto planet = view->battle_request()->info.planet;
            const uint32_t pt = display_planet_type(*g, planet);
            hf.planet_name = pt != g->planets()[planet].type && pt < data_.types.size()
                                 ? type_label(data_, ui_.text, static_cast<objects::TypeIndex>(pt))
                                 : planet_label(data_, ui_.text, *g, planet);
        }
    std::vector<ui::HudObjective> objectives;
#if defined(ALAMO_SIM_HAVE_STORY) && defined(ALAMO_UI_HAVE_LUA)
    if (const sim::StorySession* story = session_ ? session_->host().story() : nullptr)
        if (const lua::StoryModel* m = story->tactical_model()) objectives = ui::hud_objectives(*m);
#endif
    hf.faction_alt = ui_.faction_alt();
    hf.shells_loaded = ui_.tactical_shells_ok;
    hf.time = now_s_;
    hf.cursor_px = {static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y())};
    // Drag-select box: the world-owned left drag that OrderTranslator box-selects on release (same rect and threshold).
    hf.drag_select = controls_.world.button(ui::Button::Left).dragging && !hud.input.dragged();  // #1291 a setup drag is no box
    hf.drag_rect = controls_.world.button(ui::Button::Left).drag;
    if (hf.drag_select) {  // #734 0x02ee40: the box colour; the fill's alpha flickers by 0..0.12 per update [port: per frame]
        ui::Rgba8 box = hud_consts_.neutral_ui_color;
        if (!hud_consts_.use_neutral_ui_color)
            if (const galactic::GalacticSim* g = galaxy()) box = faction_rgba(*g, local_player(), false, box);
        hf.drag_colors = hud.drag_colors(box);
    }
    auto& units = hud.units;
    const auto& sel = session_ui_.orders.selection();
    // ui asks 3 / 4: the bracket radius from the model's bounding sphere x scale; one unit icon per squadron / unit.
    ui::hud_units_from_frame(bview_.frame(), sel, {}, 0, [this](objects::TypeIndex t) { return bview_.type_radius(t); }, units);
    {  // #1121 (0x2e7fd0 [H]): each record's anchor from the drawn model's box (both lists ascending id)
        const std::vector<render::SnapshotObject>& fo = bview_.frame().objects;
        size_t k = 0;
        for (ui::HudUnit& u : units) {
            // #1238: a base shield's radar range shows while it is on.
            if (view) u.shield_on = view->base_shield_on(static_cast<objects::ObjectId>(u.id));
            while (k < fo.size() && static_cast<uint32_t>(fo[k].id) < u.id) ++k;
            if (k < fo.size() && static_cast<uint32_t>(fo[k].id) == u.id) u.has_box = bview_.world_box(fo[k], u.box_center, u.box_axes);
            // #1069: a fog-hidden object the renderer draws as a fog ghost keeps its radar blip (ui::radar_blip_shown).
            u.fog_ghost = u.fog_hidden && bview_.has_fog_ghost(static_cast<objects::ObjectId>(u.id));
        }
    }
    tactical_hover(hf, bview_.space() ? view : nullptr);
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;  // ascending id
    const auto drawn = hud.objects(objs);
    {
        game::TacticalHudView v;
        v.local_player = local_player();
        v.space = bview_.space();
        v.standalone = session_ && session_->spec().kind == SessionKind::Skirmish;  // #1094
        // #1603: ground cargo stays in orbit, outside the space battle's reinforcement pool.
        if (v.space && !v.standalone && ui_.tactical_hud.reinforce_list_open() && session_ && session_->battle()) {
            const auto& conflicts = session_->battles()->conflicts();
            const auto planet = conflicts.active_request().info.planet;
            if (const auto* g = galaxy())
                for (const auto unit : conflicts.orbit_cargo(planet, v.local_player))
                    v.orbit_cargo_types.push_back(g->store().type(unit));
        }
        v.view_active = bview_.active();
        v.objects = drawn;
        v.selection = sel;
        v.controls_locked = story_controls_locked();
        v.fleet_groups_option = session_ && session_->spec().fleet_groups;
        v.show_path_lines = menu_.options.camera.show_path_lines;
        v.ground = !bview_.space() && bview_.scene() ? &bview_.scene()->map() : nullptr;
        v.now_s = now_s_;
        v.types = &data_.types;
        v.hud_types = ui_.hud_types;
        v.consts = &hud_consts_;
        game::HudControlGroups groups;
        if (session_ && v.local_player >= 0)
            for (uint8_t key = 0; key < groups.size(); ++key)
                groups[key] = session_->host().control_group(static_cast<uint8_t>(v.local_player), key);
        // [port: Gabriel 2026-12-04] #157: an object's galactic unit (its battle participant's) name, the player's own
        // (pending renames included). A company's members share its name.
        if (view && galaxy())
            v.unit_name = [this, view, g = galaxy()](uint32_t id) -> std::u32string {
                const auto gid = view->galactic_unit(static_cast<objects::ObjectId>(id));
                if (gid == objects::kNoObjectId) return {};
                const objects::ObjectHandle h = g->store().find(gid);
                return g->store().alive(h) ? ui::utf8_to_utf32(session_ui_.panels.displayed_object_name(*g, h)) : std::u32string();
            };
        v.interface_hidden = session_ui_.battle.interface_hidden;
        v.reinforce_selected = session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement);
        v.beacon_ready = session_ui_.battle.targeting.beacon_ready(hud.since_beacon(now_s_), ui_.tactical_config.beacon_delay_s);
        v.beacon_selected = session_ui_.battle.targeting.picks().is(game::WorldPick::Beacon);
        v.movie_mode = cine().cam.state() == BattleCam::State::Movie;
        v.faction_icon = space_weapon_faction_icon(local_faction());
        if (bview_.space() && battle()) space_weapon(v.space_weapon_icon, v.space_weapon_ready);
        v.tsw_pressed = session_ui_.battle.tsw_pressed;
        const bool measure = bench_live_battle() && driver_.bench.ticked && (opt_.frame_policy != "shared" || opt_.crc_every == 1);
        HudCopySample sample;
        if (measure) {
            sample.tick = session_->host().frame();
            sample.verify = opt_.crc_every == 1;
        }
        hud.step(view, galaxy(), tm ? &tm->primary() : nullptr, std::move(v), hf, std::move(objectives), groups, measure ? &sample : nullptr);
        if (measure) {
            ft_.hud_copy = sample.ms;
            ft_.hud_bytes = sample.bytes;
            if (sample.ms <= 0 || (sample.verify && !sample.matched)) bench_fail("missing or divergent tactical HUD copy");
        }
        if (hud.feed().buy_bar_behind_camera()) ++totals_.tactical.buy_bar_hidden;
        battle_overlays_.waypoints(hf, bview_.draws_waypoint_lines());
    }
    // Pause look, radar picture (fog of war).
    hf.paused = pause_requested_now();
    hf.overview = ui::overview_hides_interface(bview_.camera());
    hf.dialog_has_focus = ui_.gui.has_focus();
    update_radar();
    hf.radar_image = radar_.picture(session_ui_.battle.radar);
    hf.radar_settings = &radar_.settings;
    hf.has_radar_pivot = true;
    hf.radar_pivot = bview_.camera().look_at();
    // #1069 (0x35b4d0 [H]): a neutral owner's radar icons take the Neutral faction's <Color> (FoC 100, 100, 100).
    if (const galactic::GalacticSim* g = galaxy()) {
        hf.radar_neutral = [g](int32_t owner) {
            if (owner < 0 || static_cast<size_t>(owner) >= g->players().size()) return true;
            return g->players()[static_cast<size_t>(owner)].faction == g->rules().neutral_faction();
        };
        hf.radar_neutral_color = faction_rgba(*g, -1, false, hf.radar_neutral_color);
    }
    hf.radar_event_models = ui_.radar_models_ok;  // the event .alo models go through ui_.radar_drawer (Models2 step)
    auto& observers = session_ui_.battle.observers;
    observers.age_radar(dt_);
    battle_overlays_.regions(view, objs, local_player(), !bview_.space(),
                             ui_.tactical_hud.reinforce_list_open(), session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement), now_s_);
    if (view && tm) {
        const uint64_t f = tm->frame();
        if (session_ui_.battle.observers_change_frame != f) {
            session_ui_.battle.observers_change_frame = f;
            observers.capture_changes(*view, drawn, local_player(), radar_.settings, [this](uint32_t type) {
                if (type >= data_.types.size()) return std::string{};
                // ledger: consumes GameObjectType.End_Control_Transition_Radar_Event
                return std::string(ascii_trim(data_.types.get_string(type, "End_Control_Transition_Radar_Event")));
            });
        }
    }
    observers.fill(view, tm ? &tm->primary() : nullptr, local_player(),
                   [this](objects::TypeIndex type) { return type_label(data_, ui_.text, type); }, hf);
#ifdef ALAMO_UI_HAVE_ABILITIES
    // Command bar ability buttons (special_button_NN) of the selection: S9 read-only queries between ticks.
    if (view) {
        hf.providers.abilities = [view](const ui::SelectedGroup& group, std::vector<ui::HudAbility>& out) {
            ui::group_abilities([view](int32_t id, uint8_t type) { return view->ability_display(id, type); }, group, out);
        };
    }
#endif
    hf.reticles = &ui_.tactical_config.reticles;
    hf.images = &hud_images_;
    // FIXPASS_GALACTIC §4.2: the advisor *_LOOP Bink in Movie_tactical (the HUD's own component), only while it plays.
    hf.advisor = advisor_movie_frame();
#ifdef ALAMO_UI_HAVE_ABILITIES
    // #296 bribe_display (0x2ad280 -> 0x3e3f20 [H]): during a Tactical_Bribe pick, the cost of the object under the cursor
    // when the users' bribe accepts it.
    if (view && tm && session_ui_.battle.targeting.picks().is(game::WorldPick::Ability) &&
        session_ui_.battle.targeting.picks().ability().ability_type() == tactical::abilities::kTacticalBribe) {
        tactical::QueryContext qc;
        const auto hit = ui::pick_world(tm->trees().all(), hf.world.view,
                                        ui::pixel_ray(hf.world.view, controls_.world.mouse_x(), controls_.world.mouse_y()), tactical::kSkipDead,
                                        qc, world_pick_tests());
        if (hit) {
            const float cost = view->bribe_cost(
                session_ui_.battle.targeting.picks().ability().users(), static_cast<objects::ObjectId>(hit->id));
            hf.bribe_cost = cost > 0.0f ? static_cast<int32_t>(cost) : 0;
        }
    }
#endif
    {  // #1249 the simple object tooltip (0x2ee40 / 0x39d8f0 [H]): the hovered object, any owner, not fogged or stealthed;
        // its garrison / transport contents by type. [port] the last frame's hover pick (hover_ship()); no flagship flag
        // and no hard-point line (a hovered reticle shows its ship's).
        hf.object_tooltip.clear();
        const auto type_name = [this](uint32_t t) -> std::u32string {
            if (t >= data_.types.size()) return {};
            const auto ti = static_cast<objects::TypeIndex>(t);
            if (const std::string_view id = data_.types.get_string(ti, "Text_ID"); !id.empty())
                if (const std::u16string* s = ui_.text.find(id)) return ui::utf16_to_utf32(*s);
            return ui::utf8_to_utf32(t < ui_.hud_types.size() ? ui_.hud_types[t].name : std::string());
        };
        for (const ui::HudUnit& u : units) {
            if (hover_ship() == 0 || u.id != hover_ship() || u.fog_hidden || u.stealthed || !view) continue;
            ui::ObjectTooltipInfo info;
            info.name = type_name(u.type);
            info.health = u.health;
            std::vector<std::u32string> inside;
            for (const ui::HudUnit& k : units)
                if (k.contained && view->contained_by(static_cast<objects::ObjectId>(k.id)) == static_cast<objects::ObjectId>(u.id))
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
    ft_.hud_feed += static_cast<float>(ms_since(hf0));
    const auto hb0 = Clock::now();
    ui_.tactical_hud.build(hf, units, ui_.hud_types);
    ft_.hud_build += static_cast<float>(ms_since(hb0));
    if (ui_.tactical_hud.palette_closed()) observers.palette(0);
    if (ui_.tactical_hud.stats().reticles > 0) ++totals_.tactical.reticle_frames;
}

bool App::tactical_interface_hidden() {
    return session_ui_.battle.interface_hidden || ui::overview_hides_interface(bview_.camera());
}

bool App::over_tactical_ui() {
    const int32_t mx = controls_.world.mouse_x(), my = controls_.world.mouse_y();
    // #1038 (0x2fbc70 -> 0x2f680 [H]): the command bar's pickable shell geometry (the solid faceplate, the slot
    // placeholders) stops the world hover pick too, not only a component's hit box; the top light strip's see-through
    // rows do not.
    const bool over_shell = ui_.tactical_shells_ok && !tactical_interface_hidden() &&
                            ui::shells_block_world(ui_.tactical_shells, ui_.tactical_hud.layout(), ui_.components,
                                                   ui_.tactical_hud.canvas().pixel_to_canvas(static_cast<float>(mx) + 0.5f,
                                                                                             static_cast<float>(my) + 0.5f));
    return controls_.routed.hover_component >= 0 || ui_.gui.hit(mx, my) || over_shell;
}

// HUD_GAPS §1.1 / §2.2: the hovered unit = the world pick 0x36600 (pick_world with world_pick_tests(), the
// precise model test then the Mouse_Collide_Override_Sphere_Radius sphere, the same [port] rules as the order picks;
// neutral objects skipped), replaced by the owner of the reticle under the cursor (the last build's reticles: what the
// player sees) so the set does not flicker; nothing over the HUD or a dialog. Then the hovered ship's hard-point
// reticles (§1.2: live targetable ones; destroyed ones get none) with their tint / texture inputs (§1.4 / §1.5) and
// flash start (§1.3).
void App::tactical_hover(ui::TacticalHudFrame& hf, const sim::BattleReadView* space_battle) {
    auto& hud = session_ui_.battle.hud;
    const auto& units = hud.units;
    const int32_t mx = controls_.world.mouse_x(), my = controls_.world.mouse_y();
    const bool over_ui = over_tactical_ui();
    uint32_t hover = 0;
    int32_t reticle = -1;
    std::shared_ptr<const game::PublishedPickView> published;  // the tick on screen, when the simulation has its own thread
    if (bench_live_battle() || !session_)
        if (const auto pub = bview_.latest_publication()) published = published_pick_view(*pub);
    if (!over_ui && !bench_active()) {  // BM2a: nothing hovered in a benchmark run
        hf.world.icon_cursor = ui_.tactical_hud.canvas().pixel_to_canvas(hf.cursor_px.x, hf.cursor_px.y);
        reticle = ui::reticle_at(ui_.tactical_hud.canvas(), hf.world.view, ui_.tactical_config.reticles, hud.hardpoints(), static_cast<float>(mx),
                                 static_cast<float>(my), now_s_);
        if (reticle >= 0) hover = hud.hardpoints()[static_cast<size_t>(reticle)].parent;
        else {
            // Only objects with an encyclopedia identity (a HUD type with an Icon_Name): props such as the space
            // backdrops (Forest_Backdrop_Large: a huge bounding sphere owned by the neutral player) are never hovered.
            // [port] The candidates are those HUD units (owned, with an icon) among the world pick's tree candidates.
            // `units` is already sorted in ascending id order, so binary-search it directly with zero heap allocation.
            if (bench_live_battle() || !session_) {
                if (published) {
                    const auto poses = displayed_poses_from_objects(bview_.frame().objects);
                    const auto hit = game::pick_displayed_world(*published, poses, hf.world.view, ui::pixel_ray(hf.world.view, mx, my));
                    if (hit) {
                        const auto it = std::lower_bound(units.begin(), units.end(), hit->id,
                                                         [](const ui::HudUnit& u, uint32_t k) { return u.id < k; });
                        if (it != units.end() && it->id == hit->id && it->owner >= 0 &&
                            it->type < ui_.hud_types.size() && !ui_.hud_types[it->type].icon_name.empty()) {
                            hover = hit->id;
                        }
                    }
                }
            } else {
                const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
                auto& hc = session_ui_.battle.hover_cache;
                const ui::CameraParams cp = bview_.camera_params(targets_.width, targets_.height);
                const Vec3 eye{cp.eye.x, cp.eye.y, cp.eye.z};
                const Vec3 look{cp.target.x, cp.target.y, cp.target.z};
                const uint64_t f = tm ? tm->frame() : ~uint64_t{0};
                const bool same_ray = tm && hc.frame == f && hc.mx == mx && hc.my == my &&
                                      hc.eye.x == eye.x && hc.eye.y == eye.y && hc.eye.z == eye.z &&
                                      hc.look.x == look.x && hc.look.y == look.y && hc.look.z == look.z;
                if (same_ray) {
                    hover = hc.hover;
                } else if (tm) if (const ui::WorldPickTests* base = world_pick_tests()) {
                    const auto& hud_types = ui_.hud_types;
                    ui::WorldPickTests tests = *base;
                    tests.skip = [&units, &hud_types, inner = base->skip](uint32_t id) {
                        const auto it = std::lower_bound(units.begin(), units.end(), id,
                                                         [](const ui::HudUnit& u, uint32_t k) { return u.id < k; });
                        const bool pickable = it != units.end() && it->id == id && it->owner >= 0 &&
                                              it->type < hud_types.size() && !hud_types[it->type].icon_name.empty();
                        return !pickable || (inner && inner(id));
                    };
                    tactical::QueryContext qc;
                    if (const auto hit = ui::pick_world(tm->trees().all(), hf.world.view, ui::pixel_ray(hf.world.view, mx, my),
                                                        tactical::kSkipDead, qc, &tests))
                        hover = hit->id;
                    hc.frame = f;
                    hc.mx = mx;
                    hc.my = my;
                    hc.eye = eye;
                    hc.look = look;
                    hc.hover = hover;
                }
            }
        }
    }
    if (published) hud.hover(*published, hover, reticle, session_ui_.battle.observers);
    else hud.hover(space_battle, local_player(), hover, reticle, session_ui_.battle.observers);
}

// HUD_GAPS §1.6: sample only on a world click with a selection.
std::optional<game::ReticleHit> App::battle_reticle(const ui::OrderContext& ctx) {
    const int32_t mx = controls_.world.mouse_x(), my = controls_.world.mouse_y();
    if (controls_.routed.hover_component >= 0 || ui_.gui.hit(mx, my)) return std::nullopt;
    const auto& hud = session_ui_.battle.hud;
    const int32_t r = ui::reticle_at(ui_.tactical_hud.canvas(), ctx.view, ui_.tactical_config.reticles, hud.hardpoints(), static_cast<float>(mx),
                                     static_cast<float>(my), now_s_);
    if (r < 0) return std::nullopt;
    const ui::HudHardPoint& hp = hud.hardpoints()[static_cast<size_t>(r)];
    const HardPointRef ref = hud.hardpoint_ref(static_cast<size_t>(r));
    return game::ReticleHit{ref.ship, ref.index, ref.kind, hp.enemy, !hp.enemy && hp.health < 1.0f && !hp.repairing && selection_can_repair()};
}

// HUD_GAPS §1.4: OR of CombatSystem::can_repair_hardpoints over the local player's selected units.
bool App::selection_can_repair() const {
    const sim::TacticalBattle* b = bench_live_battle() ? nullptr : battle();
    if (!b) {
        const auto pub = bview_.latest_publication();
        const auto pv = pub ? published_pick_view(*pub) : nullptr;
        if (!pv) return false;
        for (const uint32_t u : session_ui_.orders.selection()) {
            const game::PublishedPickObject* po = pv->find(u);
            if (po && po->owner == local_player() && po->can_repair_hardpoints) return true;
        }
        return false;
    }
    const sim::LiveBattleReadView rv(*b);  // #811
    for (const uint32_t u : session_ui_.orders.selection()) {
        const auto uid = static_cast<tactical::combat::ObjectId>(u);
        if (rv.combat_owner(uid) == local_player() && rv.can_repair_hardpoints(uid)) return true;
    }
    return false;
}

// The auto-resolve's forces when it starts (show_auto_resolve_end's losses are the ones gone after).
void App::start_auto_resolve(const render::GalacticAdvisorPromptSnap::ConflictPromptSnap& prompt) {
    ++totals_.auto_resolves;
    session_ui_.transition.auto_started(prompt.planet);
    const galactic::GalacticSim* g = galaxy();
    const galactic::ConflictInfo* head = session_ ? session_->conflict_head() : nullptr;
    if (!session_) {  // #2068: the owner's prompt snapshot lists each side's units
        const int32_t enemy = prompt.attacker == local_player() ? prompt.defender : prompt.attacker;
        for (const auto& [side, force] : {std::pair{local_player(), &prompt.left}, std::pair{enemy, &prompt.right}})
            for (const auto& m : force->members)
                session_ui_.transition.auto_units.push_back({side, static_cast<objects::TypeIndex>(m.type), {}, m.id});
    } else if (g && head) {
        for (const int32_t side : {head->attacker, head->defender})
            for (const objects::ObjectHandle m : conflict_units(*g, *head, side))
                session_ui_.transition.auto_units.push_back({side, g->store().type(m), m, static_cast<uint32_t>(g->store().id(m))});
    }
}

// #2068: the victory outcome reaches the panels on the tick it happens; the owner's GameScoring stats for the end
// screen (LiveSessionHost::campaign_end) are recorded after it, so a dedicated end screen waits for them.
bool App::end_stats_ready() const {
    const auto* live = session_ ? nullptr : game::live_session_host_ptr(session_ui_.live_sim);
    return !live || live->campaign_end().has_value();
}

}  // namespace alamo_game_app
