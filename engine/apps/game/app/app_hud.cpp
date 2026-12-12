// alamo_game App: galactic / tactical HUD frame building (split from game_main.cpp).
#include "game_app.hpp"

#include <array>

#include "alamo/assets/texture.hpp"

namespace alamo_game_app {

// ------------------------------------------------------------------------------------------------ HUD frames
ui::AdvisorMovieFrame App::advisor_movie_frame() const {
    const int* cb = advisor_movie_.commandbar_offset();
    return {advisor_loop_shown() ? static_cast<int32_t>(kAdvisorPage) : -1, advisor_movie_.alpha(),
            {static_cast<float>(cb[0]), static_cast<float>(cb[1])}};
}

std::string_view App::displayed_object_name(const galactic::GalacticSim& g, objects::ObjectHandle object) const {
    if (g.store().alive(object))
        if (auto pending = pending_renames_.find(static_cast<uint32_t>(g.store().id(object))); pending != pending_renames_.end())
            return pending->second.name;
    return g.object_name(object);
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

bool App::local_benefits_from_corruption(const galactic::GalacticSim& g) const {
    return benefits_from_corruption(g, local_player());
}

void App::set_planet_map(bool open) {
    // §1.1 condition 2: no FoC ability dialog (corruption, sabotage, black market / slice, hack) open. A refused open does
    // nothing (no sound, no text).
    const bool dialog = corruption_.open() || sabotage_.open() || market_.open() || hack_.open() || info_.slice_open();
    if (open && (screen() != Screen::Galactic || planet_map_open_ || dialog || !gview_.camera().zoomed() ||
                 !planet_map_allowed(galaxy(), selected_planet_, local_player()))) return;
    planet_map_open_ = open;
    planet_map_planet_ = open ? selected_planet_ : 0u;
    galactic_feed_.close_map();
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
    f.view = ui::make_view(gview_.camera_params(w, h), w, h);
    f.objectives_open = story_present_.objectives_shown();  // ENABLE_OBJECTIVE_DISPLAY
    // ui4 t04 (GALACTIC_PLANET_MAP §1.3): closed when the close-up or the selection ends, another planet is selected, or a
    // foreign planet's ground can no longer be seen (the per-frame check of 0x3e4cb0).
    if (planet_map_open_) {
        const bool zoomed = gview_.camera().zoomed();
        const game::MapCloseStep step =
            game::planet_map_close_step(zoomed, selected_planet_, planet_map_planet_, planet_map_allowed(galaxy(), selected_planet_, local_player()));
        if (step.close) set_planet_map(false);
        if (step.zoom_out) gview_.camera().zoom_out();
    }
    game::GalacticHudView view;
    view.selected_planet = selected_planet_;
    view.map_open = planet_map_open_;
    view.send_marker = [this](game::MapMarkerSend e) { submit(commands::ev::set_marker_id(e.object, e.marker), false); };
    view.simplified_colors = simplified_colors_now();
    view.selected_fleet = !orders_.selection().empty() ? orders_.selection().front() : 0u;
    view.local_player = local_player();
    view.hero_filter = (ui_.galactic_hud.filter_bits() & ui::kFilterHero) != 0;
    view.conflicts = session_ && session_->battles() ? &session_->battles()->conflicts() : nullptr;
    view.palette = [this, g](int32_t owner, ui::Rgba8 fallback) { return faction_rgba(*g, owner, false, fallback); };
    view.name = [this, g](objects::ObjectHandle object) { return displayed_object_name(*g, object); };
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
    view.pause_requested = session_ && session_->pause_requested();
    if (session_ && session_->paused()) view.paused_orders = session_->pending_orders(local_player());
    const auto land = galactic_feed_.fill(g, shown, std::move(view), planets, f);
    f.faction_alt = ui_.faction_alt();
    f.shells_loaded = ui_.galactic_shells_ok;
    for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
        if (s.model_name.find("organize") != std::string::npos) {
            ui_.galactic_shells.set_visible(s.component, f.organize_open && !planet_map_open_);
            if (land.alternate >= 0) ui_.galactic_shells.set_alt(s.component, land.alternate);
            ui_.galactic_shells.set_mesh_alpha(s.component, "land_art_ALT", land.alpha);
        }
    if (f.advanced_map_open) f.planet_map.images = &hud_images_;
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
        v.beacon_ready = targeting_.beacon_ready(now_s_ - beacon_last_s_, beacon_delay_s_);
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
    if (const sim::TacticalBattle* b = battle()) {
        hf.providers.abilities = [rv = sim::LiveBattleReadView(*b)](const ui::SelectedGroup& group, std::vector<ui::HudAbility>& out) {
            ui::group_abilities([&rv](int32_t id, uint8_t type) { return rv.ability_display(id, type); }, group, out);
        };
    }
#endif
    hf.hardpoints = hud_hardpoints_;
    hf.reticles = &reticles_;
    hf.images = &hud_images_;
    hf.fleet_preview = fleet_goals_;  // [port: Gabriel] #179 move preview circles
    // FIXPASS_GALACTIC §4.2: the advisor *_LOOP Bink in Movie_tactical (the HUD's own component), only while it plays.
    hf.advisor = advisor_movie_frame();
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
            const float cost = sim::LiveBattleReadView(*bb).bribe_cost(
                targeting_.picks().ability().users(), static_cast<objects::ObjectId>(hit->id));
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
